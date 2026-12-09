#include <gtest/gtest.h>

#include "MockTransport.hpp"
#include "kc705/Burst.hpp"
#include "kc705/Device.hpp"
#include "kc705/kc705_regmap.h"

using namespace kc705;

TEST(Burst, PlayCaptureAligned)
{
    sim::ModelOptions o;
    o.numOrx = 2; // generic 2-slot capture path (the AD9378-2 image has one ORx stream)
    auto m = std::make_shared<sim::DeviceModel>(o);
    Device dev(makeMockTransport(m));
    dev.transport().write32(KC705_ORX_SRC, 2); // digital loopback so the capture equals the waveform
    BurstManager b(dev.transport());

    const size_t n = 5000;
    std::vector<int16_t> w0(2 * n), w1(2 * n);
    for (size_t i = 0; i < n; i++) {
        w0[2 * i] = int16_t(i);
        w0[2 * i + 1] = int16_t(-int(i));
        w1[2 * i] = int16_t(3 * i);
        w1[2 * i + 1] = 7;
    }
    const void *wb[2] = {w0.data(), w1.data()};
    size_t bytes = b.load({0, 1}, HostFormat::CS16, wb, n);
    EXPECT_EQ(bytes, n * 8);
    EXPECT_EQ(dev.transport().read32(KC705_BURST_LOADED_BYTES), n * 8);

    BurstArm a;
    a.trigTicks = 20000;
    a.repeat = 2;
    a.captureTimes = 2 * n + 100;
    b.arm(a);
    ASSERT_TRUE(b.waitDone(1.0));

    std::vector<int16_t> c0(2 * (2 * n + 200)), c1(c0.size());
    void *cb[2] = {c0.data(), c1.data()};
    uint64_t first = 0;
    size_t got = b.readback(HostFormat::CS16, cb, 2 * n + 200, first);
    EXPECT_EQ(first, 20000u);
    ASSERT_GE(got, 2 * n);
    for (size_t r = 0; r < 2; r++)
        for (size_t i = 0; i < n; i++) {
            ASSERT_EQ(c0[2 * (r * n + i)], w0[2 * i]) << "rep " << r << " i " << i;
            ASSERT_EQ(c1[2 * (r * n + i)], w1[2 * i]);
            ASSERT_EQ(c1[2 * (r * n + i) + 1], 7);
        }
    EXPECT_EQ(c0[2 * (2 * n)], 0); // after the last repeat
}

TEST(Burst, RejectsOversize)
{
    sim::ModelOptions o;
    o.ddrBytes = 1 << 16;
    auto m = std::make_shared<sim::DeviceModel>(o);
    Device dev(makeMockTransport(m));
    BurstManager b(dev.transport());
    std::vector<int16_t> w(2 * 10000);
    const void *wb[1] = {w.data()};
    EXPECT_THROW(b.load({0}, HostFormat::CS16, wb, 10000), Error);
}
