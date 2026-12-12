/* kc705-cfgd radio backend: real AD9378-2 through the ADI Talise API (see radio_talise.h).
 *
 * The call order is the one firmware/jesd-bringup/src/main.c uses on the board (clocks_up,
 * talise_bringup, tx_link_start, radio_on), cut into the steps of rpc_server.c:
 *   CLOCKS       AD9528 PLL2 245.76 MHz + SYSREF 960 kHz, axi_clkgen, transceivers, FPGA JESD cores
 *   TALISE_INIT  use case -> talInit, TALISE_openHw / resetDevice / initialize, CLKPLL, multi-chip sync
 *   ARM_LOAD     TALISE_initArm, stream image, TaliseTxArmFirmware.bin, checksum, versions
 *   RF_PLL       TALISE_setRfPllFrequency(RF_PLL), PLL lock
 *   INIT_CALS    Tx -> ORx mapping, TALISE_runInitCals, polled with TALISE_checkInitCalComplete
 *   JESD_LINK    framer B (ORx) with SYSREF, then the Tx link (deframer A) with up to 5 retries
 *   LINK_CHECK   FPGA cores in DATA, deframer status 0x86 (mask 0xF7)
 *   TRACK_CALS   TALISE_enableTrackingCals (radio off), then radio on with the stored gains
 * Talise calls that need the radio off (RF PLL, init cals, tracking cal mask) pause and resume it.
 */
#include "radio_talise.h"

#include <string.h>

#include "ad9528.h"
#include "adi_hal.h"
#include "board.h"
#include "jesd.h"
#include "kc705/kc705_rpc_ops.h"
#include "spi.h"
#include "talise.h"
#include "talise_arm.h"
#include "talise_cals.h"
#include "talise_config.h"
#include "talise_error.h"
#include "talise_gpio.h"
#include "talise_jesd204.h"
#include "talise_radioctrl.h"
#include "talise_reg_addr_macros.h"
#include "talise_rx.h"
#include "talise_tx.h"

extern uint8_t armBinary[];
extern const uint32_t armBinary_size;
extern uint8_t streamBinary[];

#define R(ctx) ((kc705_radio_talise_t *)(ctx))
#define LOG cprintf

#define TX_ATTEN_MAX_MDB 41950u
#define TX_ATTEN_STEP_MDB 50u
#define TX_ATTEN_DEFAULT_MDB 30000u /* start low, as jesd-bringup does */
#define ORX_GAIN_DEFAULT 255u
#define ORX_GAIN_MIN_FALLBACK 195u
#define LO_MIN_HZ 75000000ull
#define LO_MAX_HZ 6000000000ull
#define TX_LINK_RETRIES 5
#define INIT_CAL_TIMEOUT_MS 60000u

/* FPGA link parameters; must match talInit.jesd204Settings and ad9378_bd.tcl (as in jesd-bringup) */
static const struct jesd_link_cfg tx_cfg = {.lanes = 4, .F = 2, .K = 32, .M = 4, .N = 14, .NP = 16,
                                            .CS = 2, .HD = 1, .subclass = 1, .scramble = 1};
static const struct jesd_link_cfg orx_cfg = {.lanes = 2, .F = 2, .K = 32, .M = 2, .N = 16, .NP = 16,
                                             .CS = 0, .HD = 1, .subclass = 1, .scramble = 1};

static int hal_dummy;

/* ---- helpers -------------------------------------------------------------------------------------- */

static void idle(kc705_radio_talise_t *r)
{
    if (r->idle) r->idle(r->idle_arg);
}

static void wait_ms(kc705_radio_talise_t *r, uint32_t ms)
{
    while (ms--) {
        delay_ms(1);
        idle(r);
    }
}

/* a Talise call that failed: log it and return its recovery action as the HW_ERROR code */
static int tal_fail(const char *what, uint32_t action)
{
    LOG("  [FAIL] %s -> recovery action %u\r\n", what, (unsigned)action);
    return (int)(action & 0xFF ? action & 0xFF : 0xFF);
}
#define TAL(call)                                                                                            \
    do {                                                                                                     \
        uint32_t _a = (call);                                                                                \
        if (_a != TALACT_NO_ACTION) return tal_fail(#call, _a);                                              \
    } while (0)

static taliseTxChannels_t tx_channels(uint32_t mask)
{
    switch (mask & 3u) {
    case 1: return TAL_TX1;
    case 2: return TAL_TX2;
    case 3: return TAL_TX1TX2;
    default: return TAL_TXOFF;
    }
}

static taliseObsRxChannels_t orx_channel(uint32_t input) { return input == KC705_ORX2 ? TAL_ORX2 : TAL_ORX1; }

static taliseRxORxChannels_t orx_enable_bits(const kc705_radio_cfg_t *c)
{
    if (!c->orx_enable) return TAL_RXOFF_EN;
    return c->orx_input == KC705_ORX2 ? TAL_ORX2_EN : TAL_ORX1_EN;
}

/* Tx channel whose output the ORx observes for the external-loopback init cals and Tx tracking */
static int tx_orx_mapping(const kc705_radio_cfg_t *c)
{
    taliseTxToOrxMapping_t m = (c->tx_mask & 1u) ? TAL_MAP_TX1_ORX : (c->tx_mask & 2u) ? TAL_MAP_TX2_ORX : TAL_MAP_NONE;
    if (c->orx_input == KC705_ORX2) return (int)TALISE_setTxToOrxMapping(&talDevice, m != TAL_MAP_NONE, TAL_MAP_NONE, m);
    return (int)TALISE_setTxToOrxMapping(&talDevice, m != TAL_MAP_NONE, m, TAL_MAP_NONE);
}

static uint8_t orx_gain_min(void)
{
    uint8_t m = talDevice.devStateInfo.gainIndexes.orx1MinGainIndex;
    return m ? m : ORX_GAIN_MIN_FALLBACK;
}

static uint8_t orx_gain_max(void)
{
    uint8_t m = talDevice.devStateInfo.gainIndexes.orx1MaxGainIndex;
    return m ? m : 255u;
}

static int radio_on(kc705_radio_talise_t *r)
{
    uint32_t a = 0;
    unsigned ch;
    for (ch = 0; ch < 2; ch++)
        a |= TALISE_setTxAttenuation(&talDevice, ch ? TAL_TX2 : TAL_TX1,
                                     (r->cfg.tx_mask & (1u << ch)) ? r->tx_atten_mdb[ch] : TX_ATTEN_MAX_MDB);
    if (r->cfg.orx_enable)
        a |= TALISE_setObsRxManualGain(&talDevice, orx_channel(r->cfg.orx_input), r->orx_gain[r->cfg.orx_input]);
    a |= (uint32_t)tx_orx_mapping(&r->cfg);
    a |= TALISE_radioOn(&talDevice);
    if (a == TALACT_NO_ACTION) r->radio_on = 1;
    a |= TALISE_setRxTxEnable(&talDevice, orx_enable_bits(&r->cfg), tx_channels(r->cfg.tx_mask));
    if (a != TALACT_NO_ACTION) return tal_fail("radio on", a);
    return 0;
}

static int radio_pause(kc705_radio_talise_t *r)
{
    int was = r->radio_on;
    if (was) {
        TALISE_radioOff(&talDevice);
        r->radio_on = 0;
    }
    return was;
}

static int radio_resume(kc705_radio_talise_t *r, int was) { return was ? radio_on(r) : 0; }

static int pll_wait(kc705_radio_talise_t *r, uint8_t mask, uint32_t ms)
{
    uint8_t pll = 0;
    while (ms--) {
        if (TALISE_getPllsLockStatus(&talDevice, &pll) == TALACT_NO_ACTION && (pll & mask) == mask) return 0;
        wait_ms(r, 1);
    }
    LOG("  [FAIL] PLL lock: status 0x%x, want 0x%x\r\n", pll, mask);
    return RT_E_PLL;
}

/* ---- Tx link (deframer A), verbatim sequence of jesd-bringup tx_link_start ---- */

static int tx_link_ok(uint16_t *defr)
{
    uint32_t st = jesd_link_state(TX_JESD_BASE);
    uint16_t d = 0;
    TALISE_readDeframerStatus(&talDevice, TAL_DEFRAMER_A, &d);
    if (defr) *defr = d;
    return (st & 3) == 3 && (st & 0x10) && (d & 0xF7) == 0x86;
}

static int tx_link_start(kc705_radio_talise_t *r, int attempt)
{
    uint8_t phy = 0;
    uint16_t d = 0;
    int i;
    jesd_enable(TX_JESD_BASE, 0);
    TALISE_enableSysrefToDeframer(&talDevice, TAL_DEFRAMER_A, 0);
    TALISE_enableDeframerLink(&talDevice, TAL_DEFRAMER_A, 0);
    wait_ms(r, 1);
    jesd_enable(TX_JESD_BASE, 1);
    TALISE_enableDeframerLink(&talDevice, TAL_DEFRAMER_A, 1);
    ADIHAL_spiReadByte(talDevice.devHalInfo, TALISE_ADDR_DES_PHY_GENERAL_CTL_1, &phy);
    ADIHAL_spiWriteByte(talDevice.devHalInfo, TALISE_ADDR_DES_PHY_GENERAL_CTL_1, phy & ~0x80);
    ADIHAL_spiWriteByte(talDevice.devHalInfo, TALISE_ADDR_DES_PHY_GENERAL_CTL_1, phy);
    wait_ms(r, 1);
    TALISE_enableSysrefToDeframer(&talDevice, TAL_DEFRAMER_A, 1);
    ADIHAL_sysrefReq(talDevice.devHalInfo, SYSREF_CONT_ON);
    wait_ms(r, 10);
    ADIHAL_sysrefReq(talDevice.devHalInfo, SYSREF_CONT_OFF);
    for (i = 0; i < 20; i++) {
        wait_ms(r, 5);
        if (tx_link_ok(&d)) {
            if (attempt) LOG("    Tx link up on retry %d\r\n", attempt);
            return 0;
        }
    }
    LOG("  [WARN] Tx link not up (attempt %d): FPGA state 0x%02x, deframer 0x%04x%s\r\n", attempt,
        (unsigned)jesd_link_state(TX_JESD_BASE), d, (d & 0x10) ? " FS lost" : "");
    return -1;
}

static int orx_link_ok(void) { return (jesd_link_state(ORX_JESD_BASE) & 3) == 3; }

/* ---- bring-up steps ------------------------------------------------------------------------------- */

static int rt_clocks_init(void *c)
{
    kc705_radio_talise_t *r = R(c);
    uint32_t id = 0;
    struct ad9528_cfg cc = {.dev_clk_hz = 245760000u, .sysref_hz = 960000u};

    radio_pause(r);
    r->clocks_up = r->talise_up = r->arm_up = r->linked = 0;
    jesd_enable(TX_JESD_BASE, 0);
    jesd_enable(ORX_JESD_BASE, 0);

    LOG("[1] AD9528 245.76 MHz / SYSREF 960 kHz, axi_clkgen, transceivers, JESD cores\r\n");
    if (ad9528_reset_and_id(&id)) {
        LOG("  [FAIL] AD9528 chip ID 0x%08x\r\n", (unsigned)id);
        return RT_E_AD9528;
    }
    if (ad9528_setup(&cc)) {
        LOG("  [FAIL] AD9528 PLL2 did not lock\r\n");
        ad9528_print_status();
        return RT_E_AD9528;
    }
    ad9528_sysref_stop();
    if (clkgen_enable()) {
        LOG("  [FAIL] axi_clkgen MMCM not locked\r\n");
        return RT_E_CLKGEN;
    }
    if (xcvr_reset(TX_XCVR_BASE, "tx_xcvr (QPLL)") || xcvr_reset(ORX_XCVR_BASE, "orx_xcvr")) return RT_E_XCVR;
    tpl_enable();
    if (jesd_tx_setup(&tx_cfg) || jesd_rx_setup(ORX_JESD_BASE, &orx_cfg)) return RT_E_JESDCFG;
    r->clocks_up = 1;
    return 0;
}

static int rt_talise_init(void *c, const kc705_profile_t *p, const kc705_radio_cfg_t *cfg)
{
    kc705_radio_talise_t *r = R(c);
    uint8_t pll = 0, mcs = 0;
    (void)p; /* one profile: talInit as generated by gen_sources.py */

    if (!r->clocks_up) return -(int)KC705_RPC_ST_NOT_READY;
    if (cfg->orx_input > KC705_ORX2 || cfg->tx_mask > 3u) return -(int)KC705_RPC_ST_BAD_ARG;
    radio_pause(r);
    r->talise_up = r->arm_up = r->linked = 0;
    r->track_mask = 0;
    jesd_enable(TX_JESD_BASE, 0);
    jesd_enable(ORX_JESD_BASE, 0);

    r->cfg = *cfg;
    talInit.tx.txChannels = tx_channels(cfg->tx_mask);
    talInit.obsRx.obsRxChannelsEnable = cfg->orx_enable ? orx_channel(cfg->orx_input) : TAL_ORXOFF;
    talInit.obsRx.obsRxLoSource = cfg->orx_lo == KC705_LO_AUX_LO ? TAL_OBSLO_AUX_PLL : TAL_OBSLO_RF_PLL;

    LOG("[2] AD9378: TALISE_initialize (Tx mask %u, ORx%u %s, ORx LO %s)\r\n", (unsigned)cfg->tx_mask,
        (unsigned)cfg->orx_input + 1, cfg->orx_enable ? "on" : "off", cfg->orx_lo == KC705_LO_AUX_LO ? "AUX" : "RF");
    talDevice.devHalInfo = &hal_dummy;
    TAL(TALISE_openHw(&talDevice));
    TAL(TALISE_resetDevice(&talDevice));
    TAL(TALISE_initialize(&talDevice, &talInit));
    r->talise_up = 1;
    TAL(TALISE_getPllsLockStatus(&talDevice, &pll));
    if (!(pll & 1)) {
        LOG("  [FAIL] CLKPLL not locked\r\n");
        return RT_E_CLKPLL;
    }
    TAL(TALISE_enableMultichipSync(&talDevice, 1, &mcs));
    ADIHAL_sysrefReq(talDevice.devHalInfo, SYSREF_PULSE);
    wait_ms(r, 1);
    ADIHAL_sysrefReq(talDevice.devHalInfo, SYSREF_PULSE);
    TALISE_enableMultichipSync(&talDevice, 0, &mcs);
    LOG("    CLKPLL locked, MCS status 0x%02x (%s)\r\n", mcs, ((mcs & 0x0B) == 0x0B) ? "ok" : "INCOMPLETE");
    return 0;
}

static int rt_arm_load(void *c)
{
    kc705_radio_talise_t *r = R(c);
    uint32_t api[4] = {0};
    uint8_t rev = 0;
    taliseArmVersionInfo_t arm;

    if (!r->talise_up) return -(int)KC705_RPC_ST_NOT_READY;
    LOG("[3] ARM: stream + firmware (%u bytes)\r\n", (unsigned)armBinary_size);
    TAL(TALISE_initArm(&talDevice, &talInit));
    TAL(TALISE_loadStreamFromBinary(&talDevice, &streamBinary[0]));
    TAL(TALISE_loadArmFromBinary(&talDevice, &armBinary[0], armBinary_size));
    TAL(TALISE_verifyArmChecksum(&talDevice));
    memset(&arm, 0, sizeof(arm));
    TALISE_getDeviceRev(&talDevice, &rev);
    TALISE_getArmVersion_v2(&talDevice, &arm);
    TALISE_getApiVersion(&talDevice, &api[0], &api[1], &api[2], &api[3]);
    r->arm_version = ((uint32_t)arm.majorVer << 16) | ((uint32_t)arm.minorVer << 8) | arm.rcVer;
    r->api_version = ((api[0] & 0xFF) << 24) | ((api[1] & 0xFF) << 16) | ((api[2] & 0xFF) << 8) | (api[3] & 0xFF);
    LOG("    silicon rev 0x%02x, ARM %u.%u.%u, API %u.%u.%u.%u\r\n", rev, arm.majorVer, arm.minorVer, arm.rcVer,
        (unsigned)api[0], (unsigned)api[1], (unsigned)api[2], (unsigned)api[3]);
    r->arm_up = 1;
    return 0;
}

static int rt_rf_pll(void *c, uint64_t hz)
{
    kc705_radio_talise_t *r = R(c);
    int was, e;
    if (!r->arm_up) return -(int)KC705_RPC_ST_NOT_READY;
    if (hz < LO_MIN_HZ || hz > LO_MAX_HZ) return -(int)KC705_RPC_ST_BAD_ARG;
    LOG("[4] RF PLL %u kHz\r\n", (unsigned)(hz / 1000u));
    was = radio_pause(r);
    TAL(TALISE_setRfPllFrequency(&talDevice, TAL_RF_PLL, hz));
    wait_ms(r, 200);
    e = pll_wait(r, 0x07, 300); /* CLK, RF and AUX (the ARM sets the AUX PLL up) */
    if (!e) r->lo_hz[KC705_LO_RF_PLL] = hz;
    if (!e) e = radio_resume(r, was);
    return e;
}

static int rt_init_cals(void *c, uint32_t mask)
{
    kc705_radio_talise_t *r = R(c);
    uint8_t running = 1, err = 0, ecal = 0, ecode = 0;
    uint32_t since = 0, last = 0, min = 0, a, t, t0;
    int was, e = 0;

    if (!r->arm_up) return -(int)KC705_RPC_ST_NOT_READY;
    was = radio_pause(r);
    LOG("[5] init cals 0x%05x\r\n", (unsigned)mask);
    tx_orx_mapping(&r->cfg);
    r->init_cals_req = mask;
    r->init_cals_err = 0;
    t0 = ticks();
    a = TALISE_runInitCals(&talDevice, mask);
    if (a != TALACT_NO_ACTION) return tal_fail("TALISE_runInitCals", a);
    for (t = 0; running && t < INIT_CAL_TIMEOUT_MS; t++) {
        a = TALISE_checkInitCalComplete(&talDevice, &running, &err);
        if (a != TALACT_NO_ACTION) return tal_fail("TALISE_checkInitCalComplete", a);
        if (running) wait_ms(r, 1);
    }
    if (running) {
        uint32_t done = 0;
        TALISE_abortInitCals(&talDevice, &done);
        LOG("  [FAIL] init cals timed out after %u ms (completed 0x%05x)\r\n", (unsigned)INIT_CAL_TIMEOUT_MS, (unsigned)done);
        r->init_cals_err = mask & ~done;
        return RT_E_CAL_TIMEOUT;
    }
    TALISE_getInitCalStatus(&talDevice, &since, &last, &min, &ecal, &ecode);
    if (err || ecode) r->init_cals_err = mask & ~last;
    LOG("    %s, %u ms; last run 0x%05x, since power-up 0x%05x, err flag %u cal %u code %u\r\n",
        (err || ecode) ? "ERROR" : "done", (unsigned)((ticks() - t0) / (1000u * TICKS_PER_US)), (unsigned)last,
        (unsigned)since, err, ecal, ecode);
    /* like jesd-bringup: a cal error is reported (CAL_STATUS error mask) but the bring-up continues */
    e = radio_resume(r, was);
    return e;
}

static int rt_jesd_link(void *c)
{
    kc705_radio_talise_t *r = R(c);
    int n = 0;
    if (!r->arm_up) return -(int)KC705_RPC_ST_NOT_READY;
    LOG("[6] JESD links: framer B (ORx), deframer A (Tx), SYSREF\r\n");
    r->linked = 0;
    jesd_enable(ORX_JESD_BASE, 0);
    TALISE_enableSysrefToFramer(&talDevice, TAL_FRAMER_B, 0);
    TAL(TALISE_enableFramerLink(&talDevice, TAL_FRAMER_B, 0));
    TAL(TALISE_enableFramerLink(&talDevice, TAL_FRAMER_B, 1));
    TAL(TALISE_enableSysrefToFramer(&talDevice, TAL_FRAMER_B, 1));
    jesd_enable(ORX_JESD_BASE, 1);
    /* 1 in ~5 starts the deframer reports FS lost while the FPGA waits for SYNC~: redo the Tx link */
    while (tx_link_start(r, n) && n < TX_LINK_RETRIES) n++;
    r->tx_link_retries = (uint32_t)n;
    wait_ms(r, 20);
    reg_wr(PANEL_BASE + PANEL_ERRORS, 0); /* the (re)link latched TXJ / ORJ on the front panel */
    return 0;                             /* LINK_CHECK decides */
}

static int rt_link_check(void *c)
{
    kc705_radio_talise_t *r = R(c);
    uint16_t d = 0;
    uint8_t f = 0;
    int tx_ok = tx_link_ok(&d), orx_ok = orx_link_ok();
    TALISE_readFramerStatus(&talDevice, TAL_FRAMER_B, &f);
    LOG("[7] Tx link %s (FPGA 0x%02x, deframer 0x%04x), ORx link %s (FPGA 0x%02x, framer 0x%02x)\r\n",
        tx_ok ? "DATA" : "DOWN", (unsigned)jesd_link_state(TX_JESD_BASE), d, orx_ok ? "DATA" : "DOWN",
        (unsigned)jesd_link_state(ORX_JESD_BASE), f);
    r->linked = 0;
    if (!tx_ok) return RT_E_TXLINK;
    if (!orx_ok) return RT_E_ORXLINK;
    r->linked = 1;
    return 0;
}

/* tracking cals the current channel setup can run */
static uint32_t track_allowed(const kc705_radio_cfg_t *c)
{
    uint32_t m = 0;
    if (!c->orx_enable) return 0; /* Tx tracking cals observe the Tx through the ORx */
    m |= c->orx_input == KC705_ORX2 ? KC705_TRACK_ORX2_QEC : KC705_TRACK_ORX1_QEC;
    if (c->tx_mask & 1u) m |= KC705_TRACK_TX1_LOL | KC705_TRACK_TX1_QEC;
    if (c->tx_mask & 2u) m |= KC705_TRACK_TX2_LOL | KC705_TRACK_TX2_QEC;
    return m;
}

static int rt_track_cals(void *c, uint32_t mask)
{
    kc705_radio_talise_t *r = R(c);
    uint32_t want = mask & track_allowed(&r->cfg), en = 0;
    uint32_t a;
    if (!r->arm_up) return -(int)KC705_RPC_ST_NOT_READY;
    radio_pause(r);
    a = TALISE_enableTrackingCals(&talDevice, want);
    if (a != TALACT_NO_ACTION) return tal_fail("TALISE_enableTrackingCals", a);
    TALISE_getEnabledTrackingCals(&talDevice, &en);
    r->track_mask = en;
    TALISE_setDigDcOffsetEn(&talDevice, r->dc_offset_mask); /* 0 = as in the verified jesd-bringup sequence */
    LOG("[8] tracking cals requested 0x%02x, enabled 0x%02x; radio on\r\n", (unsigned)mask, (unsigned)en);
    return radio_on(r);
}

static int rt_reset(void *c)
{
    kc705_radio_talise_t *r = R(c);
    if (r->talise_up) radio_pause(r);
    jesd_enable(TX_JESD_BASE, 0);
    jesd_enable(ORX_JESD_BASE, 0);
    gpio_set(G_AD9378_RESETB, 0); /* hold the AD9378 in reset */
    r->talise_up = r->arm_up = r->linked = r->radio_on = 0;
    r->track_mask = 0;
    return 0;
}

/* ---- runtime ------------------------------------------------------------------------------------- */

static int rt_set_lo(void *c, uint32_t which, uint64_t hz)
{
    kc705_radio_talise_t *r = R(c);
    int was, e;
    uint32_t a;
    if (which > KC705_LO_AUX_LO || hz < LO_MIN_HZ || hz > LO_MAX_HZ) return -(int)KC705_RPC_ST_BAD_ARG;
    if (!r->arm_up) return -(int)KC705_RPC_ST_NOT_READY;
    was = radio_pause(r); /* TALISE_setRfPllFrequency needs the radio off */
    a = TALISE_setRfPllFrequency(&talDevice, which == KC705_LO_AUX_LO ? TAL_AUX_PLL : TAL_RF_PLL, hz);
    if (a != TALACT_NO_ACTION) {
        radio_resume(r, was);
        return tal_fail("TALISE_setRfPllFrequency", a);
    }
    e = pll_wait(r, which == KC705_LO_AUX_LO ? 0x04 : 0x02, 500);
    if (!e) r->lo_hz[which] = hz;
    if (radio_resume(r, was) && !e) e = RT_E_PLL;
    return e;
}

static int rt_get_lo(void *c, uint32_t which, uint64_t *hz)
{
    kc705_radio_talise_t *r = R(c);
    if (which > KC705_LO_AUX_LO) return -(int)KC705_RPC_ST_BAD_ARG;
    *hz = r->lo_hz[which];
    if (r->arm_up) {
        uint64_t v = 0;
        if (TALISE_getRfPllFrequency(&talDevice, which == KC705_LO_AUX_LO ? TAL_AUX_PLL : TAL_RF_PLL, &v) == TALACT_NO_ACTION)
            *hz = v;
    }
    return 0;
}

static uint32_t rt_lo_locked(void *c)
{
    uint8_t pll = 0;
    if (!R(c)->talise_up || TALISE_getPllsLockStatus(&talDevice, &pll) != TALACT_NO_ACTION) return 0;
    return ((pll & 2) ? 1u << KC705_LO_RF_PLL : 0u) | ((pll & 4) ? 1u << KC705_LO_AUX_LO : 0u);
}

static int rt_set_tx_atten(void *c, uint32_t ch, uint32_t mdb)
{
    kc705_radio_talise_t *r = R(c);
    if (ch > 1 || mdb > TX_ATTEN_MAX_MDB) return -(int)KC705_RPC_ST_BAD_ARG;
    mdb = mdb / TX_ATTEN_STEP_MDB * TX_ATTEN_STEP_MDB;
    r->tx_atten_mdb[ch] = (uint16_t)mdb;
    if (r->arm_up) TAL(TALISE_setTxAttenuation(&talDevice, ch ? TAL_TX2 : TAL_TX1, (uint16_t)mdb));
    return 0;
}

static int rt_get_tx_atten(void *c, uint32_t ch, uint32_t *mdb)
{
    kc705_radio_talise_t *r = R(c);
    uint16_t v = 0;
    if (ch > 1) return -(int)KC705_RPC_ST_BAD_ARG;
    *mdb = r->tx_atten_mdb[ch];
    if (r->arm_up && TALISE_getTxAttenuation(&talDevice, ch ? TAL_TX2 : TAL_TX1, &v) == TALACT_NO_ACTION) *mdb = v;
    return 0;
}

static int rt_orx_select(void *c, uint32_t in)
{
    kc705_radio_talise_t *r = R(c);
    if (in > KC705_ORX2) return -(int)KC705_RPC_ST_BAD_ARG;
    if (!r->linked) return -(int)KC705_RPC_ST_NOT_READY;
    if (r->profiles[0].orx_bw_hz > KC705_ORX_LIVE_SWITCH_MAX_BW_HZ) return -(int)KC705_RPC_ST_NOT_SUPPORTED;
    r->cfg.orx_input = in;
    if (r->radio_on) {
        TAL(TALISE_setObsRxManualGain(&talDevice, orx_channel(in), r->orx_gain[in]));
        TAL(TALISE_setRxTxEnable(&talDevice, orx_enable_bits(&r->cfg), tx_channels(r->cfg.tx_mask)));
    }
    return 0;
}

static int rt_set_orx_gain(void *c, uint32_t ch, uint32_t idx)
{
    kc705_radio_talise_t *r = R(c);
    if (ch > 1 || idx < orx_gain_min() || idx > orx_gain_max()) return -(int)KC705_RPC_ST_BAD_ARG;
    r->orx_gain[ch] = (uint8_t)idx;
    /* only the active input has a gain in the device; the other one is applied when it is selected */
    if (r->arm_up && r->cfg.orx_enable && ch == r->cfg.orx_input)
        TAL(TALISE_setObsRxManualGain(&talDevice, orx_channel(ch), (uint8_t)idx));
    return 0;
}

/* nominal gain relative to the maximum index: 0.5 dB per index in the default ORx gain table */
static int32_t orx_gain_mdb(uint32_t idx) { return -(int32_t)(orx_gain_max() - idx) * 500; }

static int rt_get_orx_gain(void *c, uint32_t ch, uint32_t *idx, int32_t *mdb)
{
    kc705_radio_talise_t *r = R(c);
    uint8_t v = 0;
    if (ch > 1) return -(int)KC705_RPC_ST_BAD_ARG;
    *idx = r->orx_gain[ch];
    if (r->arm_up && r->cfg.orx_enable && ch == r->cfg.orx_input &&
        TALISE_getObsRxGain(&talDevice, orx_channel(ch), &v) == TALACT_NO_ACTION)
        *idx = v;
    *mdb = orx_gain_mdb(*idx);
    return 0;
}

static int rt_load_gain_table(void *c, const char *name)
{
    (void)c;
    if (!strcmp(name, "default")) return 0;
    return -(int)KC705_RPC_ST_NOT_SUPPORTED; /* custom tables: TALISE_programOrxGainTable, not wired yet */
}

static void rt_get_ranges(void *c, kc705_ranges_t *g)
{
    (void)c;
    g->tx_atten_min_mdb = 0;
    g->tx_atten_max_mdb = TX_ATTEN_MAX_MDB;
    g->tx_atten_step_mdb = TX_ATTEN_STEP_MDB;
    g->orx_index_min = orx_gain_min();
    g->orx_index_max = orx_gain_max();
    g->orx_gain_min_mdb = orx_gain_mdb(orx_gain_min());
    g->orx_gain_max_mdb = 0;
    g->lo_min_hz = LO_MIN_HZ;
    g->lo_max_hz = LO_MAX_HZ;
}

static int rt_cal_status(void *c, uint32_t *done, uint32_t *err)
{
    kc705_radio_talise_t *r = R(c);
    uint32_t since = 0, last = 0, min = 0;
    uint8_t ecal = 0, ecode = 0;
    if (!r->arm_up) return -(int)KC705_RPC_ST_NOT_READY;
    TAL(TALISE_getInitCalStatus(&talDevice, &since, &last, &min, &ecal, &ecode));
    *done = since;
    *err = r->init_cals_err;
    return 0;
}

/* out: FPGA Tx state (3 = DATA with SYNC~ high), FPGA ORx state (3 = DATA), AD9378 deframer A status,
 * AD9378 framer B status, lanes in use (bits 3:0 Tx lanes, bits 5:4 ORx lanes) */
static int rt_jesd_status(void *c, uint32_t out[5])
{
    uint32_t tx = jesd_link_state(TX_JESD_BASE), rx = jesd_link_state(ORX_JESD_BASE);
    uint16_t d = 0;
    uint8_t f = 0;
    out[0] = ((tx & 3) == 3 && !(tx & 0x10)) ? 2u : (tx & 3);
    out[1] = rx & 3;
    if (R(c)->talise_up) {
        TALISE_readDeframerStatus(&talDevice, TAL_DEFRAMER_A, &d);
        TALISE_readFramerStatus(&talDevice, TAL_FRAMER_B, &f);
    }
    out[2] = d;
    out[3] = f;
    out[4] = 0x3Fu;
    return 0;
}

static int rt_jesd_prbs(void *c, uint32_t dir, uint32_t order, uint32_t ms, uint32_t errs[4])
{
    (void)c; (void)dir; (void)order; (void)ms; (void)errs;
    return -(int)KC705_RPC_ST_NOT_SUPPORTED; /* needs the FPGA transceiver PRBS generator / checker */
}

static int rt_xcvr_eyescan(void *c, uint32_t dir, uint32_t lane)
{
    (void)c; (void)dir; (void)lane;
    return -(int)KC705_RPC_ST_NOT_SUPPORTED;
}

static int rt_temperature(void *c, int32_t *mdegc)
{
    int16_t t = 0;
    if (!R(c)->arm_up) return -(int)KC705_RPC_ST_NOT_READY;
    TAL(TALISE_getTemperature(&talDevice, &t));
    *mdegc = (int32_t)t * 1000;
    return 0;
}

#define USER_GPIO (G_TX1_EN | G_TX2_EN | G_ORX1_EN | G_ORX2_EN | G_ORX_TDD_SEL | G_AD9378_TEST)

/* mask / value: bits of gpio[63:32]; only the radio enable / TDD select / test pins can be set */
static int rt_gpio_set(void *c, uint32_t mask, uint32_t value)
{
    (void)c;
    if (mask & ~USER_GPIO) return -(int)KC705_RPC_ST_BAD_ARG;
    gpio_set(mask, value);
    return 0;
}

/* pin-mode enables (TX1/TX2_ENABLE, RX1/RX2_ENABLE as ORx1/ORx2); the radio runs in SPI mode, where the
 * AD9378 ignores them */
static int rt_tdd_pins(void *c, uint32_t pa, uint32_t lna)
{
    uint32_t v = ((pa & 1u) ? G_TX1_EN : 0u) | ((pa & 2u) ? G_TX2_EN : 0u) | ((lna & 1u) ? G_ORX1_EN : 0u) |
                 ((lna & 2u) ? G_ORX2_EN : 0u);
    (void)c;
    gpio_set(G_TX1_EN | G_TX2_EN | G_ORX1_EN | G_ORX2_EN, v);
    return 0;
}

static int rt_clk_status(void *c, uint32_t *src, uint32_t *locked)
{
    uint32_t rb = 0;
    *src = KC705_CLK_INTERNAL;
    *locked = 0;
    if (R(c)->clocks_up && !ad9528_readback(&rb) && (rb & AD9528_RB_PLL2_LOCKED)) *locked |= 1u; /* bit1 Si5324: not driven */
    return 0;
}

static int rt_clk_select(void *c, uint32_t src)
{
    (void)c;
    if (src == KC705_CLK_INTERNAL) return 0;
    return -(int)KC705_RPC_ST_NOT_SUPPORTED; /* AD9528 runs from its VCXO; no REFA wired up */
}

static unsigned rt_profile_count(void *c) { return R(c)->num_profiles; }
static const kc705_profile_t *rt_profile_get(void *c, unsigned i)
{
    (void)i;
    return &R(c)->profiles[0];
}

static void rt_version(void *c, uint32_t *api, uint32_t *arm, uint32_t *stream)
{
    *api = R(c)->api_version;
    *arm = R(c)->arm_version;
    *stream = 0;
}

static int rt_track_cal_status(void *c, uint32_t cal, uint32_t out[6])
{
    kc705_radio_talise_t *r = R(c);
    uint32_t pend = 0, a = TALACT_NO_ACTION;
    if (!r->arm_up) return -(int)KC705_RPC_ST_NOT_READY;
    if (!cal || (cal & (cal - 1)) || !(cal & KC705_TRACK_ALL)) return -(int)KC705_RPC_ST_BAD_ARG;
    memset(out, 0, 6 * sizeof(uint32_t));
    if (cal == KC705_TRACK_ORX1_QEC || cal == KC705_TRACK_ORX2_QEC) {
        taliseOrxQecStatus_t s;
        memset(&s, 0, sizeof(s));
        a = TALISE_getOrxQecStatus(&talDevice, cal == KC705_TRACK_ORX1_QEC ? TAL_ORX1 : TAL_ORX2, &s);
        out[0] = s.errorCode; out[1] = s.percentComplete; out[2] = s.selfcheckIrrDb;
        out[3] = s.iterCount; out[4] = s.updateCount;
    } else if (cal == KC705_TRACK_TX1_LOL || cal == KC705_TRACK_TX2_LOL) {
        taliseTxLolStatus_t s;
        memset(&s, 0, sizeof(s));
        a = TALISE_getTxLolStatus(&talDevice, cal == KC705_TRACK_TX1_LOL ? TAL_TX1 : TAL_TX2, &s);
        out[0] = s.errorCode; out[1] = s.percentComplete; out[2] = s.varianceMetric;
        out[3] = s.iterCount; out[4] = s.updateCount;
    } else {
        taliseTxQecStatus_t s;
        memset(&s, 0, sizeof(s));
        a = TALISE_getTxQecStatus(&talDevice, cal == KC705_TRACK_TX1_QEC ? TAL_TX1 : TAL_TX2, &s);
        out[0] = s.errorCode; out[1] = s.percentComplete; out[2] = s.correctionMetric;
        out[3] = s.iterCount; out[4] = s.updateCount;
    }
    if (a != TALACT_NO_ACTION) return tal_fail("tracking cal status", a);
    TALISE_getPendingTrackingCals(&talDevice, &pend);
    out[5] = pend;
    return 0;
}

static int rt_track_window(void *c, uint32_t ms)
{
    kc705_radio_talise_t *r = R(c);
    if (!r->arm_up) return -(int)KC705_RPC_ST_NOT_READY;
    if (!r->cfg.orx_enable) return -(int)KC705_RPC_ST_NOT_SUPPORTED;
    if (!ms || ms > 60000u) return -(int)KC705_RPC_ST_BAD_ARG;
    if (!r->radio_on) return -(int)KC705_RPC_ST_NOT_READY;
    TAL(TALISE_setRxTxEnable(&talDevice, TAL_RXOFF_EN, tx_channels(r->cfg.tx_mask)));
    wait_ms(r, ms);
    TAL(TALISE_setRxTxEnable(&talDevice, orx_enable_bits(&r->cfg), tx_channels(r->cfg.tx_mask)));
    return 0;
}

const kc705_radio_ops_t kc705_radio_talise_ops = {
    rt_clocks_init, rt_talise_init, rt_arm_load, rt_rf_pll, rt_init_cals, rt_jesd_link, rt_link_check,
    rt_track_cals, rt_reset, rt_set_lo, rt_get_lo, rt_lo_locked, rt_set_tx_atten, rt_get_tx_atten,
    rt_orx_select, rt_set_orx_gain, rt_get_orx_gain, rt_load_gain_table, rt_get_ranges, rt_cal_status,
    rt_jesd_status, rt_jesd_prbs, rt_xcvr_eyescan, rt_temperature, rt_gpio_set, rt_tdd_pins, rt_clk_status,
    rt_clk_select, rt_profile_count, rt_profile_get, rt_version, rt_track_cal_status, rt_track_window,
};

void kc705_radio_talise_init(kc705_radio_talise_t *r)
{
    kc705_profile_t *p = &r->profiles[0];
    uint32_t fs;
    memset(r, 0, sizeof(*r));
    /* the one profile the FPGA links support (lane rate 9.8304 Gb/s, dev_clk 245.76 MHz with 2 samples per
     * clock): rates from talInit, name as in the simulator so hosts see the same profile list */
    fs = talInit.tx.txProfile.txInputRate_kHz * 1000u;
    strcpy(p->name, "tx491_orx491");
    p->sample_rate_hz = fs;
    p->tx_bw_hz = talInit.tx.txProfile.rfBandwidth_Hz;
    p->orx_bw_hz = talInit.obsRx.orxProfile.rfBandwidth_Hz;
    p->lane_rate_khz = (uint32_t)((uint64_t)fs * 20u / 1000u);
    r->num_profiles = 1;
    r->tx_atten_mdb[0] = r->tx_atten_mdb[1] = TX_ATTEN_DEFAULT_MDB;
    r->orx_gain[0] = r->orx_gain[1] = ORX_GAIN_DEFAULT;
    r->lo_hz[0] = r->lo_hz[1] = 2400000000ull;
}

int kc705_radio_talise_set_dc_offset(kc705_radio_talise_t *r, uint8_t mask)
{
    uint8_t rb = 0;
    r->dc_offset_mask = mask & 0x0Cu;
    if (!r->arm_up) return 0;
    TAL(TALISE_setDigDcOffsetEn(&talDevice, r->dc_offset_mask));
    TALISE_getDigDcOffsetEn(&talDevice, &rb);
    LOG("ORx digital DC offset enable 0x%x (read back 0x%x)\r\n", r->dc_offset_mask, rb);
    return 0;
}

void kc705_radio_talise_print_status(kc705_radio_talise_t *r)
{
    uint32_t js[5];
    rt_jesd_status(r, js);
    LOG("radio: clocks %u, talise %u, ARM %u, linked %u, radio on %u; Tx mask %u, ORx%u %s, track 0x%02x\r\n",
        r->clocks_up, r->talise_up, r->arm_up, r->linked, r->radio_on, (unsigned)r->cfg.tx_mask,
        (unsigned)r->cfg.orx_input + 1, r->cfg.orx_enable ? "on" : "off", (unsigned)r->track_mask);
    LOG("  LO RF %u kHz, AUX %u kHz, locked 0x%x; Tx atten %u / %u mdB, ORx gain %u / %u\r\n",
        (unsigned)(r->lo_hz[0] / 1000u), (unsigned)(r->lo_hz[1] / 1000u), (unsigned)rt_lo_locked(r),
        r->tx_atten_mdb[0], r->tx_atten_mdb[1], r->orx_gain[0], r->orx_gain[1]);
    LOG("  JESD: FPGA Tx %u, ORx %u, deframer 0x%04x, framer 0x%02x, Tx link retries %u\r\n", (unsigned)js[0],
        (unsigned)js[1], (unsigned)js[2], (unsigned)js[3], (unsigned)r->tx_link_retries);
    jesd_tx_print();
    jesd_rx_print(ORX_JESD_BASE, "ORx link");
    ad9528_print_status();
}

void kc705_radio_talise_print_cals(kc705_radio_talise_t *r)
{
    static const uint32_t bits[] = {KC705_TRACK_ORX1_QEC, KC705_TRACK_ORX2_QEC, KC705_TRACK_TX1_LOL,
                                    KC705_TRACK_TX2_LOL, KC705_TRACK_TX1_QEC, KC705_TRACK_TX2_QEC};
    static const char *names[] = {"ORx1 QEC", "ORx2 QEC", "Tx1 LOL", "Tx2 LOL", "Tx1 QEC", "Tx2 QEC"};
    uint32_t d = 0, e = 0, v[6];
    unsigned i;
    if (rt_cal_status(r, &d, &e)) {
        LOG("radio not initialised\r\n");
        return;
    }
    LOG("init cals: last request 0x%05x, done since power-up 0x%05x, failed 0x%05x\r\n",
        (unsigned)r->init_cals_req, (unsigned)d, (unsigned)e);
    for (i = 0; i < 6; i++) {
        if (!(r->track_mask & bits[i])) continue;
        if (!rt_track_cal_status(r, bits[i], v))
            LOG("  %-8s err %u, %u%%, metric %u, iter %u, updates %u, pending 0x%02x\r\n", names[i],
                (unsigned)v[0], (unsigned)v[1], (unsigned)v[2], (unsigned)v[3], (unsigned)v[4], (unsigned)v[5]);
    }
}
