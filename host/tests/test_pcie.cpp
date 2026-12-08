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
