// PCIe backend over the AMD XDMA character-device driver (dma_ip_drivers/XDMA/linux-kernel).
//   <dev>_user      AXI-Lite BAR, mmap'd for register access
//   <dev>_c2h_0     ORx packets, one packet per read() (FPGA asserts TLAST at packet end)
//   <dev>_h2c_0     Tx packets, one packet per write()
#include <fcntl.h>
#include <glob.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <mutex>

#include "kc705/Transport.hpp"
#include "kc705/kc705_packet.h"
#include "kc705/kc705_regmap.h"

namespace kc705 {

namespace {

constexpr size_t kDefaultBar = 0x20000; // covers 0x0000_0000..0x0001_FFFF (blocks + ADI window)

std::string sysErr(const std::string &what, const std::string &path)
{
    return what + " " + path + ": " + std::strerror(errno);
}

class XdmaRxLink : public RxLink {
public:
    XdmaRxLink(const std::string &path, size_t maxPkt) : path_(path), max_(maxPkt)
    {
        fd_ = ::open(path.c_str(), O_RDONLY);
        if (fd_ < 0) throw Error(sysErr("open", path));
    }
    ~XdmaRxLink() override { ::close(fd_); }
    size_t recv(uint8_t *buf, size_t cap, long timeoutUs) override
    {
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
};

class XdmaTxLink : public TxLink {
public:
    XdmaTxLink(const std::string &path, size_t maxPayload) : path_(path), maxPayload_(maxPayload)
    {
        fd_ = ::open(path.c_str(), O_WRONLY);
        if (fd_ < 0) throw Error(sysErr("open", path));
    }
    ~XdmaTxLink() override { ::close(fd_); }
    bool send(const uint8_t *pkt, size_t n, long) override
    {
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

private:
    std::string path_;
    size_t maxPayload_;
    int fd_;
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
        rxPayload_ = uint32_t(argInt(args, "dma_payload", 65536));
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
        payload = std::max(align, payload / align * align);
        write32(KC705_ORX_PKT_BYTES, payload);
        return std::make_unique<XdmaRxLink>(dev_ + "_c2h_0", KC705_PKT_HDR_BYTES + payload);
    }
    std::unique_ptr<TxLink> openTx(const StreamConfig &cfg) override
    {
        uint32_t align = kc705_payload_align(cfg.format);
        return std::make_unique<XdmaTxLink>(dev_ + "_h2c_0", rxPayload_ / align * align);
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
