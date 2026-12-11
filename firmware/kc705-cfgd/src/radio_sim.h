/* Software model of the AD9378-2 + clocks behind the radio ops. Used by host tests and kc705-sim. */
#ifndef KC705_RADIO_SIM_H
#define KC705_RADIO_SIM_H

#include "radio.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KC705_SIM_MAX_PROFILES 8

typedef struct {
    kc705_profile_t profiles[KC705_SIM_MAX_PROFILES];
    unsigned num_profiles;
    int profile;                /* active, -1 none */
    int clocks_up, talise_up, arm_up, linked;
    uint64_t lo_hz[2];          /* RF PLL, AUX LO */
    uint32_t lo_locked;
    uint32_t tx_atten_mdb[2];
    uint32_t orx_index[2];      /* per ORx input */
    uint32_t orx_input;         /* KC705_ORX1 / KC705_ORX2: input of the single ORx path */
    kc705_radio_cfg_t cfg;      /* channel / ORx LO setup from the last talise_init */
    uint32_t cal_done, cal_err, track_mask;
    uint32_t track_iter[8];     /* per tracking cal bit: iterations run (advanced by track_window) */
    uint32_t track_windows;     /* number of ORx-off windows given */
    uint32_t gpio, pa_mask, lna_mask;
    uint32_t clk_source;
    int32_t temp_mdegc;
    char gain_table[32];

    /* fault injection for tests */
    uint32_t fail_step;         /* KC705_STEP_* that fails, 0 none */
    int fail_code;              /* returned by the failing op (Talise-like positive code) */
    uint32_t prbs_errs;         /* errors reported by every lane in PRBS tests */
} kc705_radio_sim_t;

extern const kc705_radio_ops_t kc705_radio_sim_ops;

void kc705_radio_sim_init(kc705_radio_sim_t *r);

/* ORx gain in milli-dB for an index (0.5 dB/step below index_max). */
int32_t kc705_radio_sim_orx_gain_mdb(uint32_t index);

#ifdef __cplusplus
}
#endif

#endif
