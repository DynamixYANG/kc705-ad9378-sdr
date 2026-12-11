// PCIe backend over the AMD XDMA character-device driver (dma_ip_drivers/XDMA/linux-kernel).
//   <dev>_user      AXI-Lite BAR, mmap'd for register access
//   <dev>_c2h_0     ORx packets, one packet per read() (FPGA asserts TLAST at packet end), read ahead by a
//                   prefetch thread (PrefetchRx.hpp; args rx_bufs=N, default 32, rx_bufs=0 = no thread;
//                   rx_rt_prio=1..99 SCHED_FIFO when permitted, default 50, 0 = normal; rx_cpu=N pins it)
// Works with the driver in interrupt mode (MSI) or with `insmod xdma.ko poll_mode=1`.
//   <dev>_h2c_0     Tx packets, one packet per write, up to tx_inflight=N (default 16) queued on the H2C
//                   engine via kernel AIO (AioWriter.hpp); tx_inflight=0 = one blocking write() at a time;
//                   tx_rt_prio / tx_cpu: SCHED_FIFO / pinning for the thread that sends (off by default)
#include <fcntl.h>
#include <glob.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <pthread.h>
#include <signal.h>

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>

#include "AioWriter.hpp"
#include "PacketFramer.hpp"
#include "PrefetchRx.hpp"

#include "kc705/Transport.hpp"
#include "kc705/kc705_packet.h"
#include "kc705/kc705_regmap.h"

namespace kc705 {

namespace {

constexpr uint32_t kMaxC2hPacket = 65536;   // XDMA C2H descriptor size
constexpr size_t kDefaultBar = 0x20000; // covers 0x0000_0000..0x0001_FFFF (blocks + ADI window)

std::string sysErr(const std::string &what, const std::string &path)
{
    return what + " " + path + ": " + std::strerror(errno);
}

// Signal used to break the prefetch thread out of a blocking XDMA read when a stream closes (the driver
// waits interruptibly). Installed once, without SA_RESTART, and only if the application has not set a
// handler for it.
int wakeSignal()
{
    static int sig = [] {
        int s = SIGRTMIN + 3;
        struct sigaction old {};
        if (::sigaction(s, nullptr, &old) == 0 && old.sa_handler == SIG_DFL) {
            struct sigaction sa {};
            sa.sa_handler = [](int) {};
            sigemptyset(&sa.sa_mask);
            sa.sa_flags = 0;
            ::sigaction(s, &sa, nullptr);
            return s;
        }
        return 0;
    }();
    return sig;
}

class XdmaRxLink : public RxLink {
public:
    XdmaRxLink(const std::string &path, size_t maxPkt, size_t nbufs, PrefetchSched sched)
        : path_(path), max_(maxPkt), framer_(maxPkt), chunk_(maxPkt + 4096)
    {
        fd_ = ::open(path.c_str(), O_RDONLY);
        if (fd_ < 0) throw Error(sysErr("open", path));
        if (nbufs > 0) {
            int sig = wakeSignal();
            pre_ = std::make_unique<PrefetchRx>(
                [this](uint8_t *b, size_t cap) -> ssize_t {
                    // a blocking read per packet; the driver's own timeout (or a signal) returns early
                    ssize_t n = ::read(fd_, b, cap);
                    if (n >= 0) return n;
                    if (errno == EAGAIN || errno == ETIMEDOUT || errno == EINTR || errno == ERESTART) return 0;
                    return -ssize_t(errno);
                },
                maxPkt, nbufs,
                [sig](std::thread &t) {
                    if (sig) ::pthread_kill(t.native_handle(), sig);
                },
                false,   // reads are a byte stream: framed below
                sched);
            pre_->waitStarted();
            auto st = pre_->stats();
            static bool told = false;
            if (sched.rtPriority > 0 && !st.realtime && !told) {
                told = true;
                std::fprintf(stderr, "kc705: ORx receive thread runs without real-time priority (SCHED_FIFO needs "
                                     "CAP_SYS_NICE or an rtprio limit, e.g. in /etc/security/limits.d)\n");
            }
            if (sched.cpu >= 0 && !st.pinned)
                std::fprintf(stderr, "kc705: could not pin the ORx receive thread to CPU %d\n", sched.cpu);
        }
    }
    ~XdmaRxLink() override
    {
        pre_.reset();
        ::close(fd_);
    }
    size_t recv(uint8_t *buf, size_t cap, long timeoutUs) override
    {
        if (pre_) {
            // Reads need not line up with packets: frame the byte stream. Until the first packet that
            // starts a stream (SOB), drop what is there: data left in the C2H path by an earlier stream.
            auto t0 = std::chrono::steady_clock::now();
            for (;;) {
                size_t n;
                while ((n = framer_.pop(buf, cap)) > 0) {
                    if (!synced_) {
                        if (!(kc705_get32(buf + 4) & KC705_PKT_FLAG_SOB)) {
                            staleDropped_++;
                            continue;
                        }
                        synced_ = true;
                    }
                    return n;
                }
                long left = timeoutUs;
                if (timeoutUs >= 0) {
                    long used = long(std::chrono::duration_cast<std::chrono::microseconds>(
                                         std::chrono::steady_clock::now() - t0).count());
                    left = timeoutUs - used;
                    if (left <= 0) return 0;
                }
                size_t got;
                try {
                    got = pre_->recv(chunk_.data(), chunk_.size(), left);
                } catch (const std::runtime_error &e) {
                    throw Error(std::string(e.what()) + " (" + path_ + ")");
                }
                if (got == 0) return 0;
                framer_.push(chunk_.data(), got);
            }
        }
        // The XDMA C2H read blocks until TLAST or until the driver's own timeout (module param, default 10 s).
        // poll() is supported by newer driver versions; when it is not, the read simply blocks.
        pollfd p{fd_, POLLIN, 0};
        int pr = ::poll(&p, 1, int(timeoutUs / 1000));
        if (pr == 0) return 0;
        ssize_t n = ::read(fd_, buf, cap);
        if (n < 0) {
            if (errno == EAGAIN || errno == ETIMEDOUT || errno == EINTR) return 0;
            throw Error(sysErr("read", path_));
        }
        return size_t(n);
    }
    size_t maxPacket() const override { return max_; }

private:
    std::string path_;
    size_t max_;
    int fd_;
    PacketFramer framer_;
    std::vector<uint8_t> chunk_;
    bool synced_ = false;
    uint64_t staleDropped_ = 0;
    std::unique_ptr<PrefetchRx> pre_;   // last: its thread reads into fd_ and stops first
};

class XdmaTxLink : public TxLink {
public:
    // inflight > 0: up to that many writes queued on the H2C engine at once (AioWriter); 0, or a driver /
    // kernel without AIO: one blocking write() per packet.
    // sched: applied to the thread that calls send(), on its first call (tx_rt_prio / tx_cpu; default off).
    XdmaTxLink(const std::string &path, size_t maxPayload, size_t inflight, PrefetchSched sched = {})
        : path_(path), maxPayload_(maxPayload), sched_(sched)
    {
        fd_ = ::open(path.c_str(), O_WRONLY);
        if (fd_ < 0) throw Error(sysErr("open", path));
        if (inflight > 0) {
            aio_ = std::make_unique<AioWriter>(fd_, KC705_PKT_HDR_BYTES + maxPayload, inflight);
            if (!aio_->ok()) aio_.reset();
        }
    }
    ~XdmaTxLink() override
    {
        aio_.reset(); // waits (up to 2 s) for queued writes before the fd goes away
        ::close(fd_);
    }
    bool send(const uint8_t *pkt, size_t n, long timeoutUs) override
    {
        if (!schedDone_) {
            schedDone_ = true;
            if (sched_.rtPriority > 0 || sched_.cpu >= 0) {
                bool rt = false, pin = false;
                applyThreadSched(sched_, &rt, &pin);
                if (sched_.rtPriority > 0 && !rt)
                    std::fprintf(stderr, "kc705: Tx sending thread runs without real-time priority (SCHED_FIFO "
                                         "needs CAP_SYS_NICE or an rtprio limit)\n");
                if (sched_.cpu >= 0 && !pin)
                    std::fprintf(stderr, "kc705: could not pin the Tx sending thread to CPU %d\n", sched_.cpu);
            }
        }
        if (aio_) {
            bool unsupported = false;
            try {
                if (aio_->send(pkt, n, timeoutUs, &unsupported)) return true;
            } catch (const std::exception &e) {
                throw Error(path_ + ": " + e.what());
            }
            if (!unsupported) return false; // all writes still in flight: back-pressure
            aio_.reset();                    // first submit refused: plain write() from now on
        }
        // PCIe back-pressure: write() blocks until the H2C engine has taken the packet.
        ssize_t r = ::write(fd_, pkt, n);
        if (r < 0) {
            if (errno == ETIMEDOUT || errno == EAGAIN) return false;
            throw Error(sysErr("write", path_));
        }
        if (size_t(r) != n) throw Error("short write to " + path_);
        return true;
    }
    size_t maxPayload() const override { return maxPayload_; }
    bool async() const { return aio_ != nullptr; }

private:
    std::string path_;
    size_t maxPayload_;
    int fd_;
    std::unique_ptr<AioWriter> aio_;
    PrefetchSched sched_;
    bool schedDone_ = false;
};

class PcieTransport : public Transport {
public:
    explicit PcieTransport(const Args &args) : dev_(argOr(args, "dev", "/dev/xdma0"))
    {
        const std::string user = dev_ + "_user";
        fd_ = ::open(user.c_str(), O_RDWR | O_SYNC);
        if (fd_ < 0) throw Error(sysErr("open", user) + " (is the xdma module loaded and the FPGA programmed?)");
        size_ = size_t(argInt(args, "bar_size", kDefaultBar));
        struct stat st {};
        if (::fstat(fd_, &st) == 0 && S_ISREG(st.st_mode) && size_t(st.st_size) < size_) size_ = size_t(st.st_size);
        void *p = ::mmap(nullptr, size_, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
        if (p == MAP_FAILED) {
            ::close(fd_);
            throw Error(sysErr("mmap", user));
        }
        bar_ = static_cast<volatile uint32_t *>(p);
        rxPayload_ = uint32_t(argInt(args, "dma_payload", 65504));
        rxBufs_ = size_t(argInt(args, "rx_bufs", 32));
        rxSched_.rtPriority = int(argInt(args, "rx_rt_prio", 50));
        rxSched_.cpu = int(argInt(args, "rx_cpu", -1));
        txInflight_ = size_t(argInt(args, "tx_inflight", 16));
        txSched_.rtPriority = int(argInt(args, "tx_rt_prio", 0));
        txSched_.cpu = int(argInt(args, "tx_cpu", -1));
    }
    ~PcieTransport() override
    {
        ::munmap(const_cast<uint32_t *>(bar_), size_);
        ::close(fd_);
    }

    std::string kind() const override { return "pcie"; }
    uint32_t transportId() const override { return KC705_TRANSPORT_PCIE; }
    std::string address() const override { return dev_; }

    uint32_t read32(uint32_t addr) override
    {
        check(addr);
        return bar_[addr / 4];
    }
    void write32(uint32_t addr, uint32_t value) override
    {
        check(addr);
        bar_[addr / 4] = value;
    }

    std::unique_ptr<RxLink> openRx(const StreamConfig &cfg) override
    {
        uint32_t align = kc705_payload_align(cfg.format);
        uint32_t payload = cfg.payloadBytes ? cfg.payloadBytes : rxPayload_;
        // header + payload within one 64 KB C2H descriptor (a longer packet comes back split and padded)
        payload = std::min<uint32_t>(payload, kMaxC2hPacket - KC705_PKT_HDR_BYTES);
        payload = std::max(align, payload / align * align);
        write32(KC705_ORX_PKT_BYTES, payload);
        return std::make_unique<XdmaRxLink>(dev_ + "_c2h_0", KC705_PKT_HDR_BYTES + payload, rxBufs_, rxSched_);
    }
    std::unique_ptr<TxLink> openTx(const StreamConfig &cfg) override
    {
        uint32_t align = kc705_payload_align(cfg.format);
        return std::make_unique<XdmaTxLink>(dev_ + "_h2c_0", rxPayload_ / align * align, txInflight_, txSched_);
    }

private:
    void check(uint32_t addr) const
    {
        if (addr % 4 || addr + 4 > size_) {
            char buf[80];
            std::snprintf(buf, sizeof(buf), "register address 0x%08x outside the mapped BAR", addr);
            throw Error(buf);
        }
    }

    std::string dev_;
    int fd_ = -1;
    size_t size_ = 0;
    volatile uint32_t *bar_ = nullptr;
    uint32_t rxPayload_;
    size_t rxBufs_;
    PrefetchSched rxSched_;
    size_t txInflight_;
    PrefetchSched txSched_;
};

} // namespace

std::unique_ptr<Transport> makePcieTransport(const Args &args) { return std::make_unique<PcieTransport>(args); }

std::vector<Args> discoverPcie(const Args &hint)
{
    std::vector<Args> out;
    const std::string pattern = argOr(hint, "dev_glob", "/dev/xdma*_user");
    glob_t g{};
    if (::glob(pattern.c_str(), 0, nullptr, &g) != 0) return out;
    for (size_t i = 0; i < g.gl_pathc; i++) {
        std::string user = g.gl_pathv[i];
        std::string dev = user.substr(0, user.size() - 5);
        if (hint.count("dev") && hint.at("dev") != dev) continue;
        try {
            Args a;
            a["dev"] = dev;
            auto t = makePcieTransport(a);
            if (t->read32(KC705_SYS_DEVICE_ID) != KC705_DEVICE_ID) continue;
            uint64_t dna = uint64_t(t->read32(KC705_SYS_DNA_LO)) | (uint64_t(t->read32(KC705_SYS_DNA_HI)) << 32);
            char ser[32];
            std::snprintf(ser, sizeof(ser), "%014llx", (unsigned long long)dna);
            a["transport"] = "pcie";
            a["serial"] = ser;
            a["label"] = "KC705 AD9378 [pcie " + dev + "]";
            out.push_back(a);
        } catch (...) {
            // not ours or not accessible
        }
    }
    ::globfree(&g);
    return out;
}

} // namespace kc705
