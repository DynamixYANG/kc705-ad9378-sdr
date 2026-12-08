// 10GbE / UDP backend: control port for registers, data port for samples, credit-based Tx flow control.
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstring>
#include <map>
#include <mutex>

#include "kc705/Transport.hpp"
#include "kc705/kc705_packet.h"
#include "kc705/kc705_regmap.h"

namespace kc705 {

namespace {

constexpr uint32_t kCtlMagic = 0x4B43544C; // "KCTL"
constexpr uint8_t kOpRead = 1, kOpWrite = 2, kOpDiscover = 3;
constexpr size_t kCtlHdrWords = 5;
constexpr size_t kCtlMaxWords = 256;

struct Fd {
    int fd = -1;
    Fd() = default;
    explicit Fd(int f) : fd(f) {}
    Fd(const Fd &) = delete;
    Fd &operator=(const Fd &) = delete;
    ~Fd()
    {
        if (fd >= 0) ::close(fd);
    }
};

int udpSocket(int bufBytes)
{
    int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) throw Error(std::string("socket: ") + std::strerror(errno));
    if (bufBytes > 0) {
        ::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &bufBytes, sizeof(bufBytes));
        ::setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &bufBytes, sizeof(bufBytes));
    }
    sockaddr_in any{};
    any.sin_family = AF_INET;
    any.sin_addr.s_addr = htonl(INADDR_ANY);
    any.sin_port = 0;
    if (::bind(fd, reinterpret_cast<sockaddr *>(&any), sizeof(any)) < 0) {
        ::close(fd);
        throw Error(std::string("bind: ") + std::strerror(errno));
    }
    return fd;
}

sockaddr_in makeAddr(const std::string &ip, uint16_t port)
{
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    if (::inet_pton(AF_INET, ip.c_str(), &a.sin_addr) != 1) throw Error("bad IPv4 address '" + ip + "'");
    return a;
}

uint16_t localPort(int fd)
{
    sockaddr_in a{};
    socklen_t len = sizeof(a);
    ::getsockname(fd, reinterpret_cast<sockaddr *>(&a), &len);
    return ntohs(a.sin_port);
}

// Wait for readability; returns false on timeout.
bool waitReadable(int fd, long timeoutUs)
{
    pollfd p{fd, POLLIN, 0};
    int ms = timeoutUs <= 0 ? 0 : int((timeoutUs + 999) / 1000);
    int r = ::poll(&p, 1, ms);
    return r > 0;
}

void putWords(uint8_t *b, const uint32_t *w, size_t n)
{
    for (size_t i = 0; i < n; i++) kc705_put32(b + 4 * i, w[i]);
}

// ------------------------------------------------------------------------------------------- links

class UdpRxLink : public RxLink {
public:
    UdpRxLink(int fd, size_t maxPkt) : fd_(fd), max_(maxPkt) {}
    size_t recv(uint8_t *buf, size_t cap, long timeoutUs) override
    {
        for (;;) {
            ssize_t n = ::recv(fd_.fd, buf, cap, MSG_DONTWAIT);
            if (n >= 0) return size_t(n);
            if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
                throw Error(std::string("UDP recv: ") + std::strerror(errno));
            if (!waitReadable(fd_.fd, timeoutUs)) return 0;
            timeoutUs = 0; // one wait only; the datagram is there now
        }
    }
    size_t maxPacket() const override { return max_; }

private:
    Fd fd_;
    size_t max_;
};

class UdpTxLink : public TxLink {
public:
    UdpTxLink(int fd, sockaddr_in dst, uint32_t window, size_t maxPayload)
        : fd_(fd), dst_(dst), window_(window), credit_(window), maxPayload_(maxPayload)
    {
    }

    bool send(const uint8_t *pkt, size_t n, long timeoutUs) override
    {
        const uint32_t seq = kc705_get32(pkt + 8);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::microseconds(timeoutUs);
        for (;;) {
            drainCredits(0);
            if (inFlight() + n <= credit_) break;
            long left = long(std::chrono::duration_cast<std::chrono::microseconds>(deadline - std::chrono::steady_clock::now()).count());
            if (left <= 0) return false;
            drainCredits(left);
        }
        ssize_t r = ::sendto(fd_.fd, pkt, n, 0, reinterpret_cast<const sockaddr *>(&dst_), sizeof(dst_));
        if (r < 0) throw Error(std::string("UDP send: ") + std::strerror(errno));
        sent_[seq] = n;
        return true;
    }
    size_t maxPayload() const override { return maxPayload_; }

private:
    size_t inFlight() const
    {
        size_t s = 0;
        for (auto &kv : sent_) s += kv.second;
        return s;
    }

    // Apply credit packets: drop everything up to credit.seq, window = credit bytes free.
    void drainCredits(long timeoutUs)
    {
        uint8_t buf[64];
        bool first = true;
        for (;;) {
            ssize_t n = ::recv(fd_.fd, buf, sizeof(buf), MSG_DONTWAIT);
            if (n < 0) {
                if (!first || !waitReadable(fd_.fd, timeoutUs)) return;
                first = false;
                continue;
            }
            first = false;
            kc705_pkt_hdr_t h;
            if (kc705_pkt_decode(buf, uint32_t(n), &h) != 0 || h.type != KC705_PKT_TYPE_TX_CREDIT) continue;
            // erase seq <= h.seq (mod 2^32, relative to the oldest outstanding)
            while (!sent_.empty() && int32_t(sent_.begin()->first - h.seq) <= 0) sent_.erase(sent_.begin());
            credit_ = std::min<uint32_t>(h.credit, window_);
            timeoutUs = 0;
        }
    }

    Fd fd_;
    sockaddr_in dst_;
    uint32_t window_, credit_;
    size_t maxPayload_;
    std::map<uint32_t, size_t> sent_; // seq -> bytes; NB: ordered by seq, fine until wrap (2^32 packets)
};

// ------------------------------------------------------------------------------------------- transport

class UdpTransport : public Transport {
public:
    explicit UdpTransport(const Args &args)
        : ip_(argOr(args, "addr", "192.168.10.2")),
          ctrlPort_(uint16_t(argInt(args, "ctrl_port", KC705_UDP_CTRL_PORT))),
          dataPort_(uint16_t(argInt(args, "data_port", KC705_UDP_DATA_PORT))),
          timeoutMs_(int(argInt(args, "timeout_ms", 100))),
          retries_(int(argInt(args, "retries", 5))),
          sockBuf_(int(argInt(args, "sock_buf", 64 << 20))),
          ctl_(udpSocket(0))
    {
        sockaddr_in dst = makeAddr(ip_, ctrlPort_);
        if (::connect(ctl_.fd, reinterpret_cast<sockaddr *>(&dst), sizeof(dst)) < 0)
            throw Error("connect " + ip_ + ": " + std::strerror(errno));
        sockaddr_in me{};
        socklen_t len = sizeof(me);
        ::getsockname(ctl_.fd, reinterpret_cast<sockaddr *>(&me), &len);
        hostIp_ = ntohl(me.sin_addr.s_addr);
        seq_ = uint16_t(::getpid());
    }

    std::string kind() const override { return "sfp"; }
    uint32_t transportId() const override { return KC705_TRANSPORT_SFP; }
    std::string address() const override { return ip_; }

    uint32_t read32(uint32_t addr) override
    {
        uint32_t v;
        transact(kOpRead, addr, nullptr, 1, &v);
        return v;
    }
    void write32(uint32_t addr, uint32_t value) override { transact(kOpWrite, addr, &value, 1, nullptr); }
    void readBlock(uint32_t addr, uint32_t *out, size_t words) override
    {
        for (size_t i = 0; i < words; i += kCtlMaxWords) {
            size_t n = std::min(kCtlMaxWords, words - i);
            transact(kOpRead, addr + uint32_t(4 * i), nullptr, n, out + i);
        }
    }
    void writeBlock(uint32_t addr, const uint32_t *in, size_t words) override
    {
        for (size_t i = 0; i < words; i += kCtlMaxWords) {
            size_t n = std::min(kCtlMaxWords, words - i);
            transact(kOpWrite, addr + uint32_t(4 * i), in + i, n, nullptr);
        }
    }

    std::unique_ptr<RxLink> openRx(const StreamConfig &cfg) override
    {
        int fd = udpSocket(sockBuf_);
        uint32_t payload = cfg.payloadBytes ? cfg.payloadBytes : 8192;
        payload = std::min<uint32_t>(payload, 8192) / kc705_payload_align(cfg.format) * kc705_payload_align(cfg.format);
        write32(KC705_XPORT_HOST_IP, hostIp_);
        write32(KC705_XPORT_HOST_RX_PORT, localPort(fd));
        write32(KC705_XPORT_UDP_PAYLOAD, payload);
        return std::make_unique<UdpRxLink>(fd, KC705_PKT_HDR_BYTES + 9000);
    }

    std::unique_ptr<TxLink> openTx(const StreamConfig &cfg) override
    {
        int fd = udpSocket(sockBuf_);
        write32(KC705_XPORT_HOST_IP, hostIp_);
        write32(KC705_XPORT_HOST_TX_PORT, localPort(fd));
        uint32_t window = read32(KC705_TX_FIFO_SIZE);
        if (window == 0) window = 65536;
        uint32_t align = kc705_payload_align(cfg.format);
        size_t maxPayload = std::min<uint32_t>(8160, window / 2) / align * align; // <= 8192 + header in a 9000 MTU
        return std::make_unique<UdpTxLink>(fd, makeAddr(ip_, dataPort_), window, maxPayload);
    }

private:
    void transact(uint8_t op, uint32_t addr, const uint32_t *wdata, size_t count, uint32_t *rdata)
    {
        std::lock_guard<std::mutex> g(mu_);
        const uint16_t seq = ++seq_;
        uint8_t req[4 * (kCtlHdrWords + kCtlMaxWords)];
        uint32_t hdr[kCtlHdrWords] = {kCtlMagic, (uint32_t(seq) << 16) | op, addr, uint32_t(count), 0};
        putWords(req, hdr, kCtlHdrWords);
        size_t reqLen = 4 * kCtlHdrWords;
        if (op == kOpWrite) {
            putWords(req + reqLen, wdata, count);
            reqLen += 4 * count;
        }
        uint8_t resp[4 * (kCtlHdrWords + kCtlMaxWords) + 64];
        for (int attempt = 0; attempt <= retries_; attempt++) {
            if (::send(ctl_.fd, req, reqLen, 0) < 0) throw Error(std::string("UDP control send: ") + std::strerror(errno));
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs_);
            for (;;) {
                long left = long(std::chrono::duration_cast<std::chrono::microseconds>(deadline - std::chrono::steady_clock::now()).count());
                if (left <= 0 || !waitReadable(ctl_.fd, left)) break;
                ssize_t n = ::recv(ctl_.fd, resp, sizeof(resp), MSG_DONTWAIT);
                if (n < ssize_t(4 * kCtlHdrWords)) continue;
                if (kc705_get32(resp) != kCtlMagic) continue;
                uint32_t w1 = kc705_get32(resp + 4);
                if ((w1 >> 16) != seq || (w1 & 0x7F) != op || !(w1 & 0x80)) continue; // stale reply
                uint32_t status = kc705_get32(resp + 16);
                if (status) {
                    char buf[96];
                    std::snprintf(buf, sizeof(buf), "UDP control: %s at 0x%08x failed, status %u", op == kOpRead ? "read" : "write", addr, status);
                    throw Error(buf);
                }
                if (op == kOpRead) {
                    if (size_t(n) < 4 * (kCtlHdrWords + count)) throw Error("UDP control: short read reply");
                    for (size_t i = 0; i < count; i++) rdata[i] = kc705_get32(resp + 4 * (kCtlHdrWords + i));
                }
                return;
            }
        }
        throw Error("no response from KC705 at " + ip_ + ":" + std::to_string(ctrlPort_) + " (check cable, IP and MTU)");
    }

    std::string ip_;
    uint16_t ctrlPort_, dataPort_;
    int timeoutMs_, retries_, sockBuf_;
    Fd ctl_;
    uint32_t hostIp_ = 0;
    std::mutex mu_;
    uint16_t seq_;
};

} // namespace

std::unique_ptr<Transport> makeUdpTransport(const Args &args) { return std::make_unique<UdpTransport>(args); }

std::vector<Args> discoverUdp(const Args &hint)
{
    std::vector<Args> out;
    const std::string target = argOr(hint, "addr", "255.255.255.255");
    const uint16_t port = uint16_t(argInt(hint, "ctrl_port", KC705_UDP_CTRL_PORT));
    const int waitMs = int(argInt(hint, "discover_ms", 200));
    Fd s(udpSocket(0));
    int one = 1;
    ::setsockopt(s.fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
    sockaddr_in dst;
    try {
        dst = makeAddr(target, port);
    } catch (...) {
        return out;
    }
    uint8_t req[4 * kCtlHdrWords];
    uint32_t hdr[kCtlHdrWords] = {kCtlMagic, (0x0001u << 16) | kOpDiscover, 0, 0, 0};
    putWords(req, hdr, kCtlHdrWords);
    if (::sendto(s.fd, req, sizeof(req), 0, reinterpret_cast<sockaddr *>(&dst), sizeof(dst)) < 0) return out;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(waitMs);
    for (;;) {
        long left = long(std::chrono::duration_cast<std::chrono::microseconds>(deadline - std::chrono::steady_clock::now()).count());
        if (left <= 0 || !waitReadable(s.fd, left)) break;
        uint8_t resp[256];
        sockaddr_in from{};
        socklen_t flen = sizeof(from);
        ssize_t n = ::recvfrom(s.fd, resp, sizeof(resp), 0, reinterpret_cast<sockaddr *>(&from), &flen);
        if (n < ssize_t(4 * (kCtlHdrWords + 7)) || kc705_get32(resp) != kCtlMagic) continue;
        if ((kc705_get32(resp + 4) & 0x7F) != kOpDiscover) continue;
        const uint8_t *d = resp + 4 * kCtlHdrWords;
        if (kc705_get32(d) != KC705_DEVICE_ID) continue;
        char ip[INET_ADDRSTRLEN];
        ::inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));
        uint64_t dna = uint64_t(kc705_get32(d + 12)) | (uint64_t(kc705_get32(d + 16)) << 32);
        char ser[32];
        std::snprintf(ser, sizeof(ser), "%014llx", (unsigned long long)dna);
        Args a;
        a["transport"] = "sfp";
        a["addr"] = ip;
        if (port != KC705_UDP_CTRL_PORT) a["ctrl_port"] = std::to_string(port);
        if (hint.count("data_port")) a["data_port"] = hint.at("data_port");
        a["serial"] = ser;
        a["label"] = std::string("KC705 AD9378 [sfp ") + ip + "]";
        out.push_back(a);
    }
    return out;
}

} // namespace kc705
