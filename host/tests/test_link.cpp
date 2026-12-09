#include <gtest/gtest.h>

#include "kc705/Link.hpp"
#include "kc705/kc705_regmap.h"

using namespace kc705;

TEST(Link, PcieCapacity)
{
    LinkInfo x8 = pcieLink(2, 8, true);
    EXPECT_DOUBLE_EQ(x8.c2hBytesPerSec, 3.2e9); // 8 x 500 MB/s x 0.8
    LinkInfo x4 = pcieLink(2, 4, true);
    EXPECT_DOUBLE_EQ(x4.h2cBytesPerSec, 1.6e9);
    EXPECT_DOUBLE_EQ(pcieLink(1, 8, true).h2cBytesPerSec, 1.6e9);

    // 2 Tx at 491.52 MSPS: sc16 3.93 GB/s does not fit x8, sc12 2.95 GB/s does
    EXPECT_FALSE(streamsFit(x8, 491.52e6, 2, 1, KC705_FORMAT_SC16));
    EXPECT_TRUE(streamsFit(x8, 491.52e6, 2, 1, KC705_FORMAT_SC12));
    // x4: 1 Tx + ORx at 491.52 only with sc12; 2 Tx not at all
    EXPECT_FALSE(streamsFit(x4, 491.52e6, 1, 1, KC705_FORMAT_SC16));
    EXPECT_TRUE(streamsFit(x4, 491.52e6, 1, 1, KC705_FORMAT_SC12));
    EXPECT_FALSE(streamsFit(x4, 491.52e6, 2, 1, KC705_FORMAT_SC12));
    EXPECT_TRUE(streamsFit(x4, 245.76e6, 2, 1, KC705_FORMAT_SC12));
    EXPECT_FALSE(streamsFit(x4, 245.76e6, 2, 1, KC705_FORMAT_SC16));
}

TEST(Link, SfpCapacity)
{
    LinkInfo s = sfpLink(10000, true);
    EXPECT_NEAR(s.c2hBytesPerSec, 1.235e9, 0.005e9); // 10 Gb/s less Ethernet/IP/UDP/kc705 headers
    EXPECT_TRUE(streamsFit(s, 245.76e6, 1, 1, KC705_FORMAT_SC16));
    EXPECT_FALSE(streamsFit(s, 245.76e6, 2, 1, KC705_FORMAT_SC16));
    EXPECT_FALSE(streamsFit(s, 245.76e6, 2, 1, KC705_FORMAT_SC12)); // 1.47 GB/s
    EXPECT_FALSE(streamsFit(s, 491.52e6, 0, 1, KC705_FORMAT_SC12));
    EXPECT_FALSE(streamsFit(sfpLink(1000, true), 245.76e6, 0, 1, KC705_FORMAT_SC12)); // 1 GbE NIC
    EXPECT_EQ(sfpLink(25000, true).ethMbps, 10000u); // FPGA side is 10G
}

TEST(Link, CheckMessage)
{
    LinkInfo x8 = pcieLink(2, 8, true);
    EXPECT_EQ(checkStreamFits(x8, true, 491.52e6, 2, KC705_FORMAT_SC12), "");
    const std::string m = checkStreamFits(x8, true, 491.52e6, 2, KC705_FORMAT_SC16);
    EXPECT_NE(m.find("PCIe Gen2 x8"), std::string::npos);
    EXPECT_NE(m.find("burst"), std::string::npos);
    // with the profile rate the hint is an FPGA-resampled rate in sc16, never a format change
    const std::string r = checkStreamFits(x8, true, 491.52e6, 2, KC705_FORMAT_SC16, 491.52e6);
    EXPECT_NE(r.find("245.76 MSPS (FPGA interpolation by 2)"), std::string::npos);
    EXPECT_EQ(r.find("sc12"), std::string::npos);
    EXPECT_NE(checkStreamFits(x8, false, 491.52e6, 2, KC705_FORMAT_SC16, 491.52e6).find("decimation"), std::string::npos);
}

TEST(Link, MaxStreamRate)
{
    LinkInfo x4 = pcieLink(2, 4, true), s = sfpLink(10000, true), g1 = sfpLink(1000, true);
    EXPECT_DOUBLE_EQ(maxStreamRate(x4, true, 245.76e6, 2, KC705_FORMAT_SC16), 122.88e6);
    EXPECT_DOUBLE_EQ(maxStreamRate(x4, false, 491.52e6, 1, KC705_FORMAT_SC16), 245.76e6);
    EXPECT_DOUBLE_EQ(maxStreamRate(s, true, 491.52e6, 2, KC705_FORMAT_SC16), 122.88e6);
    EXPECT_DOUBLE_EQ(maxStreamRate(g1, false, 245.76e6, 1, KC705_FORMAT_SC16), 30.72e6);
    EXPECT_DOUBLE_EQ(maxStreamRate(g1, false, 491.52e6, 1, KC705_FORMAT_SC16), 0); // /8 = 61.44 still too fast
    EXPECT_DOUBLE_EQ(maxStreamRate(x4, true, 491.52e6, 2, KC705_FORMAT_SC16, 0), 0);  // no resampler
}
