// Receive prefetcher: a thread that keeps a blocking packet read outstanding at all times and queues the
// packets in a ring of buffers, so the time the application spends between recv() calls (conversion,
// its own processing, scheduling) no longer stalls the device's C2H stream.
//
// The XDMA C2H character device returns one packet per read() (the FPGA ends each packet with TLAST),
// whether the driver runs on MSI/legacy interrupts or with poll_mode=1. Without the prefetcher the next
// read is only issued when the application asks for the next packet; at 123 MB/s the ORx FIFO (128 KB)
// covers about 1 ms of such a gap.
//
// Packet boundaries: each buffer holds the largest packet plus slack. With wholePackets (the default) a
// read that fills the whole buffer means a packet larger than expected (or a lost TLAST): it is dropped and
// counted, and so is the read that follows (the rest of that packet). Without it the reads are handed on as
// they are, for a consumer that frames the byte stream itself (PacketFramer.hpp).
#pragma once

#include <pthread.h>
#include <sched.h>
#include <sys/types.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace kc705 {

// Scheduling of the reader thread: SCHED_FIFO at rtPriority (1-99, 0 = normal scheduling) when the
// process may (CAP_SYS_NICE or an rtprio limit), else normal scheduling; cpu >= 0 pins it to that core.
struct PrefetchSched {
    int rtPriority = 0;
    int cpu = -1;
};

// Applies `s` to the calling thread; reports what took effect.
inline void applyThreadSched(const PrefetchSched &s, bool *realtime, bool *pinned)
{
    bool rt = false, pin = false;
    if (s.rtPriority > 0) {
        sched_param sp{};
        int lo = sched_get_priority_min(SCHED_FIFO), hi = sched_get_priority_max(SCHED_FIFO);
        sp.sched_priority = s.rtPriority < lo ? lo : s.rtPriority > hi ? hi : s.rtPriority;
        rt = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp) == 0;   // EPERM: stay SCHED_OTHER
    }
#ifdef __linux__
    if (s.cpu >= 0 && s.cpu < CPU_SETSIZE) {
        cpu_set_t set;
        CPU_ZERO(&set);
        CPU_SET(s.cpu, &set);
        pin = pthread_setaffinity_np(pthread_self(), sizeof(set), &set) == 0;
    }
#endif
    if (realtime) *realtime = rt;
    if (pinned) *pinned = pin;
}

struct PrefetchStats {
    uint64_t packets = 0;     // packets delivered to the consumer
    uint64_t readerWaits = 0; // times the reader found every buffer full (consumer too slow)
    uint64_t oversize = 0;    // reads dropped because they filled the buffer (packet boundary lost)
    size_t maxQueued = 0;     // most packets queued at once
    bool realtime = false;    // the reader runs with SCHED_FIFO
    bool pinned = false;      // the reader is pinned to PrefetchSched::cpu
};

class PrefetchRx {
public:
    // read(buf, cap): one packet, > 0 bytes; 0 = nothing yet (timeout, EINTR); < 0 = -errno, fatal.
    using ReadFn = std::function<ssize_t(uint8_t *, size_t)>;
    // interrupt(thread): make a read blocked in `thread` return (e.g. a signal); called while stopping.
    using InterruptFn = std::function<void(std::thread &)>;

    PrefetchRx(ReadFn read, size_t maxPacket, size_t nbufs, InterruptFn interrupt = nullptr,
               bool wholePackets = true, PrefetchSched sched = {})
        : read_(std::move(read)), interrupt_(std::move(interrupt)), bufBytes_(maxPacket + kSlack),
          bufs_(nbufs < 2 ? 2 : nbufs), whole_(wholePackets), sched_(sched)
    {
        for (auto &b : bufs_) b.resize(bufBytes_);
        for (size_t i = 0; i < bufs_.size(); i++) free_.push_back(i);
        thread_ = std::thread([this] { run(); });
    }
    ~PrefetchRx() { stop(); }
    PrefetchRx(const PrefetchRx &) = delete;
    PrefetchRx &operator=(const PrefetchRx &) = delete;

    // Next packet, copied into buf. Returns its size, 0 on timeout. Throws std::runtime_error with the
    // reader's error once every packet queued before it has been delivered.
    size_t recv(uint8_t *buf, size_t cap, long timeoutUs)
    {
        std::unique_lock<std::mutex> lk(mu_);
        auto ready = [this] { return !full_.empty() || !error_.empty() || done_; };
        if (timeoutUs < 0)
            cv_.wait(lk, ready);
        else if (!cv_.wait_for(lk, std::chrono::microseconds(timeoutUs), ready))
            return 0;
        if (full_.empty()) {
            if (!error_.empty()) throw std::runtime_error(error_);
            return 0;
        }
        Item it = full_.front();
        full_.pop_front();
        lk.unlock();
        size_t n = it.len < cap ? it.len : cap;
        std::memcpy(buf, bufs_[it.idx].data(), n);
        lk.lock();
        free_.push_back(it.idx);
        stats_.packets++;
        lk.unlock();
        cv_.notify_all();
        return n;
    }

    // Waits until the reader thread has applied its scheduling (so stats().realtime / pinned are final).
    void waitStarted()
    {
        std::unique_lock<std::mutex> lk(mu_);
        cv_.wait_for(lk, std::chrono::seconds(1), [this] { return schedDone_; });
    }

    PrefetchStats stats() const
    {
        std::lock_guard<std::mutex> lk(mu_);
        return stats_;
    }
    size_t queued() const
    {
        std::lock_guard<std::mutex> lk(mu_);
        return full_.size();
    }

    void stop()
    {
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (done_) return;
            stop_ = true;
        }
        cv_.notify_all();
        // the reader may be blocked in read(): poke it until it notices (the poke can race the read)
        while (!exited_.load()) {
            if (interrupt_) interrupt_(thread_);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        thread_.join();
        std::lock_guard<std::mutex> lk(mu_);
        done_ = true;
    }

private:
    static constexpr size_t kSlack = 4096;
    struct Item {
        size_t idx, len;
    };

    void applySched()
    {
        bool rt = false, pin = false;
        applyThreadSched(sched_, &rt, &pin);
        std::lock_guard<std::mutex> lk(mu_);
        stats_.realtime = rt;
        stats_.pinned = pin;
        schedDone_ = true;
        cv_.notify_all();
    }

    void run()
    {
        applySched();
        bool skipNext = false;
        for (;;) {
            size_t idx;
            {
                std::unique_lock<std::mutex> lk(mu_);
                if (free_.empty()) {
                    stats_.readerWaits++;
                    cv_.wait(lk, [this] { return !free_.empty() || stop_; });
                }
                if (stop_) break;
                idx = free_.front();
                free_.pop_front();
            }
            ssize_t n = read_(bufs_[idx].data(), bufBytes_);
            std::unique_lock<std::mutex> lk(mu_);
            if (n < 0) {
                free_.push_back(idx);
                error_ = std::string("receive failed: ") + std::strerror(int(-n));
                break;
            }
            if (n == 0 || stop_) {
                free_.push_back(idx);
                if (stop_) break;
                continue;
            }
            if (whole_ && (size_t(n) >= bufBytes_ || skipNext)) {
                // a packet that did not fit: drop it and the tail that the next read returns
                free_.push_back(idx);
                if (!skipNext) stats_.oversize++;
                skipNext = !skipNext && size_t(n) >= bufBytes_;
                continue;
            }
            full_.push_back({idx, size_t(n)});
            if (full_.size() > stats_.maxQueued) stats_.maxQueued = full_.size();
            lk.unlock();
            cv_.notify_all();
        }
        exited_ = true;
        cv_.notify_all();
    }

    ReadFn read_;
    InterruptFn interrupt_;
    size_t bufBytes_;
    std::vector<std::vector<uint8_t>> bufs_;
    bool whole_;
    PrefetchSched sched_;
    bool schedDone_ = false;
    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::deque<size_t> free_;
    std::deque<Item> full_;
    std::string error_;
    bool stop_ = false, done_ = false;
    std::atomic<bool> exited_{false};
    PrefetchStats stats_;
    std::thread thread_;
};

} // namespace kc705
