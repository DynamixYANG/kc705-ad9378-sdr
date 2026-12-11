// Ordered writes with several in flight, via Linux kernel AIO (io_submit on the XDMA H2C character device,
// which queues each write on its DMA engine in submission order). The caller's buffer is copied, so send()
// returns as soon as the write is queued; it waits only when `depth` writes are already in flight.
// Without several writes queued the H2C engine idles between packets (each write() is set up and completed
// on its own) and the Tx FIFO underflows at high rates.
//
// Raw syscalls, no libaio dependency. If the kernel or the file does not take AIO (io_setup / io_submit
// fails with ENOSYS / EINVAL / EOPNOTSUPP), ok() is false and the caller falls back to write().
#pragma once

#include <linux/aio_abi.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

namespace kc705 {

class AioWriter {
public:
    AioWriter(int fd, size_t maxBytes, size_t depth) : fd_(fd), depth_(depth < 1 ? 1 : depth)
    {
        if (syscall(SYS_io_setup, unsigned(depth_), &ctx_) != 0) {
            ctx_ = 0;
            return;
        }
        // Page-aligned, locked buffers: a 64 KB packet maps onto exactly 16 page descriptors (the XDMA
        // descriptor ring, 2048 entries, then never splits a packet at its wrap point), and the pages stay
        // resident (no faults or NUMA-balancing migrations while the driver pins them).
        bufSize_ = (maxBytes + kPage - 1) / kPage * kPage;
        for (size_t i = 0; i < depth_; i++) bufs_.push_back(alloc(bufSize_));
        iocbs_.resize(depth_);
        busy_.assign(depth_, false);
        ok_ = true;
    }
    ~AioWriter()
    {
        if (!ctx_) return;
        try {
            drain(2000000);
        } catch (...) {
        }
        syscall(SYS_io_destroy, ctx_);
        for (Buf &b : bufs_) release(b);
    }
    AioWriter(const AioWriter &) = delete;
    AioWriter &operator=(const AioWriter &) = delete;

    bool ok() const { return ok_; }
    size_t inFlight() const { return inflight_; }

    // Queue one write. Returns false on timeout (all `depth` writes still in flight); throws on errors.
    // A write that the AIO path refuses outright clears ok() and returns false with `unsupported` set.
    bool send(const uint8_t *p, size_t n, long timeoutUs, bool *unsupported = nullptr)
    {
        reap(0, 0);
        if (inflight_ == depth_ && !reap(1, timeoutUs)) return false;
        size_t slot = 0;
        while (busy_[slot]) slot++;
        if (n > bufSize_) grow(n);   // waits for every write in flight; `slot` stays free
        std::memcpy(bufs_[slot].p, p, n);
        iocb &cb = iocbs_[slot];
        std::memset(&cb, 0, sizeof(cb));
        cb.aio_data = slot;
        cb.aio_lio_opcode = IOCB_CMD_PWRITE;
        cb.aio_fildes = uint32_t(fd_);
        cb.aio_buf = uint64_t(uintptr_t(bufs_[slot].p));
        cb.aio_nbytes = n;
        cb.aio_offset = int64_t(offset_);   // ignored by the H2C stream engine; ordered data in a file
        iocb *list[1] = {&cb};
        long r = syscall(SYS_io_submit, ctx_, 1L, list);
        if (r != 1) {
            int e = errno;
            if (submitted_ == 0 && (e == EINVAL || e == ENOSYS || e == EOPNOTSUPP || e == ESPIPE)) {
                ok_ = false;
                if (unsupported) *unsupported = true;
                return false;
            }
            throw std::runtime_error(std::string("io_submit: ") + std::strerror(e));
        }
        busy_[slot] = true;
        inflight_++;
        submitted_++;
        offset_ += n;
        return true;
    }

    // Wait until every queued write has completed (or the timeout passes). Throws on write errors.
    bool drain(long timeoutUs)
    {
        while (inflight_ > 0)
            if (!reap(1, timeoutUs)) return false;
        return true;
    }

private:
    // Collect completions; wait for at least `min` of them up to timeoutUs (< 0: forever). Returns whether
    // at least `min` completed.
    bool reap(long min, long timeoutUs)
    {
        if (inflight_ == 0) return min == 0;
        io_event ev[64];
        timespec ts{timeoutUs / 1000000, (timeoutUs % 1000000) * 1000};
        long got;
        do {
            got = syscall(SYS_io_getevents, ctx_, min, long(sizeof(ev) / sizeof(ev[0])), ev,
                          timeoutUs < 0 ? nullptr : &ts);
        } while (got < 0 && errno == EINTR);
        if (got < 0) throw std::runtime_error(std::string("io_getevents: ") + std::strerror(errno));
        for (long i = 0; i < got; i++) {
            size_t slot = size_t(ev[i].data);
            busy_[slot] = false;
            inflight_--;
            if (ev[i].res < 0 || uint64_t(ev[i].res) != iocbs_[slot].aio_nbytes)
                throw std::runtime_error(ev[i].res < 0 ? std::string("H2C write: ") + std::strerror(int(-ev[i].res))
                                                       : std::string("short H2C write"));
        }
        return got >= min;
    }

    int fd_;
    size_t depth_;
    aio_context_t ctx_ = 0;
    bool ok_ = false;
    static constexpr size_t kPage = 4096;
    struct Buf {
        uint8_t *p = nullptr;
        size_t n = 0;
    };
    static Buf alloc(size_t n)
    {
        Buf b;
        b.p = static_cast<uint8_t *>(std::aligned_alloc(kPage, n));
        if (!b.p) throw std::bad_alloc();
        b.n = n;
        ::mlock(b.p, n);   // best effort (RLIMIT_MEMLOCK)
        return b;
    }
    static void release(Buf &b)
    {
        if (!b.p) return;
        ::munlock(b.p, b.n);
        std::free(b.p);
        b.p = nullptr;
    }
    // A packet larger than the buffers: wait for every write in flight, then reallocate them all.
    void grow(size_t n)
    {
        drain(-1);
        bufSize_ = (n + kPage - 1) / kPage * kPage;
        for (Buf &b : bufs_) {
            release(b);
            b = alloc(bufSize_);
        }
    }
    std::vector<Buf> bufs_;
    size_t bufSize_ = 0;
    std::vector<iocb> iocbs_;
    std::vector<bool> busy_;
    size_t inflight_ = 0;
    uint64_t submitted_ = 0, offset_ = 0;
};

} // namespace kc705
