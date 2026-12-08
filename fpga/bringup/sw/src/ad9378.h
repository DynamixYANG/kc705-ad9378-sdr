/*
 * AD9378 (Talise family) bring-up checks over SPI. Register addresses and the SPI verification
 * sequence follow the Talise API v3.6 shipped in ADI no-OS 2023_R2
 * (drivers/rf-transceiver/talise/api: TALISE_setSpiSettings, TALISE_verifySpiReadWrite,
 * TALISE_getProductId, TALISE_getDeviceRev, talise_gpio.c). The Talise API itself is not linked.
 */
#ifndef BRINGUP_AD9378_H
#define BRINGUP_AD9378_H

#include <stdint.h>

struct ad9378_id {
	uint8_t product_id;   /* 0x004: 1 = AD9379, 2 = AD9378-1 (Rx only), 3 = AD9378-2 (Tx/ORx) */
	uint8_t silicon_rev;  /* 0x005: [7:4] major, [3:0] minor; API needs >= 0xB1 */
	uint8_t vendor_id[2]; /* 0x00C/0x00D: 0x56 0x04 */
};

void ad9378_reset(void);
/* configure 4-wire SPI and run the Talise SPI read/write verification; returns the number of
 * failed checks (0 = SPI fully working). Prints each step. */
int ad9378_spi_verify(struct ad9378_id *id);
const char *ad9378_product_name(uint8_t product_id);
/* GPIO_0..18 wiring test in SPI bit-bang mode, both directions. Returns mismatching bit mask
 * (bits 0..18 = GPIO_n), or -1 on SPI error. */
int32_t ad9378_gpio_loop_test(void);

int ad9378_write(uint16_t addr, uint8_t val);
int ad9378_read(uint16_t addr, uint8_t *val);

#endif
