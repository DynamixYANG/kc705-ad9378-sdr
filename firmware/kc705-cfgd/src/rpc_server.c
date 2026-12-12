#include "rpc_server.h"

#include <string.h>

#include "kc705/kc705_rpc.h"

#define RD(s, a) ((s)->bus.rd((s)->bus.ctx, (a)))
#define WR(s, a, v) ((s)->bus.wr((s)->bus.ctx, (a), (v)))

static void publish_state(kc705_rpc_server_t *s)
{
    uint32_t v = (s->step & 0xFF) | (s->ready ? KC705_SYS_RADIO_STATE_READY_MASK : 0) |
                 (s->err_code ? KC705_SYS_RADIO_STATE_ERROR_MASK : 0) | ((s->err_code & 0xFFFF) << 16);
    WR(s, KC705_SYS_RADIO_STATE, v);
}

static const kc705_use_case_t *use_case(const kc705_rpc_server_t *s) { return &kc705_use_cases[s->use_case]; }

static int find_use_case(const kc705_rpc_server_t *s, const char *name)
{
    unsigned i;
    if (!name[0]) return (int)s->use_case;
    for (i = 0; i < kc705_use_case_count; i++)
        if (strncmp(kc705_use_cases[i].name, name, 31) == 0) return (int)i;
    return -1;
}

static int find_profile(kc705_rpc_server_t *s, const char *name)
{
    unsigned i, n = s->ops->profile_count(s->radio);
    if (!name[0]) return s->profile >= 0 ? s->profile : 0;
    for (i = 0; i < n; i++)
        if (strncmp(s->ops->profile_get(s->radio, i)->name, name, 31) == 0) return (int)i;
    return -1;
}

void kc705_rpc_init(kc705_rpc_server_t *s, kc705_bus_t bus, const kc705_radio_ops_t *ops, void *radio)
{
    memset(s, 0, sizeof(*s));
    s->bus = bus;
    s->ops = ops;
    s->radio = radio;
    s->profile = -1;
    s->lo_hz = 2400000000ull;
    s->aux_lo_hz = 2400000000ull;
    s->use_case = KC705_DEFAULT_USE_CASE;
    s->init_cal_mask = KC705_DEFAULT_INIT_CALS;
    s->track_mask = KC705_DEFAULT_TRACK_CALS;
    s->next_job_id = 1;
    publish_state(s);
    WR(s, KC705_MBOX_RESP_STATUS, 0);
}

/* ---- bring-up sequence ---------------------------------------------------------------------------- */

static int run_step(kc705_rpc_server_t *s, uint32_t step, int profile)
{
    const kc705_radio_ops_t *o = s->ops;
    switch (step) {
    case KC705_STEP_CLOCKS: return o->clocks_init(s->radio);
    case KC705_STEP_TALISE_INIT: {
        const kc705_profile_t *p = o->profile_get(s->radio, (unsigned)profile);
        kc705_radio_cfg_t cfg = use_case(s)->cfg;
        int r;
        cfg.orx_input = s->orx_input;
        r = o->talise_init(s->radio, p, &cfg);
        if (r == 0) {
            s->profile = profile;
            WR(s, KC705_SYS_SAMPLE_RATE, p->sample_rate_hz);
        }
        return r;
    }
    case KC705_STEP_ARM_LOAD: return o->arm_load(s->radio);
    case KC705_STEP_RF_PLL: {
        int r = o->rf_pll(s->radio, s->lo_hz);
        if (!r && use_case(s)->cfg.orx_enable && use_case(s)->cfg.orx_lo == KC705_LO_AUX_LO)
            r = o->set_lo(s->radio, KC705_LO_AUX_LO, s->aux_lo_hz);
        return r;
    }
    case KC705_STEP_INIT_CALS: return o->init_cals(s->radio, s->init_cal_mask);
    case KC705_STEP_JESD_LINK: return o->jesd_link(s->radio);
    case KC705_STEP_LINK_CHECK: return o->link_check(s->radio);
    case KC705_STEP_TRACK_CALS: return o->track_cals(s->radio, s->track_mask);
    default: return -(int)KC705_RPC_ST_BAD_ARG;
    }
}

static uint32_t start_job(kc705_rpc_server_t *s, kc705_jobkind_t kind, uint32_t first, uint32_t last, int profile)
{
    if (s->job.kind != KC705_JOBKIND_NONE) {
        /* keep the previous job's result queryable for a while */
        unsigned i;
        for (i = 3; i > 0; i--) s->history[i] = s->history[i - 1];
        s->history[0].id = s->job.id;
        s->history[0].state = s->job.state;
        s->history[0].step = s->job.kind == KC705_JOBKIND_SEQUENCE ? s->job.step : 0;
        s->history[0].err_code = s->job.err_code;
    }
    s->job.id = s->next_job_id++;
    s->job.kind = kind;
    s->job.state = KC705_JOB_RUNNING;
    s->job.step = first;
    s->job.last_step = last;
    s->job.err_code = 0;
    s->job.profile = profile;
    if (kind == KC705_JOBKIND_SEQUENCE) {
        /* a sequence restarts the radio from step `first`: drop readiness until it completes */
        s->ready = 0;
        s->err_code = 0;
        s->err_step = 0;
        s->step = first - 1;
        publish_state(s);
    }
    return s->job.id;
}

static void job_fail(kc705_rpc_server_t *s, uint32_t step, int r)
{
    uint32_t code = r > 0 ? (uint32_t)r : (uint32_t)(0x8000 | (uint32_t)(-r));
    s->job.state = KC705_JOB_FAILED;
    s->job.err_code = code;
    if (s->job.kind == KC705_JOBKIND_SEQUENCE) {
        s->err_step = step;
        s->err_code = code;
        s->ready = 0;
        publish_state(s);
    }
}

static void job_advance_step(kc705_rpc_server_t *s);

static void job_advance(kc705_rpc_server_t *s)
{
    s->in_step = 1;
    job_advance_step(s);
    s->in_step = 0;
}

static void job_advance_step(kc705_rpc_server_t *s)
{
    int r;
    switch (s->job.kind) {
    case KC705_JOBKIND_SEQUENCE:
        r = run_step(s, s->job.step, s->job.profile);
        if (r) {
            job_fail(s, s->job.step, r);
            return;
        }
        s->step = s->job.step;
        if (s->job.step >= s->job.last_step) {
            s->step = KC705_STEP_READY;
            s->ready = 1;
            s->job.state = KC705_JOB_DONE;
        } else {
            s->job.step++;
        }
        publish_state(s);
        return;
    case KC705_JOBKIND_CAL:
        r = s->ops->init_cals(s->radio, s->job.args[0]);
        if (r) job_fail(s, KC705_STEP_INIT_CALS, r);
        else s->job.state = KC705_JOB_DONE;
        return;
    case KC705_JOBKIND_PRBS:
        r = s->ops->jesd_prbs(s->radio, s->job.args[0], s->job.args[1], s->job.args[2], s->prbs_errs);
        if (r) job_fail(s, KC705_STEP_LINK_CHECK, r);
        else s->job.state = KC705_JOB_DONE;
        return;
    case KC705_JOBKIND_EYESCAN:
        r = s->ops->xcvr_eyescan(s->radio, s->job.args[0], s->job.args[1]);
        if (r) job_fail(s, KC705_STEP_LINK_CHECK, r);
        else s->job.state = KC705_JOB_DONE;
        return;
    case KC705_JOBKIND_TRACK_WINDOW:
        r = s->ops->track_window(s->radio, s->job.args[0]);
        if (r) job_fail(s, KC705_STEP_TRACK_CALS, r);
        else s->job.state = KC705_JOB_DONE;
        return;
    case KC705_JOBKIND_ORX_SELECT:
        r = s->ops->orx_select(s->radio, s->job.args[0]);
        if (r) {
            job_fail(s, KC705_STEP_TRACK_CALS, r);
        } else {
            s->orx_input = s->job.args[0];
            s->job.state = KC705_JOB_DONE;
        }
        return;
    default: return;
    }
}

/* ---- request handling ------------------------------------------------------------------------------ */

typedef struct {
    const uint32_t *a;
    uint32_t n;
    uint32_t *r;
    uint32_t nr;
} call_t;

static int need_args(call_t *c, uint32_t n) { return c->n >= n; }
static void put(call_t *c, uint32_t v)
{
    if (c->nr < KC705_RPC_MAX_REPLY) c->r[c->nr++] = v;
}
static void put64(call_t *c, uint64_t v)
{
    put(c, (uint32_t)v);
    put(c, (uint32_t)(v >> 32));
}
static void put_str(call_t *c, const char *str)
{
    uint32_t w[8];
    unsigned i;
    kc705_rpc_put_str32(w, str);
    for (i = 0; i < 8; i++) put(c, w[i]);
}
static void get_str(call_t *c, uint32_t at, char *out)
{
    if (c->n >= at + 8) kc705_rpc_get_str32(c->a + at, out);
    else out[0] = 0;
}

static uint32_t result(call_t *c, int r)
{
    if (r == 0) return KC705_RPC_ST_OK;
    if (r < 0) return (uint32_t)(-r);
    c->nr = 0;
    put(c, (uint32_t)r);
    return KC705_RPC_ST_HW_ERROR;
}

/* the radio hardware is in use by a running step or an outer request: answer from the state machine only */
static int hw_busy(const kc705_rpc_server_t *s) { return s->in_step || s->depth > 1; }

static int job_running(kc705_rpc_server_t *s) { return s->job.state == KC705_JOB_RUNNING && s->job.kind != KC705_JOBKIND_NONE; }

/* the ORx input of the active profile can be changed without re-initialising the AD9378-2 */
static int orx_live_switch(kc705_rpc_server_t *s)
{
    return s->profile >= 0 &&
           s->ops->profile_get(s->radio, (unsigned)s->profile)->orx_bw_hz <= KC705_ORX_LIVE_SWITCH_MAX_BW_HZ;
}

static uint32_t dispatch(kc705_rpc_server_t *s, uint16_t op, call_t *c)
{
    const kc705_radio_ops_t *o = s->ops;
    char name[32];
    int r;

    /* calls that are always allowed */
    switch (op) {
    case KC705_OP_VERSION: {
        uint32_t api = 0, arm = 0, stream = 0;
        o->version(s->radio, &api, &arm, &stream);
        put(c, KC705_FW_VERSION);
        put(c, api);
        put(c, arm);
        put(c, stream);
        return KC705_RPC_ST_OK;
    }
    case KC705_OP_STATUS: {
        uint32_t js[5] = {0};
        int32_t t = 0;
        /* inside a running step the radio hardware belongs to that step: report the state machine only */
        if (!hw_busy(s)) {
            o->jesd_status(s->radio, js);
            o->temperature(s->radio, &t);
        }
        put(c, s->step);
        put(c, s->ready);
        put(c, s->err_step);
        put(c, s->err_code);
        put(c, hw_busy(s) ? 0u : o->lo_locked(s->radio));
        put(c, (js[0] == 3 ? 1u : 0u) | (js[1] == 3 ? 2u : 0u));
        put(c, (uint32_t)t);
        return KC705_RPC_ST_OK;
    }
    case KC705_OP_JOB_STATUS:
        if (!need_args(c, 1)) return KC705_RPC_ST_BAD_ARG;
        if (c->a[0] != s->job.id || s->job.kind == KC705_JOBKIND_NONE) {
            unsigned i;
            for (i = 0; i < 4; i++)
                if (s->history[i].id && s->history[i].id == c->a[0]) {
                    put(c, s->history[i].state);
                    put(c, s->history[i].step);
                    put(c, s->history[i].err_code);
                    return KC705_RPC_ST_OK;
                }
            return KC705_RPC_ST_NOT_FOUND;
        }
        put(c, s->job.state);
        put(c, s->job.kind == KC705_JOBKIND_SEQUENCE ? s->job.step : 0);
        put(c, s->job.err_code);
        return KC705_RPC_ST_OK;
    case KC705_OP_PROFILE_LIST: {
        unsigned i, n = o->profile_count(s->radio);
        put(c, n);
        for (i = 0; i < n; i++) put_str(c, o->profile_get(s->radio, i)->name);
        return KC705_RPC_ST_OK;
    }
    case KC705_OP_PROFILE_INFO: {
        const kc705_profile_t *p;
        int idx;
        get_str(c, 0, name);
        idx = find_profile(s, name);
        if (idx < 0) return KC705_RPC_ST_NOT_FOUND;
        p = o->profile_get(s->radio, (unsigned)idx);
        put_str(c, p->name);
        put(c, p->sample_rate_hz);
        put(c, p->tx_bw_hz);
        put(c, p->orx_bw_hz);
        put(c, p->lane_rate_khz);
        return KC705_RPC_ST_OK;
    }
    case KC705_OP_TEMPERATURE: {
        int32_t t = 0;
        if (hw_busy(s)) return KC705_RPC_ST_BUSY;
        r = o->temperature(s->radio, &t);
        if (!r) put(c, (uint32_t)t);
        return result(c, r);
    }
    case KC705_OP_CLK_STATUS: {
        uint32_t src = 0, lk = 0;
        if (hw_busy(s)) return KC705_RPC_ST_BUSY;
        r = o->clk_status(s->radio, &src, &lk);
        if (!r) {
            put(c, src);
            put(c, lk);
        }
        return result(c, r);
    }
    case KC705_OP_USE_CASE_LIST: {
        unsigned i;
        put(c, kc705_use_case_count);
        for (i = 0; i < kc705_use_case_count; i++) put_str(c, kc705_use_cases[i].name);
        return KC705_RPC_ST_OK;
    }
    case KC705_OP_USE_CASE_INFO: {
        const kc705_use_case_t *u;
        int idx;
        get_str(c, 0, name);
        idx = find_use_case(s, name);
        if (idx < 0) return KC705_RPC_ST_NOT_FOUND;
        u = &kc705_use_cases[idx];
        put_str(c, u->name);
        put(c, u->cfg.tx_mask);
        put(c, u->cfg.orx_enable);
        put(c, u->cfg.orx_lo);
        put(c, u->init_cals);
        put(c, u->track_cals);
        put_str(c, u->profile);
        return KC705_RPC_ST_OK;
    }
    case KC705_OP_ORX_INPUT:
        put(c, s->orx_input);
        put(c, (uint32_t)orx_live_switch(s));
        return KC705_RPC_ST_OK;
    case KC705_OP_GET_RANGES: {
        kc705_ranges_t g;
        o->get_ranges(s->radio, &g);
        put(c, g.tx_atten_min_mdb);
        put(c, g.tx_atten_max_mdb);
        put(c, g.tx_atten_step_mdb);
        put(c, g.orx_index_min);
        put(c, g.orx_index_max);
        put(c, (uint32_t)g.orx_gain_min_mdb);
        put(c, (uint32_t)g.orx_gain_max_mdb);
        put64(c, g.lo_min_hz);
        put64(c, g.lo_max_hz);
        return KC705_RPC_ST_OK;
    }
    default: break;
    }

    if (job_running(s) || hw_busy(s)) return KC705_RPC_ST_BUSY;

    /* lifecycle and jobs */
    switch (op) {
    case KC705_OP_INIT: {
        int idx;
        get_str(c, 0, name);
        idx = find_profile(s, name);
        if (idx < 0) return KC705_RPC_ST_NOT_FOUND;
        put(c, start_job(s, KC705_JOBKIND_SEQUENCE, KC705_STEP_CLOCKS, KC705_STEP_TRACK_CALS, idx));
        return KC705_RPC_ST_JOB_STARTED;
    }
    case KC705_OP_PROFILE_LOAD: {
        int idx;
        get_str(c, 0, name);
        if (!name[0]) return KC705_RPC_ST_BAD_ARG;
        idx = find_profile(s, name);
        if (idx < 0) return KC705_RPC_ST_NOT_FOUND;
        /* clocks must already be up; re-run Talise init through tracking cals (steps 2-8) */
        if (s->step < KC705_STEP_CLOCKS && !s->ready)
            put(c, start_job(s, KC705_JOBKIND_SEQUENCE, KC705_STEP_CLOCKS, KC705_STEP_TRACK_CALS, idx));
        else
            put(c, start_job(s, KC705_JOBKIND_SEQUENCE, KC705_STEP_TALISE_INIT, KC705_STEP_TRACK_CALS, idx));
        return KC705_RPC_ST_JOB_STARTED;
    }
    case KC705_OP_RESET:
        r = o->reset(s->radio);
        s->ready = 0;
        s->step = KC705_STEP_NONE;
        s->err_code = 0;
        s->err_step = 0;
        publish_state(s);
        return result(c, r);
    case KC705_OP_USE_CASE_SET: {
        int uidx, pidx;
        char pname[32];
        get_str(c, 0, name);
        get_str(c, 8, pname);
        if (!name[0]) return KC705_RPC_ST_BAD_ARG;
        uidx = find_use_case(s, name);
        if (uidx < 0) return KC705_RPC_ST_NOT_FOUND;
        pidx = find_profile(s, pname[0] ? pname : kc705_use_cases[uidx].profile);
        /* a backend without the recommended profile (the board has only tx491_orx491): keep the current one */
        if (pidx < 0 && !pname[0]) pidx = find_profile(s, "");
        if (pidx < 0) return KC705_RPC_ST_NOT_FOUND;
        s->use_case = (uint32_t)uidx;
        s->init_cal_mask = kc705_use_cases[uidx].init_cals;
        s->track_mask = kc705_use_cases[uidx].track_cals;
        if (!s->ready) {
            /* applied by the next INIT, which then uses this profile by default */
            s->profile = pidx;
            put(c, start_job(s, KC705_JOBKIND_NOP, 0, 0, pidx));
            s->job.state = KC705_JOB_DONE;
            return KC705_RPC_ST_JOB_STARTED;
        }
        put(c, start_job(s, KC705_JOBKIND_SEQUENCE, KC705_STEP_TALISE_INIT, KC705_STEP_TRACK_CALS, pidx));
        return KC705_RPC_ST_JOB_STARTED;
    }
    case KC705_OP_ORX_SELECT:
        if (!need_args(c, 1) || c->a[0] > KC705_ORX2) return KC705_RPC_ST_BAD_ARG;
        if (!use_case(s)->cfg.orx_enable) return KC705_RPC_ST_NOT_SUPPORTED;
        if (!s->ready || c->a[0] == s->orx_input) {
            /* radio not up (applied at the next INIT) or nothing to change: a job that is already done */
            s->orx_input = c->a[0];
            put(c, start_job(s, KC705_JOBKIND_ORX_SELECT, 0, 0, s->profile));
            s->job.state = KC705_JOB_DONE;
            return KC705_RPC_ST_JOB_STARTED;
        }
        if (orx_live_switch(s)) {
            start_job(s, KC705_JOBKIND_ORX_SELECT, 0, 0, s->profile);
            s->job.args[0] = c->a[0];
            put(c, s->job.id);
            return KC705_RPC_ST_JOB_STARTED;
        }
        /* wide ORx profile: the input is fixed at init, so re-run steps 2-8 with the new input */
        s->orx_input = c->a[0];
        put(c, start_job(s, KC705_JOBKIND_SEQUENCE, KC705_STEP_TALISE_INIT, KC705_STEP_TRACK_CALS, s->profile));
        return KC705_RPC_ST_JOB_STARTED;
    case KC705_OP_CAL_INIT_MASK_SET:
        /* used by the next INIT / PROFILE_LOAD; a USE_CASE_SET loads the use case's mask again */
        if (!need_args(c, 1)) return KC705_RPC_ST_BAD_ARG;
        s->init_cal_mask = c->a[0] == KC705_INIT_CALS_DEFAULT_REQ ? use_case(s)->init_cals : c->a[0];
        put(c, s->init_cal_mask);
        return KC705_RPC_ST_OK;
    case KC705_OP_CAL_INIT_MASK_GET: put(c, s->init_cal_mask); return KC705_RPC_ST_OK;
    case KC705_OP_PROFILE_STORE: return KC705_RPC_ST_NOT_SUPPORTED;
    case KC705_OP_CLK_SELECT:
        if (!need_args(c, 1)) return KC705_RPC_ST_BAD_ARG;
        return result(c, o->clk_select(s->radio, c->a[0]));
    case KC705_OP_GPIO_SET:
        if (!need_args(c, 2)) return KC705_RPC_ST_BAD_ARG;
        return result(c, o->gpio_set(s->radio, c->a[0], c->a[1]));
    case KC705_OP_TDD_PINS:
        if (!need_args(c, 2)) return KC705_RPC_ST_BAD_ARG;
        return result(c, o->tdd_pins(s->radio, c->a[0], c->a[1]));
    default: break;
    }

    /* everything below needs a radio that is up */
    if (!s->ready) {
        switch (op) {
        case KC705_OP_SET_LO:
        case KC705_OP_GET_LO:
        case KC705_OP_LO_LOCKED:
        case KC705_OP_SET_TX_ATTEN:
        case KC705_OP_GET_TX_ATTEN:
        case KC705_OP_SET_ORX_GAIN:
        case KC705_OP_GET_ORX_GAIN:
        case KC705_OP_LOAD_GAIN_TABLE:
        case KC705_OP_CAL_RUN:
        case KC705_OP_CAL_STATUS:
        case KC705_OP_TRACK_CAL_ENABLE:
        case KC705_OP_TRACK_CAL_GET:
        case KC705_OP_TRACK_CAL_STATUS:
        case KC705_OP_TRACK_CAL_RUN_WINDOW:
        case KC705_OP_JESD_STATUS:
        case KC705_OP_JESD_PRBS:
        case KC705_OP_JESD_PRBS_RESULT:
        case KC705_OP_JESD_RELINK:
        case KC705_OP_XCVR_EYESCAN: return KC705_RPC_ST_NOT_READY;
        default: return KC705_RPC_ST_BAD_OPCODE;
        }
    }

    switch (op) {
    case KC705_OP_SET_LO: {
        uint64_t hz;
        if (!need_args(c, 3)) return KC705_RPC_ST_BAD_ARG;
        hz = (uint64_t)c->a[1] | ((uint64_t)c->a[2] << 32);
        /* the AUX PLL is the ORx LO only in use cases that put the ORx on it; otherwise the ARM owns it */
        if (c->a[0] == KC705_LO_AUX_LO && !(use_case(s)->cfg.orx_enable && use_case(s)->cfg.orx_lo == KC705_LO_AUX_LO))
            return KC705_RPC_ST_NOT_SUPPORTED;
        r = o->set_lo(s->radio, c->a[0], hz);
        if (!r && c->a[0] == KC705_LO_RF_PLL) s->lo_hz = hz;
        if (!r && c->a[0] == KC705_LO_AUX_LO) s->aux_lo_hz = hz;
        return result(c, r);
    }
    case KC705_OP_GET_LO: {
        uint64_t hz = 0;
        if (!need_args(c, 1)) return KC705_RPC_ST_BAD_ARG;
        r = o->get_lo(s->radio, c->a[0], &hz);
        if (!r) put64(c, hz);
        return result(c, r);
    }
    case KC705_OP_LO_LOCKED: put(c, o->lo_locked(s->radio)); return KC705_RPC_ST_OK;
    case KC705_OP_SET_TX_ATTEN:
        if (!need_args(c, 2)) return KC705_RPC_ST_BAD_ARG;
        if (c->a[0] < 2 && !(use_case(s)->cfg.tx_mask & (1u << c->a[0]))) return KC705_RPC_ST_NOT_SUPPORTED;
        return result(c, o->set_tx_atten(s->radio, c->a[0], c->a[1]));
    case KC705_OP_GET_TX_ATTEN: {
        uint32_t v = 0;
        if (!need_args(c, 1)) return KC705_RPC_ST_BAD_ARG;
        r = o->get_tx_atten(s->radio, c->a[0], &v);
        if (!r) put(c, v);
        return result(c, r);
    }
    case KC705_OP_SET_ORX_GAIN:
        if (!need_args(c, 2)) return KC705_RPC_ST_BAD_ARG;
        if (!use_case(s)->cfg.orx_enable) return KC705_RPC_ST_NOT_SUPPORTED;
        return result(c, o->set_orx_gain(s->radio, c->a[0], c->a[1]));
    case KC705_OP_GET_ORX_GAIN: {
        uint32_t idx = 0;
        int32_t mdb = 0;
        if (!need_args(c, 1)) return KC705_RPC_ST_BAD_ARG;
        r = o->get_orx_gain(s->radio, c->a[0], &idx, &mdb);
        if (!r) {
            put(c, idx);
            put(c, (uint32_t)mdb);
        }
        return result(c, r);
    }
    case KC705_OP_LOAD_GAIN_TABLE:
        get_str(c, 0, name);
        return result(c, o->load_gain_table(s->radio, name));
    case KC705_OP_CAL_RUN:
        if (!need_args(c, 1)) return KC705_RPC_ST_BAD_ARG;
        start_job(s, KC705_JOBKIND_CAL, 0, 0, s->profile);
        s->job.args[0] = c->a[0];
        put(c, s->job.id);
        return KC705_RPC_ST_JOB_STARTED;
    case KC705_OP_CAL_STATUS: {
        uint32_t d = 0, e = 0;
        r = o->cal_status(s->radio, &d, &e);
        if (!r) {
            put(c, d);
            put(c, e);
        }
        return result(c, r);
    }
    case KC705_OP_TRACK_CAL_ENABLE:
        if (!need_args(c, 1)) return KC705_RPC_ST_BAD_ARG;
        r = o->track_cals(s->radio, c->a[0]);
        if (!r) {
            s->track_mask = c->a[0];
            put(c, s->track_mask);
        }
        return result(c, r);
    case KC705_OP_TRACK_CAL_GET: put(c, s->track_mask); return KC705_RPC_ST_OK;
    case KC705_OP_TRACK_CAL_STATUS: {
        uint32_t v[6] = {0};
        unsigned i;
        if (!need_args(c, 1)) return KC705_RPC_ST_BAD_ARG;
        r = o->track_cal_status(s->radio, c->a[0], v);
        if (!r)
            for (i = 0; i < 6; i++) put(c, v[i]);
        return result(c, r);
    }
    case KC705_OP_TRACK_CAL_RUN_WINDOW:
        if (!need_args(c, 1) || !c->a[0] || c->a[0] > 60000u) return KC705_RPC_ST_BAD_ARG;
        if (!use_case(s)->cfg.orx_enable) return KC705_RPC_ST_NOT_SUPPORTED;
        start_job(s, KC705_JOBKIND_TRACK_WINDOW, 0, 0, s->profile);
        s->job.args[0] = c->a[0];
        put(c, s->job.id);
        return KC705_RPC_ST_JOB_STARTED;
    case KC705_OP_JESD_STATUS: {
        uint32_t js[5] = {0};
        unsigned i;
        r = o->jesd_status(s->radio, js);
        if (!r)
            for (i = 0; i < 5; i++) put(c, js[i]);
        return result(c, r);
    }
    case KC705_OP_JESD_PRBS:
        if (!need_args(c, 3)) return KC705_RPC_ST_BAD_ARG;
        if (c->a[0] > 1 || (c->a[1] != 7 && c->a[1] != 15 && c->a[1] != 31)) return KC705_RPC_ST_BAD_ARG;
        start_job(s, KC705_JOBKIND_PRBS, 0, 0, s->profile);
        memcpy(s->job.args, c->a, 3 * sizeof(uint32_t));
        put(c, s->job.id);
        return KC705_RPC_ST_JOB_STARTED;
    case KC705_OP_JESD_PRBS_RESULT: {
        unsigned i;
        for (i = 0; i < 4; i++) put(c, s->prbs_errs[i]);
        return KC705_RPC_ST_OK;
    }
    case KC705_OP_JESD_RELINK:
        put(c, start_job(s, KC705_JOBKIND_SEQUENCE, KC705_STEP_JESD_LINK, KC705_STEP_LINK_CHECK, s->profile));
        return KC705_RPC_ST_JOB_STARTED;
    case KC705_OP_XCVR_EYESCAN:
        if (!need_args(c, 2)) return KC705_RPC_ST_BAD_ARG;
        start_job(s, KC705_JOBKIND_EYESCAN, 0, 0, s->profile);
        s->job.args[0] = c->a[0];
        s->job.args[1] = c->a[1];
        put(c, s->job.id);
        return KC705_RPC_ST_JOB_STARTED;
    default: return KC705_RPC_ST_BAD_OPCODE;
    }
}

void kc705_rpc_handle(kc705_rpc_server_t *s, const uint32_t *req, uint32_t req_words, uint32_t *resp, uint32_t *resp_words)
{
    call_t c;
    uint32_t nargs = req_words >= 2 ? req[1] : 0;
    uint16_t seq = kc705_rpc_hdr_seq(req_words ? req[0] : 0);
    uint16_t op = kc705_rpc_hdr_code(req_words ? req[0] : 0);
    uint32_t st;

    if (nargs > req_words - (req_words >= 2 ? 2 : req_words)) nargs = req_words >= 2 ? req_words - 2 : 0;
    c.a = req + 2;
    c.n = nargs;
    c.r = resp + 2;
    c.nr = 0;
    st = req_words < 2 ? KC705_RPC_ST_BAD_ARG : dispatch(s, op, &c);
    resp[0] = kc705_rpc_hdr(seq, (uint16_t)st);
    resp[1] = c.nr;
    *resp_words = 2 + c.nr;
}

void kc705_rpc_heartbeat(kc705_rpc_server_t *s)
{
    s->heartbeat = (s->heartbeat | 0x3FFu) + 1u;
    WR(s, KC705_SYS_FW_HEARTBEAT, s->heartbeat >> 10);
}

int kc705_rpc_service(kc705_rpc_server_t *s)
{
    uint32_t db = RD(s, KC705_MBOX_DOORBELL);
    s->heartbeat++;
    if ((s->heartbeat & 0x3FF) == 0) WR(s, KC705_SYS_FW_HEARTBEAT, s->heartbeat >> 10);

    if (db & KC705_MBOX_DOORBELL_GO_MASK) {
        uint32_t *req = s->req, *resp = s->resp;
        uint16_t seq = (uint16_t)(db & KC705_MBOX_DOORBELL_SEQ_MASK);
        uint32_t n, i, nresp = 0;

        /* acknowledge pick-up: clear GO and DONE */
        WR(s, KC705_MBOX_DOORBELL, seq);
        WR(s, KC705_MBOX_RESP_STATUS, 0);

        req[0] = RD(s, KC705_MBOX_REQ_WORD(0));
        req[1] = RD(s, KC705_MBOX_REQ_WORD(1));
        n = req[1];
        if (n > KC705_RPC_MAX_ARGS) n = KC705_RPC_MAX_ARGS;
        for (i = 0; i < n; i++) req[2 + i] = RD(s, KC705_MBOX_REQ_WORD(2 + i));
        req[1] = n;
        /* the seq in the doorbell is authoritative */
        req[0] = kc705_rpc_hdr(seq, kc705_rpc_hdr_code(req[0]));

        s->depth++;
        kc705_rpc_handle(s, req, 2 + n, resp, &nresp);
        s->depth--;
        for (i = 0; i < nresp; i++) WR(s, KC705_MBOX_RESP_WORD(i), resp[i]);
        WR(s, KC705_MBOX_RESP_STATUS, KC705_MBOX_RESP_STATUS_DONE_MASK | seq);
        s->last_seq = seq;
        s->have_seq = 1;
        return 1;
    }
    return 0;
}

int kc705_rpc_poll(kc705_rpc_server_t *s)
{
    if (s->in_step) return kc705_rpc_service(s); /* called from inside a step: never nest jobs */
    if (kc705_rpc_service(s)) return 1;
    if (job_running(s)) {
        job_advance(s);
        return 1;
    }
    return 0;
}
