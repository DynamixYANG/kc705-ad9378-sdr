#include <gtest/gtest.h>

#include <vector>

#include "kc705/Convert.hpp"
#include "kc705/kc705_regmap.h"

using namespace kc705;

TEST(Convert, Sc16TwoChannelInterleave)
{
    // wire: ch0[t], ch1[t]
    std::vector<int16_t> wire = {1, 2, 10, 20, 3, 4, 30, 40};
    std::vector<int16_t> a(4), b(4);
    void *outs[2] = {a.data(), b.data()};
    unpack(reinterpret_cast<uint8_t *>(wire.data()), KC705_FORMAT_SC16, 2, 0, 2, HostFormat::CS16, outs, 0);
    EXPECT_EQ(a, (std::vector<int16_t>{1, 2, 3, 4}));
    EXPECT_EQ(b, (std::vector<int16_t>{10, 20, 30, 40}));
    std::vector<int16_t> back(8);
    const void *ins[2] = {a.data(), b.data()};
    pack(ins, 0, HostFormat::CS16, 2, KC705_FORMAT_SC16, 2, reinterpret_cast<uint8_t *>(back.data()), 0);
    EXPECT_EQ(back, wire);
}

TEST(Convert, Cf32Scaling)
{
    std::vector<float> f = {0.5f, -0.25f, 1.5f, -2.0f};
    std::vector<int16_t> w(4);
    const void *ins[1] = {f.data()};
    pack(ins, 0, HostFormat::CF32, 2, KC705_FORMAT_SC16, 1, reinterpret_cast<uint8_t *>(w.data()), 0);
    EXPECT_EQ(w[0], 16384);
    EXPECT_EQ(w[1], -8192);
    EXPECT_EQ(w[2], 32767);  // saturates
    EXPECT_EQ(w[3], -32768);
    std::vector<float> g(4);
    void *outs[1] = {g.data()};
    unpack(reinterpret_cast<uint8_t *>(w.data()), KC705_FORMAT_SC16, 1, 0, 2, HostFormat::CF32, outs, 0);
    EXPECT_FLOAT_EQ(g[0], 0.5f);
    EXPECT_FLOAT_EQ(g[1], -0.25f);
}

TEST(Convert, Sc12BitLayout)
{
    // one complex sample I=0x123, Q=-1 (0xFFF): bytes 23 F1 FF
    std::vector<int16_t> in = {int16_t(0x123 << 4), int16_t(-16), 0, 0, 0, 0, 0, 0};
    uint8_t w[12] = {};
    const void *ins[1] = {in.data()};
    pack(ins, 0, HostFormat::CS16, 4, KC705_FORMAT_SC12, 1, w, 0);
    EXPECT_EQ(w[0], 0x23);
    EXPECT_EQ(w[1], 0xF1);
    EXPECT_EQ(w[2], 0xFF);
    std::vector<int16_t> out(8);
    void *outs[1] = {out.data()};
    unpack(w, KC705_FORMAT_SC12, 1, 0, 4, HostFormat::CS16, outs, 0);
    EXPECT_EQ(out[0], 0x123 << 4);
    EXPECT_EQ(out[1], -16);
}

TEST(Convert, Sc12RoundTripTwoChannels)
{
    const size_t n = 16;
    std::vector<int16_t> a(2 * n), b(2 * n);
    for (size_t i = 0; i < 2 * n; i++) {
        a[i] = int16_t((int(i) * 1000 - 15000) & ~0xF);
        b[i] = int16_t(-a[i]);
    }
    std::vector<uint8_t> w(wireBytes(KC705_FORMAT_SC12, 2, n));
    EXPECT_EQ(w.size() % 48, 0u);
    const void *ins[2] = {a.data(), b.data()};
    pack(ins, 0, HostFormat::CS16, n, KC705_FORMAT_SC12, 2, w.data(), 0);
    std::vector<int16_t> a2(2 * n), b2(2 * n);
    void *outs[2] = {a2.data(), b2.data()};
    unpack(w.data(), KC705_FORMAT_SC12, 2, 0, n, HostFormat::CS16, outs, 0);
    EXPECT_EQ(a, a2);
    EXPECT_EQ(b, b2);
    // CS12 passthrough, channel 1 only
    std::vector<uint8_t> c12(3 * n);
    void *o12[2] = {c12.data(), c12.data()};
    unpack(w.data(), KC705_FORMAT_SC12, 2, 0, n, HostFormat::CS12, o12, 0);
}

TEST(Convert, Quanta)
{
    EXPECT_EQ(wireTimeQuantum(KC705_FORMAT_SC16, 1), 4u);
    EXPECT_EQ(wireTimeQuantum(KC705_FORMAT_SC16, 2), 2u);
    EXPECT_EQ(wireTimeQuantum(KC705_FORMAT_SC12, 1), 16u);
    EXPECT_EQ(wireTimeQuantum(KC705_FORMAT_SC12, 2), 8u);
    EXPECT_EQ(wireBytes(KC705_FORMAT_SC12, 2, 8), 48u);
    EXPECT_EQ(wireTimes(KC705_FORMAT_SC16, 2, 8192), 1024u);
    EXPECT_THROW(parseHostFormat("CS8"), std::exception);
}
