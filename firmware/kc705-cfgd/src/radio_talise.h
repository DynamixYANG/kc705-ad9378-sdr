/* kc705-cfgd radio backend for the real AD9378-2 (ADI Talise API, MicroBlaze only).
 *
 * The platform code (SPI, AD9528, FPGA JESD cores, ADI HAL) is shared with firmware/jesd-bringup,
 * whose bring-up sequence has been verified on the board. This backend wraps that sequence in the
 * kc705_radio_ops_t steps that rpc_server.c drives.
 *
 * Licensing: links the Talise API (ADI AD9378-AD9379 API license). Never build this file into the host
 * tools or any GPL code (see LICENSES.md).
 *
 * Error codes returned as HW_ERROR (> 0):
 *   1 .. 0xFF   Talise API recovery action (TALACT_*) of the failing call
 *   0x101 AD9528 chip ID / PLL2 lock     0x102 axi_clkgen MMCM not locked
 *   0x103 transceiver reset not done     0x104 FPGA JESD core setup
 *   0x105 Talise CLKPLL not locked       0x106 RF / AUX PLL not locked
 *   0x107 init calibrations timed out    0x108 Tx link (deframer A) not up after retries
 *   0x109 ORx link (framer B) not in DATA
 */
#ifndef KC705_RADIO_TALISE_H
#define KC705_RADIO_TALISE_H

#include <stdint.h>

#include "radio.h"

#define RT_E_AD9528 0x101
#define RT_E_CLKGEN 0x102
#define RT_E_XCVR 0x103
#define RT_E_JESDCFG 0x104
#define RT_E_CLKPLL 0x105
#define RT_E_PLL 0x106
#define RT_E_CAL_TIMEOUT 0x107
#define RT_E_TXLINK 0x108
#define RT_E_ORXLINK 0x109

typedef struct {
    int clocks_up, talise_up, arm_up, linked, radio_on;
    kc705_radio_cfg_t cfg;
    kc705_profile_t profiles[1];
    unsigned num_profiles;
    uint16_t tx_atten_mdb[2];
    uint8_t orx_gain[2];
    uint64_t lo_hz[2];
    uint32_t init_cals_req; /* mask of the last init cal run */
    uint32_t init_cals_err; /* cals of that run that did not complete */
    uint32_t track_mask;    /* tracking cals enabled in the device */
    uint32_t api_version, arm_version;
    uint32_t tx_link_retries; /* retries the last Tx link start needed */
    uint8_t dc_offset_mask;   /* ORx digital DC offset enable, see kc705_radio_talise_set_dc_offset */
    /* called about every millisecond while a step waits (init cals, PLL lock, link retries, ARM load), so
     * main.c can answer JOB_STATUS / STATUS during long jobs */
    void (*idle)(void *arg);
    void *idle_arg;
} kc705_radio_talise_t;

extern const kc705_radio_ops_t kc705_radio_talise_ops;

void kc705_radio_talise_init(kc705_radio_talise_t *r);

/* console helpers (main.c) */
void kc705_radio_talise_print_status(kc705_radio_talise_t *r);
void kc705_radio_talise_print_cals(kc705_radio_talise_t *r);
/* ORx digital DC offset correction (TALISE_setDigDcOffsetEn mask: 0x04 ORx1, 0x08 ORx2); applied now if the
 * ARM is up and at every TRACK_CALS step. Returns 0 or a HW_ERROR code. */
int kc705_radio_talise_set_dc_offset(kc705_radio_talise_t *r, uint8_t mask);

#endif
