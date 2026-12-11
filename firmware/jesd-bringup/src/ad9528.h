/*
 * Minimal AD9528 bring-up driver. The register sequence follows ADI no-OS (2023_R2)
 * drivers/frequency/ad9528/ad9528.c ad9528_setup() with the ADRV9009-W/PCBZ settings from
 * projects/adrv9009/src/app/app_clocking.c: 122.88 MHz VCXO, PLL2 VCO 3686.4 MHz, M1 = 3
 * (1228.8 MHz channel source), OUT13 = AD9378 DEV_CLK, OUT1 = FPGA_REF_CLK,
 * OUT12 = AD9378 SYSREF, OUT3 = FPGA SYSREF.
 */
#ifndef BRINGUP_AD9528_H
#define BRINGUP_AD9528_H

#include <stdint.h>

#define AD9528_VCXO_HZ        122880000u
#define AD9528_CHAN_SRC_HZ    1228800000u   /* VCO / M1 */
#define AD9528_SYSREF_SRC_HZ  61440000u     /* VCO / (2 * N) */

/* AD9528 READBACK (0x508/0x509) bits */
#define AD9528_RB_PLL1_LOCKED   (1u << 0)
#define AD9528_RB_PLL2_LOCKED   (1u << 1)
#define AD9528_RB_REFA_OK       (1u << 2)
#define AD9528_RB_REFB_OK       (1u << 3)
#define AD9528_RB_VCXO_OK       (1u << 5)
#define AD9528_RB_PLL1_OK       (1u << 6)
#define AD9528_RB_PLL2_OK       (1u << 7)
#define AD9528_RB_CALIBRATING   (1u << 8)

struct ad9528_cfg {
	uint32_t dev_clk_hz;   /* AD9378 device clock and FPGA ref clock, 1228.8 MHz / (1..256) */
	uint32_t sysref_hz;    /* 61.44 MHz / K */
};

/* hard reset (RESETB pin), soft reset, read chip ID; 0 if the ID matches */
int ad9528_reset_and_id(uint32_t *chip_id);
/* program PLL1/PLL2/outputs, calibrate VCO, start continuous SYSREF; 0 if PLL2 locks */
int ad9528_setup(const struct ad9528_cfg *cfg);
int ad9528_readback(uint32_t *rb);
void ad9528_print_status(void);
/* SYSREF: continuous (SPI request) or N-shot of 'pulses' (1,2,4,6,8) triggered by SYSREF_REQ pin */
int ad9528_sysref_continuous(void);
int ad9528_sysref_nshot_pin(unsigned pulses);
uint32_t ad9528_dev_clk_hz(void);
uint32_t ad9528_sysref_hz(void);

int ad9528_write(uint16_t addr, uint8_t val);
int ad9528_read(uint16_t addr, uint8_t *val);

#endif

/* stop the SYSREF generator */
int ad9528_sysref_stop(void);
