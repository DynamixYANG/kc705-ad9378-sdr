/* kc705-cfgd radio backend interface.
 *
 * The RPC server (rpc_server.c) is portable C with no Talise dependency. It drives the radio through
 * this table of operations. Backends:
 *   radio_sim.c     software model, used by host tests and kc705-sim
 *   radio_talise.c  real AD9378-2 via the ADI Talise API on MicroBlaze (to be written, see README)
 *
 * AD9378-2: 2 Tx + 2 ORx inputs, but only one ORx path runs at a time (Talise User Guide v4.11,
 * System Overview p.7, Observation Receiver p.262). Above 200 MHz ORx bandwidth (IQ rate > 245.76 MSPS)
 * the ORx input cannot be switched after init (p.222), so the input is an argument of talise_init.
 *
 * Return convention for every int-returning op:
 *   0      success
 *   > 0    hardware / Talise error code (reported as RPC status HW_ERROR with this code)
 *   < 0    negated KC705_RPC_ST_* status (e.g. -KC705_RPC_ST_BAD_ARG)
 */
#ifndef KC705_RADIO_H
#define KC705_RADIO_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Talise init calibration mask bits (Talise User Guide v4.11 Table 70). */
#define KC705_TAL_TX_BB_FILTER 0x00000001u
#define KC705_TAL_ADC_TUNER 0x00000002u
#define KC705_TAL_TIA_3DB_CORNER 0x00000004u
#define KC705_TAL_DC_OFFSET 0x00000008u
#define KC705_TAL_TX_ATTENUATION_DELAY 0x00000010u
#define KC705_TAL_FLASH_CAL 0x00000040u
#define KC705_TAL_PATH_DELAY 0x00000080u
#define KC705_TAL_TX_LO_LEAKAGE_INTERNAL 0x00000100u
#define KC705_TAL_TX_LO_LEAKAGE_EXTERNAL 0x00000200u /* needs PA on + external loopback, run per Tx (Table 79) */
#define KC705_TAL_TX_QEC_INIT 0x00000400u
#define KC705_TAL_LOOPBACK_RX_LO_DELAY 0x00000800u
#define KC705_TAL_LOOPBACK_RX_RX_QEC_INIT 0x00001000u
#define KC705_TAL_ORX_LO_DELAY 0x00010000u
#define KC705_TAL_ORX_QEC_INIT 0x00020000u
#define KC705_TAL_TX_DAC 0x00040000u
#define KC705_TAL_ADC_STITCHING 0x00080000u

/* Default init cals for the AD9378-2 (PAs off, ORx inputs terminated, user guide Table 79 step 2).
 * Left out: TX_LO_LEAKAGE_EXTERNAL (needs the PA loopback, run separately per Tx with
 * TALISE_setTxToOrxMapping), ORX_LO_DELAY and RX_LO_DELAY ("should not be used", Table 70), and the
 * Rx-only RX_GAIN_DELAY / RX_QEC_INIT / RX_PHASE_CORRECTION. Cross-check with the Talise GUI init script
 * for the chosen profile before relying on TIA_3DB_CORNER / DC_OFFSET on an ORx-only part. */
#define KC705_DEFAULT_INIT_CALS                                                                              \
    (KC705_TAL_TX_BB_FILTER | KC705_TAL_ADC_TUNER | KC705_TAL_TIA_3DB_CORNER | KC705_TAL_DC_OFFSET |         \
     KC705_TAL_TX_ATTENUATION_DELAY | KC705_TAL_FLASH_CAL | KC705_TAL_PATH_DELAY |                           \
     KC705_TAL_TX_LO_LEAKAGE_INTERNAL | KC705_TAL_TX_QEC_INIT | KC705_TAL_LOOPBACK_RX_LO_DELAY |             \
     KC705_TAL_LOOPBACK_RX_RX_QEC_INIT | KC705_TAL_ORX_QEC_INIT | KC705_TAL_TX_DAC | KC705_TAL_ADC_STITCHING)

/* Tracking cals: ORx1/2 QEC, Tx1/2 LOL, Tx1/2 QEC (taliseTrackingCalibrations_t). Tx tracking cals only
 * run while the ORx enable is low (user guide p.113): a continuously enabled ORx stops them. */
#define KC705_TRACK_ORX1_QEC 0x04u
#define KC705_TRACK_ORX2_QEC 0x08u
#define KC705_TRACK_TX1_LOL 0x10u
#define KC705_TRACK_TX2_LOL 0x20u
#define KC705_TRACK_TX1_QEC 0x40u
#define KC705_TRACK_TX2_QEC 0x80u
#define KC705_DEFAULT_TRACK_CALS 0xFCu
#define KC705_TRACK_ALL 0xFCu
/* CAL_INIT_MASK_SET value that restores the use case / built-in default */
#define KC705_INIT_CALS_DEFAULT_REQ 0xFFFFFFFFu

typedef struct {
    char name[32];
    uint32_t sample_rate_hz;
    uint32_t tx_bw_hz;
    uint32_t orx_bw_hz;
    uint32_t lane_rate_khz; /* Tx (L=4 M=4) and ORx (L=2 M=2) links: both 20 x sample rate */
} kc705_profile_t;

/* ORx input of the single ORx path */
#define KC705_ORX1 0u
#define KC705_ORX2 1u
/* ORx input can be changed while the radio runs only up to 200 MHz ORx bandwidth (user guide p.222) */
#define KC705_ORX_LIVE_SWITCH_MAX_BW_HZ 200000000u

/* Channel / LO setup applied at TALISE_INIT (from the active use case and ORx input).
 * radio_talise.c maps it onto the init structure: tx.txChannels, obsRx.obsRxChannelsEnable,
 * obsRx.obsRxLoSource (TAL_OBSLO_RF_PLL / TAL_OBSLO_AUX_PLL, user guide p.263 Table 121). */
typedef struct {
    uint32_t tx_mask;    /* bit0 Tx1, bit1 Tx2 */
    uint32_t orx_enable; /* 0 = ORx path off (no Tx tracking cals possible) */
    uint32_t orx_input;  /* KC705_ORX1 / KC705_ORX2 */
    uint32_t orx_lo;     /* KC705_LO_RF_PLL (shares the Tx LO) or KC705_LO_AUX_LO (own LO) */
} kc705_radio_cfg_t;

/* Use case presets (USE_CASE_SET). Table and the reasoning behind each entry: use_case.c. */
typedef struct {
    const char *name;
    const char *desc;
    const char *profile; /* recommended profile */
    kc705_radio_cfg_t cfg; /* orx_input is ignored: the current ORX_SELECT choice is kept */
    uint32_t init_cals;
    uint32_t track_cals;
} kc705_use_case_t;

extern const kc705_use_case_t kc705_use_cases[];
extern const unsigned kc705_use_case_count;
#define KC705_DEFAULT_USE_CASE 0u

typedef struct {
    uint32_t tx_atten_min_mdb, tx_atten_max_mdb, tx_atten_step_mdb;
    uint32_t orx_index_min, orx_index_max;
    int32_t orx_gain_min_mdb, orx_gain_max_mdb;
    uint64_t lo_min_hz, lo_max_hz;
} kc705_ranges_t;

typedef struct kc705_radio_ops {
    /* bring-up steps, called in order by the INIT / PROFILE_LOAD jobs */
    int (*clocks_init)(void *ctx);
    /* reset, TALISE_initialize, CLKPLL lock, multi-chip sync (SYSREF pulses), CLKPLL lock again.
     * cfg->orx_input selects the ORx input for the whole session when the profile cannot switch live */
    int (*talise_init)(void *ctx, const kc705_profile_t *profile, const kc705_radio_cfg_t *cfg);
    int (*arm_load)(void *ctx);
    int (*rf_pll)(void *ctx, uint64_t hz); /* incl. optional RF PLL phase-sync sequence after lock */
    int (*init_cals)(void *ctx, uint32_t mask);
    int (*jesd_link)(void *ctx);
    int (*link_check)(void *ctx);
    int (*track_cals)(void *ctx, uint32_t mask);
    int (*reset)(void *ctx);

    int (*set_lo)(void *ctx, uint32_t which, uint64_t hz);
    int (*get_lo)(void *ctx, uint32_t which, uint64_t *hz);
    uint32_t (*lo_locked)(void *ctx);

    int (*set_tx_atten)(void *ctx, uint32_t chan, uint32_t mdb);
    int (*get_tx_atten)(void *ctx, uint32_t chan, uint32_t *mdb);
    /* switch the running ORx path to another input (only when the profile allows it) */
    int (*orx_select)(void *ctx, uint32_t orx_input);
    /* chan = ORx input (KC705_ORX1 / KC705_ORX2) */
    int (*set_orx_gain)(void *ctx, uint32_t chan, uint32_t index);
    int (*get_orx_gain)(void *ctx, uint32_t chan, uint32_t *index, int32_t *mdb);
    int (*load_gain_table)(void *ctx, const char *name);
    void (*get_ranges)(void *ctx, kc705_ranges_t *r);

    int (*cal_status)(void *ctx, uint32_t *done_mask, uint32_t *err_mask);
    int (*jesd_status)(void *ctx, uint32_t out[5]);
    int (*jesd_prbs)(void *ctx, uint32_t dir, uint32_t order, uint32_t duration_ms, uint32_t errs[4]);
    int (*xcvr_eyescan)(void *ctx, uint32_t dir, uint32_t lane);

    int (*temperature)(void *ctx, int32_t *mdegc);
    int (*gpio_set)(void *ctx, uint32_t mask, uint32_t value);
    int (*tdd_pins)(void *ctx, uint32_t pa_mask, uint32_t lna_mask);
    int (*clk_status)(void *ctx, uint32_t *source, uint32_t *locked_mask);
    int (*clk_select)(void *ctx, uint32_t source);

    unsigned (*profile_count)(void *ctx);
    const kc705_profile_t *(*profile_get)(void *ctx, unsigned index);

    void (*version)(void *ctx, uint32_t *api, uint32_t *arm, uint32_t *stream);

    /* one tracking cal (single KC705_TRACK_* bit): out = error_code, percent_complete, metric, iter_count,
     * update_count, pending_mask (TALISE_getTxQecStatus / getTxLolStatus / getOrxQecStatus,
     * TALISE_getPendingTrackingCals). Real backend: firmware/jesd-bringup cal_status() shows the mapping. */
    int (*track_cal_status)(void *ctx, uint32_t cal, uint32_t out[6]);
    /* drop the ORx enable for ms so Tx QEC / Tx LOL tracking can run (user guide p.113), then restore it */
    int (*track_window)(void *ctx, uint32_t ms);
} kc705_radio_ops_t;

#ifdef __cplusplus
}
#endif

#endif /* KC705_RADIO_H */
