#ifndef JESD_FPGA_H
#define JESD_FPGA_H
#include <stdint.h>

struct jesd_link_cfg {
	unsigned lanes, F, K, M, N, NP, CS, HD, subclass, scramble;
};

int clkgen_enable(void);                         /* 0 if the device-clock MMCM locks */
int xcvr_reset(uint32_t base, const char *name); /* 0 if the transceivers report ready */
int jesd_tx_setup(const struct jesd_link_cfg *c);
int jesd_rx_setup(uint32_t base, const struct jesd_link_cfg *c);
void jesd_enable(uint32_t base, int on);
uint32_t jesd_link_state(uint32_t base);         /* LINK_STATUS register */
void jesd_tx_print(void);
void jesd_rx_print(uint32_t base, const char *name);
uint32_t jesd_clk_khz(uint32_t base, int device);  /* measured link (0) / device (1) clock */
void tpl_enable(void);
#endif
