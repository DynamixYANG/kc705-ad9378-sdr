#include <gtest/gtest.h>

#include <unistd.h>

#include <cstdio>
#include <fstream>
#include <vector>

#include "kc705/Transport.hpp"
#include "kc705/kc705_regmap.h"

using namespace kc705;

// The XDMA user BAR is a mmap'able file; a regular file stands in for it.
TEST(Pcie, RegisterAccessThroughMmap)
{
    char dir[] = "/tmp/kc705pcieXXXXXX";
    ASSERT_NE(mkdtemp(dir), nullptr);
    std::string dev = std::string(dir) + "/xdma7";
    {
        std::vector<uint32_t> bar(0x20000 / 4, 0);
        bar[KC705_SYS_DEVICE_ID / 4] = KC705_DEVICE_ID;
        bar[KC705_SYS_DNA_LO / 4] = 0x12345678;
        std::ofstream f(dev + "_user", std::ios::binary);
        f.write(reinterpret_cast<const char *>(bar.data()), std::streamsize(bar.size() * 4));
    }
    Args a{{"dev", dev}};
    auto t = makePcieTransport(a);
    EXPECT_EQ(t->kind(), "pcie");
    EXPECT_EQ(t->read32(KC705_SYS_DEVICE_ID), KC705_DEVICE_ID);
    t->write32(KC705_SYS_SCRATCH, 0xA5A5F00D);
    EXPECT_EQ(t->read32(KC705_SYS_SCRATCH), 0xA5A5F00Du);
    write64(*t, KC705_TIME_SET_LO, 0x1122334455667788ull);
    EXPECT_EQ(t->read32(KC705_TIME_SET_HI), 0x11223344u);
    EXPECT_THROW(t->read32(0x40000), Error);

    auto found = discoverPcie({{"dev_glob", std::string(dir) + "/xdma*_user"}});
    ASSERT_EQ(found.size(), 1u);
    EXPECT_EQ(found[0]["dev"], dev);
    EXPECT_EQ(found[0]["serial"], "00000012345678");
    t.reset();
    std::remove((dev + "_user").c_str());
    rmdir(dir);
}

TEST(Pcie, MissingDevice) { EXPECT_THROW(makePcieTransport({{"dev", "/nonexistent/xdma0"}}), Error); }

// ---- receive prefetcher (PrefetchRx.hpp), with a fake XDMA reader ----
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

#include "PrefetchRx.hpp"

namespace {
// Packets of `len` bytes whose first 4 bytes are a sequence number.
struct FakeC2h {
    std::atomic<uint32_t> seq{0};
    uint32_t count;
    size_t len;
    explicit FakeC2h(uint32_t n, size_t l) : count(n), len(l) {}
    ssize_t read(uint8_t *b, size_t cap)
    {
        uint32_t s = seq.load();
        if (s >= count) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return 0;   // driver timeout: no data
        }
        size_t n = std::min(len, cap);
        std::memset(b, 0, n);
        std::memcpy(b, &s, 4);
        seq++;
        return ssize_t(n);
    }
};
} // namespace

TEST(Prefetch, DeliversPacketsInOrderWhileConsumerIsSlow)
{
    FakeC2h dev(200, 1000);
    PrefetchRx rx([&](uint8_t *b, size_t c) { return dev.read(b, c); }, 1000, 8);
    std::vector<uint8_t> buf(2000);
    for (uint32_t i = 0; i < 200; i++) {
        if (i % 50 == 0) std::this_thread::sleep_for(std::chrono::milliseconds(5));   // consumer stall
        size_t n = rx.recv(buf.data(), buf.size(), 1000000);
        ASSERT_EQ(n, 1000u);
        uint32_t s;
        std::memcpy(&s, buf.data(), 4);
        ASSERT_EQ(s, i);
    }
    EXPECT_EQ(rx.recv(buf.data(), buf.size(), 20000), 0u);   // timeout, nothing left
    auto st = rx.stats();
    EXPECT_EQ(st.packets, 200u);
    EXPECT_GE(st.readerWaits, 1u);      // ring filled during the stalls
    EXPECT_LE(st.maxQueued, 8u);
    EXPECT_EQ(st.oversize, 0u);
}

TEST(Prefetch, DropsPacketsThatOverflowTheBuffer)
{
    // reads: 100, 6000 (fills the buffer: packet boundary lost), 300 (its tail), 200
    std::vector<size_t> lens{100, 6000, 300, 200};
    size_t k = 0;
    PrefetchRx rx(
        [&](uint8_t *b, size_t cap) -> ssize_t {
            if (k >= lens.size()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                return 0;
            }
            size_t n = std::min(lens[k++], cap);
            std::memset(b, int(n & 0xFF), n);
            return ssize_t(n);
        },
        1000, 4);
    std::vector<uint8_t> buf(8000);
    EXPECT_EQ(rx.recv(buf.data(), buf.size(), 1000000), 100u);
    EXPECT_EQ(rx.recv(buf.data(), buf.size(), 1000000), 200u);
    EXPECT_EQ(rx.stats().oversize, 1u);
}

TEST(Prefetch, StopInterruptsABlockedRead)
{
    std::mutex m;
    std::condition_variable cv;
    bool poked = false;
    {
        PrefetchRx rx(
            [&](uint8_t *, size_t) -> ssize_t {
                std::unique_lock<std::mutex> lk(m);
                cv.wait(lk, [&] { return poked; });   // blocks like an idle C2H channel
                poked = false;
                return 0;                             // EINTR
            },
            1000, 4,
            [&](std::thread &) {
                std::lock_guard<std::mutex> lk(m);
                poked = true;
                cv.notify_all();
            });
        std::vector<uint8_t> buf(1000);
        EXPECT_EQ(rx.recv(buf.data(), buf.size(), 10000), 0u);
    }   // destructor must return
    SUCCEED();
}

TEST(Prefetch, ReaderErrorReachesTheConsumerAfterQueuedPackets)
{
    int k = 0;
    PrefetchRx rx([&](uint8_t *b, size_t) -> ssize_t {
        if (k++ == 0) { b[0] = 7; return 64; }
        return -EIO;
    }, 1000, 4);
    std::vector<uint8_t> buf(1000);
    EXPECT_EQ(rx.recv(buf.data(), buf.size(), 1000000), 64u);
    EXPECT_THROW(rx.recv(buf.data(), buf.size(), 1000000), std::runtime_error);
}

#include "PacketFramer.hpp"
#include "kc705/kc705_packet.h"

static std::vector<uint8_t> makePkt(uint32_t seq, uint32_t payload, uint32_t flags = 0)
{
    std::vector<uint8_t> p(KC705_PKT_HDR_BYTES + payload, 0x5A);
    kc705_put32(p.data() + 0, (KC705_PKT_MAGIC << 16) | KC705_PKT_VERSION);
    kc705_put32(p.data() + 4, flags | KC705_PKT_TYPE_ORX_DATA | (1u << 4));
    kc705_put32(p.data() + 8, seq);
    kc705_put32(p.data() + 12, payload);
    for (int i = 16; i < 32; i++) p[size_t(i)] = 0;
    return p;
}

TEST(Framer, SplitsPacketsAcrossAndWithinReadsAndSkipsFiller)
{
    PacketFramer f(70000);
    std::vector<uint8_t> stream;
    auto add = [&](const std::vector<uint8_t> &v) { stream.insert(stream.end(), v.begin(), v.end()); };
    add(std::vector<uint8_t>(48, 0x11));                // stale tail of an earlier packet
    add(makePkt(7, 65504));                              // exactly 64 KB
    add(std::vector<uint8_t>(65536 - 32, 0));            // descriptor filler after a split packet
    add(makePkt(8, 160));
    add(makePkt(9, 16));
    std::vector<uint8_t> out(70000);
    std::vector<uint32_t> seqs;
    for (size_t pos = 0; pos < stream.size(); pos += 5000) {   // reads of 5000 bytes, unrelated to packets
        f.push(stream.data() + pos, std::min<size_t>(5000, stream.size() - pos));
        size_t n;
        while ((n = f.pop(out.data(), out.size())) > 0) {
            kc705_pkt_hdr_t h;
            ASSERT_EQ(kc705_pkt_decode(out.data(), uint32_t(n), &h), 0);
            seqs.push_back(h.seq);
        }
    }
    EXPECT_EQ(seqs, (std::vector<uint32_t>{7, 8, 9}));
    EXPECT_EQ(f.skippedBytes(), 48u + 65536 - 32);
    EXPECT_EQ(f.buffered(), 0u);
}

// The XDMA C2H device stands in as a FIFO: the prefetch thread blocks in read() like on an idle channel,
// and closing the stream must break it out (signal, no SA_RESTART) instead of waiting for data.
#include <fcntl.h>
#include <sys/stat.h>

TEST(Pcie, PrefetchThreadReadsC2hAndStopsWhenIdle)
{
    char dir[] = "/tmp/kc705pcieXXXXXX";
    ASSERT_NE(mkdtemp(dir), nullptr);
    std::string dev = std::string(dir) + "/xdma7";
    {
        std::vector<uint32_t> bar(0x20000 / 4, 0);
        std::ofstream f(dev + "_user", std::ios::binary);
        f.write(reinterpret_cast<const char *>(bar.data()), std::streamsize(bar.size() * 4));
    }
    std::string c2h = dev + "_c2h_0";
    ASSERT_EQ(mkfifo(c2h.c_str(), 0600), 0);
    int wfd = ::open(c2h.c_str(), O_RDWR);   // keeps the FIFO open, so the link's open() does not block
    ASSERT_GE(wfd, 0);
    auto t = makePcieTransport({{"dev", dev}, {"rx_bufs", "4"}});
    StreamConfig cfg;
    cfg.payloadBytes = 1024;
    auto link = t->openRx(cfg);
    EXPECT_EQ(t->read32(KC705_ORX_PKT_BYTES), 1024u);
    std::vector<uint8_t> pkt = makePkt(0, 160, KC705_PKT_FLAG_SOB), buf(4096);
    ASSERT_EQ(::write(wfd, pkt.data(), pkt.size()), ssize_t(pkt.size()));
    EXPECT_EQ(link->recv(buf.data(), buf.size(), 1000000), 192u);
    EXPECT_EQ(buf[191], 0x5A);
    EXPECT_EQ(link->recv(buf.data(), buf.size(), 20000), 0u);   // nothing more: timeout
    auto t0 = std::chrono::steady_clock::now();
    link.reset();                                                // reader is blocked in read()
    EXPECT_LT(std::chrono::steady_clock::now() - t0, std::chrono::seconds(1));
    ::close(wfd);
    t.reset();
    std::remove(c2h.c_str());
    std::remove((dev + "_user").c_str());
    rmdir(dir);
}

TEST(Pcie, RxLinkDropsStaleDataUntilStartOfBurst)
{
    char dir[] = "/tmp/kc705pcieXXXXXX";
    ASSERT_NE(mkdtemp(dir), nullptr);
    std::string dev = std::string(dir) + "/xdma7";
    {
        std::vector<uint32_t> bar(0x20000 / 4, 0);
        std::ofstream f(dev + "_user", std::ios::binary);
        f.write(reinterpret_cast<const char *>(bar.data()), std::streamsize(bar.size() * 4));
    }
    std::string c2h = dev + "_c2h_0";
    ASSERT_EQ(mkfifo(c2h.c_str(), 0600), 0);
    int wfd = ::open(c2h.c_str(), O_RDWR);
    ASSERT_GE(wfd, 0);
    {
        auto t = makePcieTransport({{"dev", dev}});
        StreamConfig cfg;
        cfg.payloadBytes = 1u << 20;                                   // capped to one C2H descriptor
        auto link = t->openRx(cfg);
        EXPECT_EQ(t->read32(KC705_ORX_PKT_BYTES), 65504u);
        std::vector<uint8_t> w;
        for (auto &p : {makePkt(41, 64), makePkt(42, 64), makePkt(0, 64, KC705_PKT_FLAG_SOB), makePkt(1, 64)})
            w.insert(w.end(), p.begin(), p.end());
        ASSERT_EQ(::write(wfd, w.data(), w.size()), ssize_t(w.size()));
        std::vector<uint8_t> buf(70000);
        kc705_pkt_hdr_t h;
        ASSERT_EQ(link->recv(buf.data(), buf.size(), 1000000), 96u);
        ASSERT_EQ(kc705_pkt_decode(buf.data(), 96, &h), 0);
        EXPECT_EQ(h.seq, 0u);
        ASSERT_EQ(link->recv(buf.data(), buf.size(), 1000000), 96u);
        ASSERT_EQ(kc705_pkt_decode(buf.data(), 96, &h), 0);
        EXPECT_EQ(h.seq, 1u);
    }
    ::close(wfd);
    std::remove(c2h.c_str());
    std::remove((dev + "_user").c_str());
    rmdir(dir);
}

TEST(Prefetch, SchedulingOptionsApplyOrFallBack)
{
    PrefetchSched sc;
    sc.rtPriority = 50;   // granted when the process may (root / CAP_SYS_NICE), else normal scheduling
    sc.cpu = 0;
    PrefetchRx rx(
        [&](uint8_t *, size_t) -> ssize_t {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return 0;
        },
        1000, 2, nullptr, true, sc);
    rx.waitStarted();
    auto st = rx.stats();
    EXPECT_TRUE(st.pinned);
    std::printf("receive thread: realtime=%d pinned=%d\n", int(st.realtime), int(st.pinned));
    std::vector<uint8_t> buf(100);
    EXPECT_EQ(rx.recv(buf.data(), buf.size(), 5000), 0u);
}

// ---- Tx writes kept in flight (AioWriter.hpp); a regular file stands in for <dev>_h2c_0 ----
#include "AioWriter.hpp"

namespace {
std::vector<uint8_t> readAll(const std::string &path)
{
    std::ifstream f(path, std::ios::binary);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(f), {});
}
} // namespace

TEST(Aio, QueuedWritesLandInOrder)
{
    char path[] = "/tmp/kc705aioXXXXXX";
    int fd = mkstemp(path);
    ASSERT_GE(fd, 0);
    std::vector<uint8_t> want;
    {
        AioWriter w(fd, 4096, 8);
        ASSERT_TRUE(w.ok());
        for (uint32_t i = 0; i < 300; i++) {
            std::vector<uint8_t> p(64 + (i * 37) % 4000);
            for (size_t k = 0; k < p.size(); k++) p[k] = uint8_t(i + k);
            ASSERT_TRUE(w.send(p.data(), p.size(), 1000000));
            EXPECT_LE(w.inFlight(), 8u);
            want.insert(want.end(), p.begin(), p.end());
        }
        EXPECT_TRUE(w.drain(1000000));
        EXPECT_EQ(w.inFlight(), 0u);
    }
    ::close(fd);
    EXPECT_EQ(readAll(path), want);
    std::remove(path);
}

TEST(Pcie, TxLinkWritesPacketsInOrderWithAndWithoutInflight)
{
    char dir[] = "/tmp/kc705pcieXXXXXX";
    ASSERT_NE(mkdtemp(dir), nullptr);
    std::string dev = std::string(dir) + "/xdma7";
    {
        std::vector<uint32_t> bar(0x20000 / 4, 0);
        std::ofstream f(dev + "_user", std::ios::binary);
        f.write(reinterpret_cast<const char *>(bar.data()), std::streamsize(bar.size() * 4));
    }
    std::string h2c = dev + "_h2c_0";
    for (const char *inflight : {"16", "0"}) {
        { std::ofstream(h2c, std::ios::binary | std::ios::trunc); }
        std::vector<uint8_t> want;
        {
            auto t = makePcieTransport({{"dev", dev}, {"tx_inflight", inflight}});
            auto link = t->openTx(StreamConfig{});
            for (uint32_t i = 0; i < 100; i++) {
                std::vector<uint8_t> pkt = makePkt(i, 1024, i ? 0 : KC705_PKT_FLAG_SOB);
                ASSERT_TRUE(link->send(pkt.data(), pkt.size(), 1000000));
                want.insert(want.end(), pkt.begin(), pkt.end());
            }
        } // link closes: queued writes complete first
        EXPECT_EQ(readAll(h2c), want) << "tx_inflight=" << inflight;
    }
    std::remove(h2c.c_str());
    std::remove((dev + "_user").c_str());
    rmdir(dir);
}

TEST(Pcie, TxSchedulingOptionsApplyToTheSendingThread)
{
    char dir[] = "/tmp/kc705pcieXXXXXX";
    ASSERT_NE(mkdtemp(dir), nullptr);
    std::string dev = std::string(dir) + "/xdma7";
    {
        std::vector<uint32_t> bar(0x20000 / 4, 0);
        std::ofstream f(dev + "_user", std::ios::binary);
        f.write(reinterpret_cast<const char *>(bar.data()), std::streamsize(bar.size() * 4));
    }
    std::string h2c = dev + "_h2c_0";
    { std::ofstream(h2c, std::ios::binary); }
    auto t = makePcieTransport({{"dev", dev}, {"tx_rt_prio", "10"}, {"tx_cpu", "0"}});
    auto link = t->openTx(StreamConfig{});
    int policy = -1, ncpu = -1;
    std::thread th([&] {
        std::vector<uint8_t> pkt = makePkt(0, 64, KC705_PKT_FLAG_SOB);
        EXPECT_TRUE(link->send(pkt.data(), pkt.size(), 1000000));
        sched_param sp{};
        pthread_getschedparam(pthread_self(), &policy, &sp);
        cpu_set_t set;
        CPU_ZERO(&set);
        pthread_getaffinity_np(pthread_self(), sizeof(set), &set);
        ncpu = CPU_COUNT(&set);
    });
    th.join();
    EXPECT_TRUE(policy == SCHED_FIFO || policy == SCHED_OTHER);   // SCHED_OTHER where RT is not permitted
    EXPECT_EQ(ncpu, 1);
    link.reset();
    t.reset();
    std::remove(h2c.c_str());
    std::remove((dev + "_user").c_str());
    rmdir(dir);
}

TEST(Aio, LargerPacketThanTheBuffersStillLandsInOrder)
{
    char path[] = "/tmp/kc705aioXXXXXX";
    int fd = mkstemp(path);
    ASSERT_GE(fd, 0);
    std::vector<uint8_t> want;
    {
        AioWriter w(fd, 1000, 4);
        ASSERT_TRUE(w.ok());
        for (size_t len : {500u, 1000u, 9000u, 300u}) {
            std::vector<uint8_t> p(len);
            for (size_t k = 0; k < len; k++) p[k] = uint8_t(len + k);
            ASSERT_TRUE(w.send(p.data(), p.size(), 1000000));
            want.insert(want.end(), p.begin(), p.end());
        }
    }
    ::close(fd);
    EXPECT_EQ(readAll(path), want);
    std::remove(path);
}
