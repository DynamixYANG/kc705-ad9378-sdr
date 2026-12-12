#include <gtest/gtest.h>

#include "MockTransport.hpp"
#include "kc705/kc705_rpc.h"
#include "kc705/Device.hpp"
#include "kc705/kc705_regmap.h"
#include "kc705/kc705_rpc_ops.h"

using namespace kc705;

namespace {
std::shared_ptr<sim::DeviceModel> model(bool autoInit = true)
{
    sim::ModelOptions o;
    o.autoInit = autoInit;
    return std::make_shared<sim::DeviceModel>(o);
}
} // namespace

TEST(Rpc, BootsReady)
{
    auto m = model();
    Device dev(makeMockTransport(m));
    EXPECT_EQ(dev.info().deviceId, KC705_DEVICE_ID);
    EXPECT_EQ(dev.info().transport, "mock");
    RadioStatus s = dev.rpc().status();
    EXPECT_TRUE(s.ready);
    EXPECT_EQ(s.step, KC705_STEP_READY);
    EXPECT_EQ(s.jesdFlags, 3u);
    EXPECT_EQ(dev.sampleRate(), 245760000.0);
    uint32_t rs = dev.transport().read32(KC705_SYS_RADIO_STATE);
    EXPECT_TRUE(rs & KC705_SYS_RADIO_STATE_READY_MASK);
    EXPECT_EQ(dev.transport().read32(KC705_XPORT_SEL), uint32_t(KC705_TRANSPORT_PCIE));
}

TEST(Rpc, InitFromColdWithProgress)
{
    auto m = model(false);
    Device dev(makeMockTransport(m));
    EXPECT_FALSE(dev.rpc().status().ready);
    std::vector<uint32_t> steps;
    dev.rpc().init("tx245_orx245", 5.0, [&](uint32_t s) { steps.push_back(s); });
    EXPECT_TRUE(dev.rpc().status().ready);
    EXPECT_EQ(dev.sampleRate(), 245760000.0);
    EXPECT_GE(steps.size(), 2u);
    EXPECT_EQ(dev.rpc().profileInfo().name, "tx245_orx245");
}

TEST(Rpc, NotReadyBeforeInit)
{
    auto m = model(false);
    Device dev(makeMockTransport(m));
    try {
        dev.rpc().setLo(KC705_LO_RF_PLL, 1000000000);
        FAIL() << "expected NOT_READY";
    } catch (const RpcError &e) {
        EXPECT_EQ(e.status, KC705_RPC_ST_NOT_READY);
    }
}

TEST(Rpc, LoGainRanges)
{
    auto m = model();
    Device dev(makeMockTransport(m));
    auto &r = dev.rpc();
    r.setLo(KC705_LO_RF_PLL, 3500000000ull);
    EXPECT_EQ(r.getLo(KC705_LO_RF_PLL), 3500000000ull);
    EXPECT_THROW(r.setLo(KC705_LO_RF_PLL, 10), RpcError);
    r.setTxAtten(1, 12345);
    EXPECT_EQ(r.getTxAtten(1), 12300u); // 50 mdB steps
    r.setOrxGainIndex(0, 245);
    auto g = r.getOrxGain(0);
    EXPECT_EQ(g.first, 245u);
    EXPECT_EQ(g.second, -5000);
    Ranges rg = r.ranges();
    EXPECT_EQ(rg.loMinHz, 75000000ull);
    EXPECT_EQ(rg.loMaxHz, 6000000000ull);
    EXPECT_EQ(rg.txAttenStepMdb, 50u);
    EXPECT_THROW(r.setOrxGainIndex(0, 300), RpcError);
}

TEST(Rpc, ProfilesAndLoad)
{
    auto m = model();
    Device dev(makeMockTransport(m));
    auto names = dev.rpc().profileList();
    ASSERT_EQ(names.size(), 3u); // 122.88 MSPS dropped: 2.4576 Gb/s lanes are below the Talise minimum
    EXPECT_EQ(names[0], "tx245_orx245");
    auto p = dev.rpc().profileInfo("tx491_orx491");
    EXPECT_EQ(p.sampleRate, 491520000u);
    EXPECT_EQ(p.txBw, 450000000u);
    EXPECT_EQ(p.orxBw, 450000000u);
    EXPECT_EQ(p.laneRateKhz, 9830400u); // 9.8304 Gb/s per lane
    dev.rpc().profileLoad("tx491_orx491");
    EXPECT_EQ(dev.sampleRate(), 491520000.0);
    EXPECT_THROW(dev.rpc().profileLoad("nope"), RpcError);
}

TEST(Rpc, BringUpFailureIsReported)
{
    auto m = model(false);
    m->radio().fail_step = KC705_STEP_JESD_LINK;
    m->radio().fail_code = 42;
    Device dev(makeMockTransport(m));
    try {
        dev.rpc().init("", 5.0);
        FAIL() << "expected failure";
    } catch (const RpcError &e) {
        EXPECT_EQ(e.code, 42u);
    }
    RadioStatus s = dev.rpc().status();
    EXPECT_FALSE(s.ready);
    EXPECT_EQ(s.errStep, KC705_STEP_JESD_LINK);
    EXPECT_EQ(s.errCode, 42u);
    uint32_t rs = dev.transport().read32(KC705_SYS_RADIO_STATE);
    EXPECT_TRUE(rs & KC705_SYS_RADIO_STATE_ERROR_MASK);
    EXPECT_EQ(rs >> 16, 42u);
    EXPECT_THROW(dev.waitRadioReady(1.0, false), Error);
}

TEST(Rpc, BusyWhileJobRunsAndPrbs)
{
    auto m = model();
    Device dev(makeMockTransport(m));
    // a job that has finished can still be queried after a newer job started (small result history)
    RpcReply r = dev.rpc().call(KC705_OP_JESD_PRBS, {1, 31, 100});
    ASSERT_EQ(r.status, KC705_RPC_ST_JOB_STARTED);
    try {
        dev.rpc().call(KC705_OP_CAL_RUN, {0x1});
    } catch (const RpcError &e) {
        EXPECT_EQ(e.status, KC705_RPC_ST_BUSY);
    }
    dev.rpc().waitJob(r.words[0], 2.0);
    // while a sequence job runs, other radio calls get BUSY (drive the firmware directly to hold the job)
    {
        kc705_radio_sim_t radio;
        kc705_radio_sim_init(&radio);
        static uint32_t regs[0x10000];
        kc705_bus_t bus{[](void *, uint32_t a) { return regs[(a / 4) & 0xFFFF]; },
                        [](void *, uint32_t a, uint32_t v) { regs[(a / 4) & 0xFFFF] = v; }, nullptr};
        kc705_rpc_server_t fw;
        kc705_rpc_init(&fw, bus, &kc705_radio_sim_ops, &radio);
        uint32_t req[10] = {KC705_OP_INIT, 8}, resp[64], n = 0;
        kc705_rpc_handle(&fw, req, 10, resp, &n);
        EXPECT_EQ(resp[0] & 0xFFFF, KC705_RPC_ST_JOB_STARTED);
        uint32_t req2[3] = {KC705_OP_CAL_RUN, 1, 1};
        kc705_rpc_handle(&fw, req2, 3, resp, &n);
        EXPECT_EQ(resp[0] & 0xFFFF, KC705_RPC_ST_BUSY);
        uint32_t req3[2] = {KC705_OP_VERSION, 0};
        kc705_rpc_handle(&fw, req3, 2, resp, &n);
        EXPECT_EQ(resp[0] & 0xFFFF, KC705_RPC_ST_OK);
    }
    auto errs = dev.rpc().call(KC705_OP_JESD_PRBS_RESULT).words;
    EXPECT_EQ(errs, (std::vector<uint32_t>{0, 0, 0, 0}));
    EXPECT_THROW(dev.rpc().call(KC705_OP_JESD_PRBS, {1, 9, 100}), RpcError); // bad order
    EXPECT_THROW(dev.rpc().call(0x7777), RpcError);
}

TEST(Rpc, TrackCals)
{
    auto m = model();
    Device dev(makeMockTransport(m));
    EXPECT_EQ(dev.rpc().trackCalGet(), 0xFCu);
    EXPECT_EQ(dev.rpc().trackCalEnable(0x0C), 0x0Cu);
    EXPECT_EQ(m->radio().track_mask, 0x0Cu);

    // init cal mask for the next init, 0xFFFFFFFF restores the use case default
    EXPECT_EQ(dev.rpc().call(KC705_OP_CAL_INIT_MASK_SET, {0x400}).words[0], 0x400u);
    EXPECT_EQ(dev.rpc().call(KC705_OP_CAL_INIT_MASK_GET).words[0], 0x400u);
    EXPECT_EQ(dev.rpc().call(KC705_OP_CAL_INIT_MASK_SET, {0xFFFFFFFFu}).words[0], (uint32_t)KC705_DEFAULT_INIT_CALS);

    // Tx QEC tracking is pending until an ORx-off window lets it run
    dev.rpc().trackCalEnable(KC705_TRACK_TX1_QEC | KC705_TRACK_ORX1_QEC);
    auto st = dev.rpc().call(KC705_OP_TRACK_CAL_STATUS, {KC705_TRACK_TX1_QEC}).words;
    ASSERT_EQ(st.size(), 6u);
    EXPECT_EQ(st[3], 0u);
    EXPECT_TRUE(st[5] & KC705_TRACK_TX1_QEC);
    RpcReply r = dev.rpc().call(KC705_OP_TRACK_CAL_RUN_WINDOW, {1000});
    ASSERT_EQ(r.status, KC705_RPC_ST_JOB_STARTED);
    dev.rpc().waitJob(r.words[0], 2.0);
    st = dev.rpc().call(KC705_OP_TRACK_CAL_STATUS, {KC705_TRACK_TX1_QEC}).words;
    EXPECT_GT(st[3], 0u);
    EXPECT_EQ(st[1], 100u);
    EXPECT_EQ(st[5], 0u);
    EXPECT_THROW(dev.rpc().call(KC705_OP_TRACK_CAL_STATUS, {0x0C}), RpcError); // one cal at a time
    EXPECT_THROW(dev.rpc().call(KC705_OP_TRACK_CAL_RUN_WINDOW, {0}), RpcError);
}

TEST(Rpc, RejectsWrongImage)
{
    auto m = model();
    auto t = makeMockTransport(m);
    // a different protocol major must be refused
    struct Bad : public Transport {
        std::unique_ptr<Transport> in;
        std::string kind() const override { return "mock"; }
        uint32_t transportId() const override { return 1; }
        std::string address() const override { return "bad"; }
        uint32_t read32(uint32_t a) override { return a == KC705_SYS_PROTO_VERSION ? 0x00020000 : in->read32(a); }
        void write32(uint32_t a, uint32_t v) override { in->write32(a, v); }
        std::unique_ptr<RxLink> openRx(const StreamConfig &c) override { return in->openRx(c); }
        std::unique_ptr<TxLink> openTx(const StreamConfig &c) override { return in->openTx(c); }
    };
    auto bad = std::make_unique<Bad>();
    bad->in = std::move(t);
    EXPECT_THROW(Device d(std::move(bad)), Error);
}

// AD9378-2: one ORx path; the input switches live up to 200 MHz ORx BW, otherwise the radio re-initialises
TEST(Rpc, OrxSelect)
{
    auto m = model();
    Device dev(makeMockTransport(m));
    auto in = dev.rpc().orxInput();
    EXPECT_EQ(in.first, 0u);
    EXPECT_TRUE(in.second); // tx245_orx245: 200 MHz ORx
    dev.rpc().orxSelect(1);
    EXPECT_EQ(dev.rpc().orxInput().first, 1u);
    EXPECT_EQ(m->radio().orx_input, 1u);
    EXPECT_TRUE(dev.rpc().status().ready);
    EXPECT_THROW(dev.rpc().orxSelect(2), RpcError);

    dev.rpc().profileLoad("tx491_orx491");
    EXPECT_EQ(m->radio().orx_input, 1u); // kept across the re-init
    in = dev.rpc().orxInput();
    EXPECT_FALSE(in.second); // 450 MHz ORx: input fixed at init
    std::vector<uint32_t> steps;
    dev.rpc().orxSelect(0, 5.0, [&](uint32_t s) { steps.push_back(s); });
    EXPECT_FALSE(steps.empty()); // went through the bring-up sequence again
    EXPECT_EQ(m->radio().orx_input, 0u);
    EXPECT_TRUE(dev.rpc().status().ready);
}

TEST(Rpc, OrxSelectBeforeInitIsApplied)
{
    auto m = model(false);
    Device dev(makeMockTransport(m));
    dev.rpc().orxSelect(1);
    dev.rpc().init("tx491_orx491", 5.0);
    EXPECT_EQ(m->radio().orx_input, 1u);
    EXPECT_EQ(dev.rpc().orxInput().first, 1u);
}

TEST(Rpc, OneOrxStreamOnAd9378_2)
{
    auto m = model();
    Device dev(makeMockTransport(m));
    EXPECT_EQ((dev.info().caps & KC705_SYS_CAPS_NUM_ORX_MASK) >> KC705_SYS_CAPS_NUM_ORX_SHIFT, 1u);
    EXPECT_EQ(dev.transport().read32(KC705_ORX_CHAN_MASK), 1u);
    dev.transport().write32(KC705_ORX_CHAN_MASK, 3); // slot 1 does not exist
    EXPECT_EQ(dev.transport().read32(KC705_ORX_CHAN_MASK), 1u);
    EXPECT_THROW(dev.makeRx({1}, HostFormat::CS16, KC705_FORMAT_SC16, 4096), Error);
    EXPECT_NO_THROW(dev.makeRx({0}, HostFormat::CS16, KC705_FORMAT_SC16, 4096));
}

TEST(Rpc, UseCasePresets)
{
    auto m = model();
    Device dev(makeMockTransport(m));
    auto &r = dev.rpc();
    auto names = r.useCaseList();
    ASSERT_EQ(names.size(), 5u);
    EXPECT_EQ(names[0], "dpd_2t1r");
    UseCaseInfo u = r.useCaseInfo();
    EXPECT_EQ(u.name, "dpd_2t1r"); // boot default: both Tx, ORx on the Tx LO
    EXPECT_EQ(u.txMask, 3u);
    EXPECT_TRUE(u.orxEnable);
    EXPECT_EQ(u.orxLo, uint32_t(KC705_LO_RF_PLL));
    EXPECT_EQ(r.profileInfo().name, "tx245_orx245"); // boot keeps the default profile

    // the AUX PLL belongs to the ARM unless the use case puts the ORx on it
    try {
        r.setLo(KC705_LO_AUX_LO, 1800000000ull);
        FAIL() << "expected NOT_SUPPORTED";
    } catch (const RpcError &e) {
        EXPECT_EQ(e.status, KC705_RPC_ST_NOT_SUPPORTED);
    }

    r.useCaseSet("fdd_2t1r_split");
    EXPECT_TRUE(r.status().ready);
    u = r.useCaseInfo();
    EXPECT_EQ(u.name, "fdd_2t1r_split");
    EXPECT_EQ(u.orxLo, uint32_t(KC705_LO_AUX_LO));
    EXPECT_EQ(r.trackCalGet(), u.trackCals);
    EXPECT_EQ(r.profileInfo().name, "tx245_orx245");
    r.setLo(KC705_LO_RF_PLL, 2140000000ull);
    r.setLo(KC705_LO_AUX_LO, 1950000000ull);
    EXPECT_EQ(r.getLo(KC705_LO_RF_PLL), 2140000000ull);
    EXPECT_EQ(r.getLo(KC705_LO_AUX_LO), 1950000000ull);

    // Tx only: no ORx, Tx2 off
    r.useCaseSet("tx_only");
    EXPECT_TRUE(r.status().ready);
    r.setTxAtten(0, 10000);
    EXPECT_THROW(r.setTxAtten(1, 10000), RpcError);
    EXPECT_THROW(r.setOrxGainIndex(0, 245), RpcError);
    EXPECT_THROW(r.orxSelect(1), RpcError);
    EXPECT_EQ(r.trackCalGet(), 0u);

    // ORx only, with an explicit profile override
    r.useCaseSet("orx_only", "tx491_orx491");
    EXPECT_EQ(r.profileInfo().name, "tx491_orx491");
    EXPECT_THROW(r.setTxAtten(0, 10000), RpcError);
    r.setOrxGainIndex(0, 245);

    EXPECT_THROW(r.useCaseSet("nope"), RpcError);
    EXPECT_THROW(r.useCaseSet("lp_1t1r", "nope"), RpcError);
}

TEST(Rpc, UseCaseBeforeInitIsApplied)
{
    auto m = model(false);
    Device dev(makeMockTransport(m));
    auto &r = dev.rpc();
    r.useCaseSet("dpd_2t1r"); // recommended profile: 491.52 MSPS
    EXPECT_FALSE(r.status().ready);
    r.init("", 5.0);
    EXPECT_TRUE(r.status().ready);
    EXPECT_EQ(r.profileInfo().name, "tx491_orx491");
    EXPECT_EQ(dev.sampleRate(), 491520000.0);
}

// The Talise backend serves the mailbox from inside long steps (init cals, ARM load). Model that with a
// sim backend whose INIT_CALS step rings the doorbell itself and calls kc705_rpc_service().
namespace nested {
uint32_t regs[0x10000];
kc705_rpc_server_t *fw;
kc705_radio_ops_t ops;
uint32_t seen[3][4];

uint32_t ring(uint16_t seq, uint16_t op, std::initializer_list<uint32_t> args)
{
    regs[KC705_MBOX_REQ_WORD(0) / 4] = kc705_rpc_hdr(seq, op);
    regs[KC705_MBOX_REQ_WORD(1) / 4] = uint32_t(args.size());
    unsigned i = 2;
    for (uint32_t a : args) regs[KC705_MBOX_REQ_WORD(i++) / 4] = a;
    regs[KC705_MBOX_DOORBELL / 4] = KC705_MBOX_DOORBELL_GO_MASK | seq;
    EXPECT_EQ(kc705_rpc_service(fw), 1);
    EXPECT_EQ(regs[KC705_MBOX_RESP_STATUS / 4], KC705_MBOX_RESP_STATUS_DONE_MASK | seq);
    return kc705_rpc_hdr_code(regs[KC705_MBOX_RESP_WORD(0) / 4]);
}

int init_cals(void *c, uint32_t mask)
{
    seen[0][0] = ring(1, KC705_OP_JOB_STATUS, {fw->job.id});
    seen[0][1] = regs[KC705_MBOX_RESP_WORD(2) / 4]; // state
    seen[0][2] = regs[KC705_MBOX_RESP_WORD(3) / 4]; // step
    seen[1][0] = ring(2, KC705_OP_STATUS, {});
    seen[2][0] = ring(3, KC705_OP_CAL_RUN, {1});
    seen[2][1] = ring(4, KC705_OP_TEMPERATURE, {});
    // a nested poll serves requests only, never advances the job
    seen[2][2] = uint32_t(kc705_rpc_poll(fw));
    return kc705_radio_sim_ops.init_cals(c, mask);
}
unsigned one_profile(void *) { return 1; }
} // namespace nested

TEST(Rpc, MailboxServedInsideLongStep)
{
    using namespace nested;
    kc705_radio_sim_t radio;
    kc705_radio_sim_init(&radio);
    ops = kc705_radio_sim_ops;
    ops.init_cals = init_cals;
    kc705_bus_t bus{[](void *, uint32_t a) { return regs[(a / 4) & 0xFFFF]; },
                    [](void *, uint32_t a, uint32_t v) { regs[(a / 4) & 0xFFFF] = v; }, nullptr};
    static kc705_rpc_server_t srv;
    fw = &srv;
    kc705_rpc_init(fw, bus, &ops, &radio);
    uint32_t req[10] = {KC705_OP_INIT, 8}, resp[64], n = 0;
    kc705_rpc_handle(fw, req, 10, resp, &n);
    ASSERT_EQ(resp[0] & 0xFFFF, KC705_RPC_ST_JOB_STARTED);
    for (int i = 0; i < 20 && fw->job.state == KC705_JOB_RUNNING; i++) kc705_rpc_poll(fw);
    EXPECT_EQ(fw->job.state, KC705_JOB_DONE);
    EXPECT_EQ(fw->ready, 1u);
    EXPECT_EQ(seen[0][0], KC705_RPC_ST_OK);
    EXPECT_EQ(seen[0][1], KC705_JOB_RUNNING);
    EXPECT_EQ(seen[0][2], KC705_STEP_INIT_CALS);
    EXPECT_EQ(seen[1][0], KC705_RPC_ST_OK);
    EXPECT_EQ(seen[2][0], KC705_RPC_ST_BUSY);
    EXPECT_EQ(seen[2][1], KC705_RPC_ST_BUSY);
    EXPECT_EQ(seen[2][2], 0u);
}

TEST(Rpc, UseCaseFallsBackWhenRecommendedProfileMissing)
{
    // the board backend has only tx491_orx491; presets that recommend tx245_orx245 keep the current profile
    kc705_radio_sim_t radio;
    kc705_radio_sim_init(&radio);
    static kc705_radio_ops_t ops = kc705_radio_sim_ops;
    ops.profile_count = nested::one_profile; // sim profile 0 = tx245_orx245 only
    static uint32_t regs[0x10000];
    kc705_bus_t bus{[](void *, uint32_t a) { return regs[(a / 4) & 0xFFFF]; },
                    [](void *, uint32_t a, uint32_t v) { regs[(a / 4) & 0xFFFF] = v; }, nullptr};
    static kc705_rpc_server_t fw;
    kc705_rpc_init(&fw, bus, &ops, &radio);
    uint32_t req[18] = {KC705_OP_USE_CASE_SET, 16}, resp[64], n = 0;
    kc705_rpc_put_str32(&req[2], "dpd_2t1r"); // recommends tx491_orx491
    kc705_rpc_put_str32(&req[10], "");
    kc705_rpc_handle(&fw, req, 18, resp, &n);
    EXPECT_EQ(resp[0] & 0xFFFF, KC705_RPC_ST_JOB_STARTED);
    EXPECT_EQ(fw.profile, 0);
    kc705_rpc_put_str32(&req[10], "tx491_orx491"); // an explicit profile that does not exist is still an error
    kc705_rpc_handle(&fw, req, 18, resp, &n);
    EXPECT_EQ(resp[0] & 0xFFFF, KC705_RPC_ST_NOT_FOUND);
}
