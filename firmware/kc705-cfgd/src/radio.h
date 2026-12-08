/* kc705-cfgd radio backend interface.
 *
 * The RPC server (rpc_server.c) is portable C with no Talise dependency. It drives the radio through
 * this table of operations. Backends:
 *   radio_sim.c     software model, used by host tests and kc705-sim
 *   radio_talise.c  real AD9378 via the ADI Talise API on MicroBlaze (to be written, see README)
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

/* Talise calibration bits used by the default masks (values from talise_cals_types.h, API 3.6.2.1). */
#define KC705_TAL_TX_BB_FILTER 0x00000001u
#define KC705_TAL_ADC_TUNER 0x00000002u
#define KC705_TAL_TIA_3DB_CORNER 0x00000004u
#define KC705_TAL_DC_OFFSET 0x00000008u
#define KC705_TAL_TX_ATTENUATION_DELAY 0x00000010u
#define KC705_TAL_FLASH_CAL 0x00000040u
#define KC705_TAL_PATH_DELAY 0x00000080u
#define KC705_TAL_TX_LO_LEAKAGE_INTERNAL 0x00000100u
#define KC705_TAL_TX_QEC_INIT 0x00000400u
#define KC705_TAL_LOOPBACK_RX_LO_DELAY 0x00000800u
#define KC705_TAL_LOOPBACK_RX_RX_QEC_INIT 0x00001000u
#define KC705_TAL_ORX_LO_DELAY 0x00010000u
#define KC705_TAL_ORX_QEC_INIT 0x00020000u
#define KC705_TAL_TX_DAC 0x00040000u
#define KC705_TAL_ADC_STITCHING 0x00080000u

/* Init cals relevant to a no-Rx part (Tx + ORx + loopback only). Confirm against the Talise user guide. */
#define KC705_DEFAULT_INIT_CALS                                                                              \
    (KC705_TAL_TX_BB_FILTER | KC705_TAL_ADC_TUNER | KC705_TAL_TIA_3DB_CORNER | KC705_TAL_DC_OFFSET |         \
     KC705_TAL_TX_ATTENUATION_DELAY | KC705_TAL_FLASH_CAL | KC705_TAL_PATH_DELAY |                           \
     KC705_TAL_TX_LO_LEAKAGE_INTERNAL | KC705_TAL_TX_QEC_INIT | KC705_TAL_LOOPBACK_RX_LO_DELAY |             \
     KC705_TAL_LOOPBACK_RX_RX_QEC_INIT | KC705_TAL_ORX_LO_DELAY | KC705_TAL_ORX_QEC_INIT | KC705_TAL_TX_DAC | \
     KC705_TAL_ADC_STITCHING)

/* Tracking cals: ORx1/2 QEC, Tx1/2 LOL, Tx1/2 QEC (taliseTrackingCalibrations_t). */
#define KC705_TRACK_ORX1_QEC 0x04u
#define KC705_TRACK_ORX2_QEC 0x08u
#define KC705_TRACK_TX1_LOL 0x10u
#define KC705_TRACK_TX2_LOL 0x20u
#define KC705_TRACK_TX1_QEC 0x40u
#define KC705_TRACK_TX2_QEC 0x80u
#define KC705_DEFAULT_TRACK_CALS 0xFCu

typedef struct {
    char name[32];
    uint32_t sample_rate_hz;
    uint32_t tx_bw_hz;
    uint32_t orx_bw_hz;
    uint32_t lane_rate_khz;
} kc705_profile_t;

typedef struct {
    uint32_t tx_atten_min_mdb, tx_atten_max_mdb, tx_atten_step_mdb;
    uint32_t orx_index_min, orx_index_max;
    int32_t orx_gain_min_mdb, orx_gain_max_mdb;
    uint64_t lo_min_hz, lo_max_hz;
} kc705_ranges_t;

typedef struct kc705_radio_ops {
    /* bring-up steps, called in order by the INIT / PROFILE_LOAD jobs */
    int (*clocks_init)(void *ctx);
    int (*talise_init)(void *ctx, const kc705_profile_t *profile);
    int (*arm_load)(void *ctx);
    int (*rf_pll)(void *ctx, uint64_t hz);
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
} kc705_radio_ops_t;

#ifdef __cplusplus
}
#endif

#endif /* KC705_RADIO_H */
