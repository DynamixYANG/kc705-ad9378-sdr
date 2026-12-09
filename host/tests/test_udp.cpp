#include <gtest/gtest.h>

#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <random>
#include <thread>

#include "kc705/Burst.hpp"
#include "kc705/Device.hpp"
#include "kc705/kc705_regmap.h"
#include "kc705/kc705_rpc_ops.h"

using namespace kc705;

namespace {
// Runs build/kc705-sim on random local ports for the duration of a test.
struct SimProcess {
    pid_t pid = -1;
    int ctrl = 0, data = 0;
    SimProcess()
    {
        std::random_device rd;
        ctrl = 20000 + int(rd() % 20000) * 2;
        data = ctrl + 1;
        pid = fork();
        if (pid == 0) {
            std::string c = "--ctrl_port=" + std::to_string(ctrl), d = "--data_port=" + std::to_string(data);
            execl(KC705_SIM_PATH, "kc705-sim", c.c_str(), d.c_str(), "--profile=sim_1m92", "--speed=4", "--num_orx=2",
                  (char *)nullptr); // 2-slot engine; AD9378-2 images have one ORx stream
            _exit(127);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
    }
    ~SimProcess()
    {
        kill(pid, SIGTERM);
        waitpid(pid, nullptr, 0);
    }
    Args args() const
    {
        return {{"transport", "sfp"}, {"addr", "127.0.0.1"}, {"ctrl_port", std::to_string(ctrl)}, {"data_port", std::to_string(data)}};
    }
};
} // namespace

TEST(Udp, DiscoverOpenAndRpc)
{
    SimProcess sim;
    Args hint = sim.args();
    auto found = discoverUdp(hint);
    ASSERT_EQ(found.size(), 1u);
    EXPECT_EQ(found[0]["addr"], "127.0.0.1");
    Device dev(sim.args());
    EXPECT_EQ(dev.info().transport, "sfp");
    EXPECT_EQ(dev.transport().read32(KC705_XPORT_SEL), uint32_t(KC705_TRANSPORT_SFP));
    EXPECT_TRUE(dev.rpc().status().ready);
    EXPECT_EQ(dev.sampleRate(), 1920000.0);
    dev.rpc().setLo(KC705_LO_RF_PLL, 915000000);
    EXPECT_EQ(dev.rpc().getLo(KC705_LO_RF_PLL), 915000000ull);
    // block access across the 256-word UDP limit
    std::vector<uint32_t> w(300);
    for (size_t i = 0; i < w.size(); i++) w[i] = uint32_t(i * 7);
    dev.transport().writeBlock(KC705_MBOX_REQ_BUF, w.data(), w.size());
    std::vector<uint32_t> r(300);
    dev.transport().readBlock(KC705_MBOX_REQ_BUF, r.data(), r.size());
    EXPECT_EQ(w, r);
}

TEST(Udp, RxStreamAndTxCredits)
{
    SimProcess sim;
    Device dev(sim.args());
    auto rx = dev.makeRx({0, 1}, HostFormat::CF32, KC705_FORMAT_SC16, 8192);
    rx->start();
    std::vector<float> a(2 * 4096), b(2 * 4096);
    void *bufs[2] = {a.data(), b.data()};
    uint64_t expect = 0;
    size_t total = 0;
    for (int i = 0; i < 30; i++) {
        int flags;
        uint64_t t;
        int n = rx->read(bufs, 4096, flags, t, 500000);
        ASSERT_GT(n, 0) << "read " << i;
        if (i) {
            EXPECT_EQ(t, expect);
        }
        expect = t + uint64_t(n);
        total += size_t(n);
    }
    EXPECT_EQ(rx->stats().seqErrors, 0u);
    rx->stop();

    // more Tx data than the FIFO window: needs credits to come back
    auto tx = dev.makeTx({0}, HostFormat::CS16, KC705_FORMAT_SC16);
    tx->start();
    std::vector<int16_t> w(2 * 100000, 1000);
    const void *wb[1] = {w.data()};
    size_t sent = 0;
    while (sent < 100000) {
        int n = tx->write(wb, 100000 - sent, 0, 0, 1000000);
        ASSERT_GT(n, 0);
        sent += size_t(n);
    }
    EXPECT_EQ(tx->flush(1000000, true), 0);
    EXPECT_EQ(dev.transport().read32(KC705_TX_SEQ_ERRS), 0u);
}

TEST(Udp, NoDevice)
{
    Args a{{"transport", "sfp"}, {"addr", "127.0.0.1"}, {"ctrl_port", "9"}, {"timeout_ms", "20"}, {"retries", "1"}};
    EXPECT_THROW(Device d(a), Error);
}

TEST(Udp, BurstOverUdp)
{
    SimProcess sim;
    Device dev(sim.args());
    dev.transport().write32(KC705_ORX_SRC, 2);
    BurstManager b(dev.transport());
    const size_t n = 6000; // several UDP packets
    std::vector<int16_t> w(2 * n);
    for (size_t i = 0; i < n; i++) {
        w[2 * i] = int16_t(i);
        w[2 * i + 1] = int16_t(1);
    }
    const void *wb[1] = {w.data()};
    EXPECT_EQ(b.load({0}, HostFormat::CS16, wb, n), n * 4);
    BurstArm a;
    a.immediate = true;
    a.captureChans = {0};
    a.captureTimes = n;
    b.arm(a);
    ASSERT_TRUE(b.waitDone(2.0));
    std::vector<int16_t> c(2 * n);
    void *cb[1] = {c.data()};
    uint64_t first;
    ASSERT_EQ(b.readback(HostFormat::CS16, cb, n, first), n);
    EXPECT_EQ(c, w);
}
