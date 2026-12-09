#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>

#include "MockTransport.hpp"
#include "kc705/Device.hpp"
#include "kc705/kc705_regmap.h"

using namespace kc705;

namespace {
// The stream engine and wire format handle two ORx slots; the AD9378-2 image enables one (see test_rpc).
sim::ModelOptions twoOrx()
{
    sim::ModelOptions o;
    o.numOrx = 2;
    return o;
}
struct Fixture : public ::testing::Test {
    std::shared_ptr<sim::DeviceModel> m = std::make_shared<sim::DeviceModel>(twoOrx());
    Device dev{makeMockTransport(m)};
};
} // namespace

using Stream = Fixture;

TEST_F(Stream, RxContinuousTimestamps)
{
    auto rx = dev.makeRx({0, 1}, HostFormat::CS16, KC705_FORMAT_SC16, 4096);
    rx->start();
    std::vector<int16_t> a(2 * 700), b(2 * 700);
    void *bufs[2] = {a.data(), b.data()};
    uint64_t expect = 0;
    bool first = true;
    size_t total = 0, last = 0;
    for (int i = 0; i < 20; i++) {
        int flags = 0;
        uint64_t t = 0;
        int n = rx->read(bufs, 700, flags, t, 100000);
        ASSERT_GT(n, 0);
        ASSERT_TRUE(flags & kFlagHasTime);
        if (!first) {
            EXPECT_EQ(t, expect);
        }
        first = false;
        expect = t + uint64_t(n);
        total += size_t(n);
        last = size_t(n);
    }
    EXPECT_GT(total, 5000u);
    EXPECT_EQ(rx->stats().seqErrors, 0u);
    // the simulated CW tone is present (default -20 dBFS at full ORx gain)
    double p = 0;
    for (size_t i = 0; i < 2 * last; i++) p += double(a[i]) * a[i];
    p /= double(last) * 32767.0 * 32767.0;
    EXPECT_NEAR(10 * std::log10(p), -20.0, 0.5);
    rx->stop();
}

TEST_F(Stream, RxFiniteAndTimedStart)
{
    dev.setTime(1000, false);
    EXPECT_EQ(dev.timeNow(), 1000u);
    auto rx = dev.makeRx({0}, HostFormat::CF32, KC705_FORMAT_SC16, 1024);
    rx->start(true, 5000, 1000);
    std::vector<float> a(2 * 2000);
    void *bufs[1] = {a.data()};
    size_t got = 0;
    uint64_t firstT = 0;
    int flags = 0;
    while (true) {
        uint64_t t;
        int n = rx->read(bufs, 2000, flags, t, 100000);
        ASSERT_GT(n, 0);
        if (!got) firstT = t;
        got += size_t(n);
        if (flags & kFlagEndBurst) break;
    }
    EXPECT_EQ(firstT, 5000u);
    EXPECT_EQ(got, 1000u);
    int flags2;
    uint64_t t2;
    EXPECT_EQ(rx->read(bufs, 10, flags2, t2, 1000), kTimeout);
}

TEST_F(Stream, OverflowReportedOnce)
{
    auto rx = dev.makeRx({0}, HostFormat::CS16, KC705_FORMAT_SC16, 1024);
    rx->start();
    std::vector<int16_t> a(2 * 256);
    void *bufs[1] = {a.data()};
    int flags;
    uint64_t t0, t1;
    ASSERT_EQ(rx->read(bufs, 256, flags, t0, 100000), 256);
    m->injectOverflow(10000);
    EXPECT_EQ(rx->read(bufs, 256, flags, t1, 100000), kOverflow);
    ASSERT_EQ(rx->read(bufs, 256, flags, t1, 100000), 256);
    EXPECT_EQ(t1, t0 + 256 + 10000);
    EXPECT_EQ(dev.transport().read32(KC705_ORX_OVERFLOWS), 1u);
}

// Tx timed burst -> digital loopback -> ORx: exact samples at the right time.
static void loopback(Device &dev, uint8_t wf, std::vector<size_t> txCh, std::vector<size_t> rxCh)
{
    dev.transport().write32(KC705_ORX_SRC, 2);
    const size_t n = 1000;
    std::vector<std::vector<int16_t>> w(txCh.size(), std::vector<int16_t>(2 * n));
    for (size_t c = 0; c < txCh.size(); c++)
        for (size_t i = 0; i < n; i++) {
            w[c][2 * i] = int16_t(((int(i) * 37 + int(txCh[c]) * 1000) % 4000 - 2000) * 16);
            w[c][2 * i + 1] = int16_t(-w[c][2 * i]);
        }
    auto tx = dev.makeTx(txCh, HostFormat::CS16, wf);
    tx->start();
    auto rx = dev.makeRx(rxCh, HostFormat::CS16, wf, 2048);
    const uint64_t T = 3000;
    std::vector<const void *> tb;
    for (auto &v : w) tb.push_back(v.data());
    rx->start(true, 2000, 4000); // ORx running: the model's time now follows ORx consumption
    ASSERT_EQ(tx->write(tb.data(), n, kFlagHasTime | kFlagEndBurst, T, 100000), int(n));
    std::vector<std::vector<int16_t>> r(rxCh.size(), std::vector<int16_t>(2 * 4000));
    size_t got = 0;
    int flags = 0;
    while (!(flags & kFlagEndBurst)) {
        std::vector<void *> rb;
        for (auto &v : r) rb.push_back(v.data() + 2 * got);
        uint64_t t;
        int k = rx->read(rb.data(), 4000 - got, flags, t, 100000);
        ASSERT_GT(k, 0);
        if (got == 0) {
            EXPECT_EQ(t, 2000u);
        }
        got += size_t(k);
    }
    ASSERT_EQ(got, 4000u);
    for (size_t rc = 0; rc < rxCh.size(); rc++) {
        auto it = std::find(txCh.begin(), txCh.end(), rxCh[rc]);
        for (size_t i = 0; i < 4000; i++) {
            int16_t ei = 0, eq = 0;
            if (it != txCh.end() && i >= 1000 && i < 1000 + n) {
                ei = w[size_t(it - txCh.begin())][2 * (i - 1000)];
                eq = w[size_t(it - txCh.begin())][2 * (i - 1000) + 1];
            }
            ASSERT_EQ(r[rc][2 * i], ei) << "chan " << rxCh[rc] << " sample " << i;
            ASSERT_EQ(r[rc][2 * i + 1], eq) << "chan " << rxCh[rc] << " sample " << i;
        }
    }
    int sf;
    uint64_t st;
    EXPECT_EQ(tx->readStatus(sf, st, 100000), 0);
    EXPECT_TRUE(sf & kFlagEndBurst);
}

TEST_F(Stream, LoopbackSc16OneChannel) { loopback(dev, KC705_FORMAT_SC16, {0}, {0}); }
TEST_F(Stream, LoopbackSc16TwoChannelsReordered) { loopback(dev, KC705_FORMAT_SC16, {1, 0}, {0, 1}); }
TEST_F(Stream, LoopbackSc12TwoChannels) { loopback(dev, KC705_FORMAT_SC12, {0, 1}, {1, 0}); }

TEST_F(Stream, LatePacketReported)
{
    dev.setTime(100000, false);
    auto tx = dev.makeTx({0}, HostFormat::CS16, KC705_FORMAT_SC16);
    tx->start();
    std::vector<int16_t> w(2 * 64, 100);
    const void *b[1] = {w.data()};
    ASSERT_EQ(tx->write(b, 64, kFlagHasTime | kFlagEndBurst, 50, 100000), 64);
    int f;
    uint64_t t;
    EXPECT_EQ(tx->readStatus(f, t, 100000), kTimeError);
    EXPECT_EQ(tx->readStatus(f, t, 1000), kTimeout);
}

TEST_F(Stream, TxStagesPartialPackets)
{
    auto tx = dev.makeTx({0}, HostFormat::CF32, KC705_FORMAT_SC16);
    tx->start();
    std::vector<float> w(2 * 3, 0.1f);
    const void *b[1] = {w.data()};
    for (int i = 0; i < 10; i++) ASSERT_EQ(tx->write(b, 3, 0, 0, 1000), 3);
    EXPECT_EQ(tx->stats().packets, 0u); // still staged
    ASSERT_EQ(tx->write(b, 0, kFlagEndBurst, 0, 1000), 0);
    EXPECT_EQ(tx->stats().packets, 1u);
    EXPECT_EQ(dev.transport().read32(KC705_TX_SEQ_ERRS), 0u);
}

TEST_F(Stream, BadChannel)
{
    EXPECT_THROW(dev.makeRx({2}, HostFormat::CS16, KC705_FORMAT_SC16), Error);
    EXPECT_THROW(dev.makeRx({0, 0}, HostFormat::CS16, KC705_FORMAT_SC16), Error);
}

TEST_F(Stream, DirectBufferAccess)
{
    auto rx = dev.makeRx({1}, HostFormat::CS16, KC705_FORMAT_SC16, 1024);
    rx->start();
    const void *p = nullptr;
    int flags;
    uint64_t t;
    int n = rx->acquire(p, flags, t, 100000);
    EXPECT_EQ(n, 256);
    EXPECT_NE(p, nullptr);
    rx->release();
    auto rx2 = dev.makeRx({0, 1}, HostFormat::CS16, KC705_FORMAT_SC16, 1024);
    EXPECT_EQ(rx2->acquire(p, flags, t, 1000), kNotSupported);
}
