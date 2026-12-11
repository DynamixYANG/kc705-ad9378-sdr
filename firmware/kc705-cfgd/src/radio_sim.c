#include "radio_sim.h"

#include <string.h>

#include "kc705/kc705_rpc_ops.h"

/* Ranges are placeholders until checked against the AD9378 datasheet / Talise gain tables. */
#define SIM_TX_ATTEN_MAX 41950u
#define SIM_TX_ATTEN_STEP 50u
#define SIM_ORX_INDEX_MIN 195u
#define SIM_ORX_INDEX_MAX 255u
#define SIM_LO_MIN 75000000ull
#define SIM_LO_MAX 6000000000ull

#define R(ctx) ((kc705_radio_sim_t *)(ctx))

static void add_profile(kc705_radio_sim_t *r, const char *name, uint32_t fs, uint32_t tx_bw, uint32_t orx_bw)
{
    kc705_profile_t *p = &r->profiles[r->num_profiles++];
    memset(p, 0, sizeof(*p));
    strncpy(p->name, name, sizeof(p->name) - 1);
    p->sample_rate_hz = fs;
    p->tx_bw_hz = tx_bw;
    p->orx_bw_hz = orx_bw;
    /* Tx L=4 M=4 F=2 and ORx L=2 M=2 F=2, 8b/10b: lane rate = fs * 20 on both links */
    p->lane_rate_khz = (uint32_t)((uint64_t)fs * 20u / 1000u);
}

void kc705_radio_sim_init(kc705_radio_sim_t *r)
{
    memset(r, 0, sizeof(*r));
    /* AD9378-2 profiles that fit the fixed FPGA links (lane rate 3.6864-10.3125 Gb/s: Talise minimum,
     * KC705 GTX maximum), plus a low-rate one for running the simulator in real time.
     * 122.88 MSPS (2.4576 Gb/s lanes) and 307.2 MSPS (12.288 Gb/s) do not fit. */
    add_profile(r, "tx245_orx245", 245760000u, 200000000u, 200000000u);
    add_profile(r, "tx491_orx491", 491520000u, 450000000u, 450000000u);
    add_profile(r, "sim_1m92", 1920000u, 1500000u, 1500000u);
    r->profile = -1;
    r->lo_hz[0] = r->lo_hz[1] = 2400000000ull;
    r->orx_index[0] = r->orx_index[1] = SIM_ORX_INDEX_MAX;
    r->tx_atten_mdb[0] = r->tx_atten_mdb[1] = 10000;
    r->temp_mdegc = 45000;
    strcpy(r->gain_table, "default");
}

int32_t kc705_radio_sim_orx_gain_mdb(uint32_t index)
{
    return -(int32_t)(SIM_ORX_INDEX_MAX - index) * 500;
}

static int fail(kc705_radio_sim_t *r, uint32_t step) { return r->fail_step == step ? (r->fail_code ? r->fail_code : 1) : 0; }

static int clocks_init(void *c)
{
    int e = fail(R(c), KC705_STEP_CLOCKS);
    if (!e) R(c)->clocks_up = 1;
    return e;
}
static int talise_init(void *c, const kc705_profile_t *p, const kc705_radio_cfg_t *cfg)
{
    kc705_radio_sim_t *r = R(c);
    int e;
    unsigned i;
    if (!r->clocks_up) return -(int)KC705_RPC_ST_NOT_READY;
    if ((e = fail(r, KC705_STEP_TALISE_INIT))) return e;
    if (cfg->orx_input > KC705_ORX2 || cfg->tx_mask > 3u) return -(int)KC705_RPC_ST_BAD_ARG;
    r->orx_input = cfg->orx_input;
    r->cfg = *cfg;
    r->talise_up = 1;
    r->arm_up = 0;
    r->linked = 0;
    r->lo_locked = 0;
    for (i = 0; i < r->num_profiles; i++)
        if (&r->profiles[i] == p) r->profile = (int)i;
    return 0;
}
static int arm_load(void *c)
{
    int e;
    if (!R(c)->talise_up) return -(int)KC705_RPC_ST_NOT_READY;
    if ((e = fail(R(c), KC705_STEP_ARM_LOAD))) return e;
    R(c)->arm_up = 1;
    return 0;
}
static int set_lo(void *c, uint32_t which, uint64_t hz)
{
    if (which > 1) return -(int)KC705_RPC_ST_BAD_ARG;
    if (hz < SIM_LO_MIN || hz > SIM_LO_MAX) return -(int)KC705_RPC_ST_BAD_ARG;
    R(c)->lo_hz[which] = hz;
    R(c)->lo_locked |= 1u << which;
    return 0;
}
static int rf_pll(void *c, uint64_t hz)
{
    int e;
    if (!R(c)->arm_up) return -(int)KC705_RPC_ST_NOT_READY;
    if ((e = fail(R(c), KC705_STEP_RF_PLL))) return e;
    return set_lo(c, KC705_LO_RF_PLL, hz);
}
static int init_cals(void *c, uint32_t mask)
{
    int e;
    if (!R(c)->arm_up) return -(int)KC705_RPC_ST_NOT_READY;
    if ((e = fail(R(c), KC705_STEP_INIT_CALS))) {
        R(c)->cal_err = mask;
        return e;
    }
    R(c)->cal_done |= mask;
    R(c)->cal_err = 0;
    return 0;
}
static int jesd_link(void *c)
{
    int e;
    if (!R(c)->arm_up) return -(int)KC705_RPC_ST_NOT_READY;
    if ((e = fail(R(c), KC705_STEP_JESD_LINK))) return e;
    R(c)->linked = 1;
    return 0;
}
static int link_check(void *c)
{
    int e = fail(R(c), KC705_STEP_LINK_CHECK);
    if (e) {
        R(c)->linked = 0;
        return e;
    }
    return R(c)->linked ? 0 : 1;
}
static int track_cals(void *c, uint32_t mask)
{
    int e;
    if (!R(c)->arm_up) return -(int)KC705_RPC_ST_NOT_READY;
    if ((e = fail(R(c), KC705_STEP_TRACK_CALS))) return e;
    R(c)->track_mask = mask;
    if (mask & KC705_TRACK_ORX1_QEC) R(c)->track_iter[2]++;
    if (mask & KC705_TRACK_ORX2_QEC) R(c)->track_iter[3]++;
    return 0;
}
static int reset(void *c)
{
    kc705_radio_sim_t *r = R(c);
    r->talise_up = r->arm_up = r->linked = 0;
    r->lo_locked = 0;
    r->profile = -1;
    return 0;
}
static int get_lo(void *c, uint32_t which, uint64_t *hz)
{
    if (which > 1) return -(int)KC705_RPC_ST_BAD_ARG;
    *hz = R(c)->lo_hz[which];
    return 0;
}
static uint32_t lo_locked(void *c) { return R(c)->lo_locked; }
static int set_tx_atten(void *c, uint32_t ch, uint32_t mdb)
{
    if (ch > 1 || mdb > SIM_TX_ATTEN_MAX) return -(int)KC705_RPC_ST_BAD_ARG;
    R(c)->tx_atten_mdb[ch] = mdb / SIM_TX_ATTEN_STEP * SIM_TX_ATTEN_STEP;
    return 0;
}
static int get_tx_atten(void *c, uint32_t ch, uint32_t *mdb)
{
    if (ch > 1) return -(int)KC705_RPC_ST_BAD_ARG;
    *mdb = R(c)->tx_atten_mdb[ch];
    return 0;
}
static int orx_select(void *c, uint32_t in)
{
    kc705_radio_sim_t *r = R(c);
    if (in > KC705_ORX2) return -(int)KC705_RPC_ST_BAD_ARG;
    if (r->profile < 0 || !r->linked) return -(int)KC705_RPC_ST_NOT_READY;
    if (r->profiles[r->profile].orx_bw_hz > KC705_ORX_LIVE_SWITCH_MAX_BW_HZ) return -(int)KC705_RPC_ST_NOT_SUPPORTED;
    r->orx_input = in;
    return 0;
}
static int set_orx_gain(void *c, uint32_t ch, uint32_t idx)
{
    if (ch > 1 || idx < SIM_ORX_INDEX_MIN || idx > SIM_ORX_INDEX_MAX) return -(int)KC705_RPC_ST_BAD_ARG;
    R(c)->orx_index[ch] = idx;
    return 0;
}
static int get_orx_gain(void *c, uint32_t ch, uint32_t *idx, int32_t *mdb)
{
    if (ch > 1) return -(int)KC705_RPC_ST_BAD_ARG;
    *idx = R(c)->orx_index[ch];
    *mdb = kc705_radio_sim_orx_gain_mdb(*idx);
    return 0;
}
static int load_gain_table(void *c, const char *name)
{
    if (!name[0]) return -(int)KC705_RPC_ST_BAD_ARG;
    strncpy(R(c)->gain_table, name, 31);
    return 0;
}
static void get_ranges(void *c, kc705_ranges_t *g)
{
    (void)c;
    g->tx_atten_min_mdb = 0;
    g->tx_atten_max_mdb = SIM_TX_ATTEN_MAX;
    g->tx_atten_step_mdb = SIM_TX_ATTEN_STEP;
    g->orx_index_min = SIM_ORX_INDEX_MIN;
    g->orx_index_max = SIM_ORX_INDEX_MAX;
    g->orx_gain_min_mdb = kc705_radio_sim_orx_gain_mdb(SIM_ORX_INDEX_MIN);
    g->orx_gain_max_mdb = kc705_radio_sim_orx_gain_mdb(SIM_ORX_INDEX_MAX);
    g->lo_min_hz = SIM_LO_MIN;
    g->lo_max_hz = SIM_LO_MAX;
}
static int cal_status(void *c, uint32_t *d, uint32_t *e)
{
    *d = R(c)->cal_done;
    *e = R(c)->cal_err;
    return 0;
}
static int jesd_status(void *c, uint32_t out[5])
{
    /* 3 = DATA phase (CGS=1, ILAS=2, DATA=3), matching the ADI axi_jesd204 link state encoding used by the real backend */
    uint32_t st = R(c)->linked ? 3u : 0u;
    out[0] = st;
    out[1] = st;
    out[2] = R(c)->linked ? 0x0Fu : 0u; /* deframer: all lanes valid */
    out[3] = R(c)->linked ? 0x0Fu : 0u; /* framer */
    out[4] = 0x0Fu;
    return 0;
}
static int jesd_prbs(void *c, uint32_t dir, uint32_t order, uint32_t ms, uint32_t errs[4])
{
    unsigned i;
    (void)dir;
    (void)order;
    (void)ms;
    for (i = 0; i < 4; i++) errs[i] = R(c)->prbs_errs;
    return 0;
}
static int xcvr_eyescan(void *c, uint32_t dir, uint32_t lane)
{
    (void)c;
    (void)dir;
    (void)lane;
    return -(int)KC705_RPC_ST_NOT_SUPPORTED;
}
static int temperature(void *c, int32_t *t)
{
    *t = R(c)->temp_mdegc;
    return 0;
}
static int gpio_set(void *c, uint32_t mask, uint32_t value)
{
    R(c)->gpio = (R(c)->gpio & ~mask) | (value & mask);
    return 0;
}
static int tdd_pins(void *c, uint32_t pa, uint32_t lna)
{
    R(c)->pa_mask = pa;
    R(c)->lna_mask = lna;
    return 0;
}
static int clk_status(void *c, uint32_t *src, uint32_t *locked)
{
    *src = R(c)->clk_source;
    *locked = R(c)->clocks_up ? 0x3u : 0u; /* bit0 AD9528, bit1 Si5324 */
    return 0;
}
static int clk_select(void *c, uint32_t src)
{
    if (src > 1) return -(int)KC705_RPC_ST_BAD_ARG;
    R(c)->clk_source = src;
    return 0;
}
static unsigned profile_count(void *c) { return R(c)->num_profiles; }
static const kc705_profile_t *profile_get(void *c, unsigned i)
{
    return i < R(c)->num_profiles ? &R(c)->profiles[i] : &R(c)->profiles[0];
}
static int track_cal_status(void *c, uint32_t cal, uint32_t out[6])
{
    kc705_radio_sim_t *r = R(c);
    unsigned b;
    if (!r->arm_up) return -(int)KC705_RPC_ST_NOT_READY;
    if (!cal || (cal & (cal - 1)) || !(cal & KC705_TRACK_ALL)) return -(int)KC705_RPC_ST_BAD_ARG;
    for (b = 0; !(cal & (1u << b)); b++) {}
    out[0] = 0;
    out[1] = (r->track_mask & cal) ? (r->track_iter[b] ? 100u : 0u) : 0u;
    /* ORx QEC metric is the self-check image rejection in dB; Tx cals report a correction metric */
    out[2] = (r->track_mask & cal) && r->track_iter[b] ? ((cal & (KC705_TRACK_ORX1_QEC | KC705_TRACK_ORX2_QEC)) ? 70u : 12u) : 0u;
    out[3] = r->track_iter[b];
    out[4] = r->track_iter[b];
    /* Tx tracking cals wait for an ORx-off window; ORx QEC runs on its own */
    out[5] = r->track_windows ? 0u
                              : r->track_mask & (KC705_TRACK_TX1_LOL | KC705_TRACK_TX2_LOL | KC705_TRACK_TX1_QEC | KC705_TRACK_TX2_QEC);
    return 0;
}
static int track_window(void *c, uint32_t ms)
{
    kc705_radio_sim_t *r = R(c);
    unsigned b;
    if (!r->arm_up) return -(int)KC705_RPC_ST_NOT_READY;
    if (!r->cfg.orx_enable) return -(int)KC705_RPC_ST_NOT_SUPPORTED;
    if (!ms || ms > 60000u) return -(int)KC705_RPC_ST_BAD_ARG;
    r->track_windows++;
    for (b = 2; b < 8; b++)
        if (r->track_mask & (1u << b)) r->track_iter[b] += 1u + ms / 500u;
    return 0;
}
static void version(void *c, uint32_t *api, uint32_t *arm, uint32_t *stream)
{
    (void)c;
    *api = 0; /* the real backend reports the AD9378/9 Talise API version it was built with */
    *arm = 0;
    *stream = 0;
}

const kc705_radio_ops_t kc705_radio_sim_ops = {
    clocks_init, talise_init, arm_load,    rf_pll,      init_cals,     jesd_link,     link_check, track_cals,
    reset,       set_lo,      get_lo,      lo_locked,   set_tx_atten,  get_tx_atten,  orx_select,    set_orx_gain,
    get_orx_gain, load_gain_table, get_ranges, cal_status, jesd_status, jesd_prbs, xcvr_eyescan, temperature,
    gpio_set,    tdd_pins,    clk_status,  clk_select,  profile_count, profile_get,   version,
    track_cal_status, track_window,
};
