/*
 * FPGA side of the links: ADI axi_clkgen, axi_adxcvr, axi_jesd204_tx/rx and TPL cores (hdl_2023_r2).
 * Register offsets and sequences follow the ADI no-OS drivers (axi_adxcvr.c, axi_jesd204_tx.c,
 * axi_jesd204_rx.c "legacy" paths, clk_axi_clkgen.c).
 */
#include "jesd.h"
#include "board.h"

/* axi_clkgen */
#define CLKGEN_RESETN       0x40
#define CLKGEN_STATUS       0x5C
/* axi_adxcvr */
#define XCVR_RESETN         0x10
#define XCVR_STATUS         0x14
#define XCVR_SYNTH          0x24
/* axi_jesd204 common */
#define J_VERSION           0x000
#define J_MAGIC             0x00C
#define J_NUM_LANES         0x010
#define J_DATA_PATH_WIDTH   0x014
#define J_LINK_DISABLE      0x0C0
#define J_LINK_STATE        0x0C4
#define J_LINK_CLK_RATIO    0x0C8
#define J_DEVICE_CLK_RATIO  0x0CC
#define J_SYSREF_CONF       0x100
#define J_SYSREF_STATUS     0x108
#define J_CONF0             0x210
#define J_CONF4             0x21C
#define J_LINK_STATUS       0x280
#define J_LANE_STATUS(l)    (0x300 + 32 * (l))
#define J_LANE_LATENCY(l)   (0x304 + 32 * (l))
#define J_LANE_ERRORS(l)    (0x308 + 32 * (l))
#define J_ILAS(l, n)        (0x310 + 32 * (l) + 4 * (n))
#define MAGIC_TX  (('2' << 24) | ('0' << 16) | ('4' << 8) | 'T')
#define MAGIC_RX  (('2' << 24) | ('0' << 16) | ('4' << 8) | 'R')

static const char *tx_state[] = { "WAIT", "CGS", "ILAS", "DATA" };
static const char *rx_state[] = { "RESET", "WAIT FOR PHY", "CGS", "DATA" };
static const char *lane_state[] = { "INIT", "CHECK", "DATA", "?" };

int clkgen_enable(void)
{
	int i;
	reg_wr(CLKGEN_BASE + CLKGEN_RESETN, 0);
	delay_us(10);
	reg_wr(CLKGEN_BASE + CLKGEN_RESETN, 0x3);   /* MMCM_RESETN | RESETN */
	for (i = 0; i < 100; i++) {
		if (reg_rd(CLKGEN_BASE + CLKGEN_STATUS) & 1)
			return 0;
		delay_ms(1);
	}
	return -1;
}

int xcvr_reset(uint32_t base, const char *name)
{
	int i, retry;
	uint32_t synth = reg_rd(base + XCVR_SYNTH);
	for (retry = 0; retry < 2; retry++) {
		reg_wr(base + XCVR_RESETN, 0);
		delay_us(2);
		reg_wr(base + XCVR_RESETN, 1);
		for (i = 0; i < 100; i++) {
			delay_ms(1);
			if (reg_rd(base + XCVR_STATUS) & 1) {
				cprintf("    %s: ready (%u lanes, %s, %s)\r\n", name, (unsigned)(synth & 0xFF),
					(synth >> 8 & 1) ? "TX" : "RX", (synth >> 20 & 1) ? "QPLL" : "no QPLL");
				return 0;
			}
		}
	}
	cprintf("    %s: NOT ready, status 0x%08x\r\n", name, (unsigned)reg_rd(base + XCVR_STATUS));
	return -1;
}

static uint32_t beats_per_mf(uint32_t base, unsigned opmf)
{
	uint32_t w = reg_rd(base + J_DATA_PATH_WIDTH);
	uint32_t tpl = (w >> 8) & 0xFF;
	if (!tpl)
		tpl = 1u << (w & 0xFF);
	return opmf / tpl - 1;
}

static void ilas_lane(const struct jesd_link_cfg *c, unsigned lane)
{
	uint32_t v[4], chk;
	v[0] = 0;   /* DID 0, BID 0 */
	v[1] = lane | ((c->lanes - 1) << 8) | (c->scramble << 15) | ((c->F - 1) << 16) | ((c->K - 1) << 24);
	v[2] = (c->M - 1) | ((c->N - 1) << 8) | (c->CS << 14) | ((c->NP - 1) << 16) | (c->subclass << 21) |
	       (0u << 24) /* S-1 */ | (1u << 29) /* JESD204B */;
	chk = lane + (c->lanes - 1) + c->scramble + (c->F - 1) + (c->K - 1) + (c->M - 1) + c->CS +
	      (c->N - 1) + (c->NP - 1) + c->subclass + 0 + 1 + c->HD;
	v[3] = (c->HD << 7) | ((chk & 0xFF) << 24);
	reg_wr(TX_JESD_BASE + J_ILAS(lane, 0), v[0]);
	reg_wr(TX_JESD_BASE + J_ILAS(lane, 1), v[1]);
	reg_wr(TX_JESD_BASE + J_ILAS(lane, 2), v[2]);
	reg_wr(TX_JESD_BASE + J_ILAS(lane, 3), v[3]);
}

int jesd_tx_setup(const struct jesd_link_cfg *c)
{
	unsigned l, opmf = c->F * c->K;
	if (reg_rd(TX_JESD_BASE + J_MAGIC) != MAGIC_TX) {
		cprintf("    tx_jesd: bad magic 0x%08x\r\n", (unsigned)reg_rd(TX_JESD_BASE + J_MAGIC));
		return -1;
	}
	reg_wr(TX_JESD_BASE + J_LINK_DISABLE, 1);
	reg_wr(TX_JESD_BASE + J_CONF0, (opmf - 1) | ((c->F - 1) << 16));
	reg_wr(TX_JESD_BASE + J_CONF4, beats_per_mf(TX_JESD_BASE, opmf));
	if (!c->subclass)
		reg_wr(TX_JESD_BASE + J_SYSREF_CONF, 1);
	for (l = 0; l < reg_rd(TX_JESD_BASE + J_NUM_LANES); l++)
		ilas_lane(c, l);
	return 0;
}

int jesd_rx_setup(uint32_t base, const struct jesd_link_cfg *c)
{
	unsigned opmf = c->F * c->K;
	if (reg_rd(base + J_MAGIC) != MAGIC_RX) {
		cprintf("    rx_jesd: bad magic 0x%08x\r\n", (unsigned)reg_rd(base + J_MAGIC));
		return -1;
	}
	reg_wr(base + J_LINK_DISABLE, 1);
	reg_wr(base + J_CONF0, (opmf - 1) | ((c->F - 1) << 16));
	reg_wr(base + J_CONF4, beats_per_mf(base, opmf));
	if (!c->subclass)
		reg_wr(base + J_SYSREF_CONF, 1);
	return 0;
}

void jesd_enable(uint32_t base, int on)
{
	if (on) {
		reg_wr(base + J_SYSREF_STATUS, 0x3);
		reg_wr(base + J_LINK_DISABLE, 0);
	} else {
		reg_wr(base + J_LINK_DISABLE, 1);
	}
}

uint32_t jesd_link_state(uint32_t base) { return reg_rd(base + J_LINK_STATUS); }

uint32_t jesd_clk_khz(uint32_t base, int device)
{
	uint32_t r = reg_rd(base + (device ? J_DEVICE_CLK_RATIO : J_LINK_CLK_RATIO));
	return (uint32_t)((100000ull * r + (1u << 15)) >> 16);   /* ratio is 16.16 of the 100 MHz up clock */
}

static void print_khz(const char *what, uint32_t khz)
{
	cprintf("      %-20s %u.%03u MHz\r\n", what, (unsigned)(khz / 1000), (unsigned)(khz % 1000));
}

void jesd_tx_print(void)
{
	uint32_t st = reg_rd(TX_JESD_BASE + J_LINK_STATUS);
	uint32_t sr = reg_rd(TX_JESD_BASE + J_SYSREF_STATUS);
	cprintf("    Tx link (FPGA framer -> AD9378 deframer A, %u lanes): %s\r\n",
		(unsigned)reg_rd(TX_JESD_BASE + J_NUM_LANES),
		(reg_rd(TX_JESD_BASE + J_LINK_STATE) & 1) ? "disabled" : "enabled");
	print_khz("link clock", jesd_clk_khz(TX_JESD_BASE, 0));
	print_khz("device clock", jesd_clk_khz(TX_JESD_BASE, 1));
	cprintf("      state %-5s  SYNC~ %s  SYSREF captured %s, alignment error %s\r\n",
		tx_state[st & 3], (st & 0x10) ? "deasserted" : "asserted",
		(sr & 1) ? "yes" : "no", (sr & 2) ? "YES" : "no");
}

void jesd_rx_print(uint32_t base, const char *name)
{
	unsigned l, n = reg_rd(base + J_NUM_LANES);
	uint32_t st = reg_rd(base + J_LINK_STATUS);
	uint32_t sr = reg_rd(base + J_SYSREF_STATUS);
	cprintf("    %s (AD9378 framer B -> FPGA, %u lanes): %s\r\n", name, n,
		(reg_rd(base + J_LINK_STATE) & 1) ? "disabled" : "enabled");
	print_khz("link clock", jesd_clk_khz(base, 0));
	print_khz("device clock", jesd_clk_khz(base, 1));
	cprintf("      state %-12s  SYSREF captured %s, alignment error %s\r\n", rx_state[st & 3],
		(sr & 1) ? "yes" : "no", (sr & 2) ? "YES" : "no");
	for (l = 0; l < n; l++) {
		uint32_t ls = reg_rd(base + J_LANE_STATUS(l));
		uint32_t i1 = reg_rd(base + J_ILAS(l, 1)), i2 = reg_rd(base + J_ILAS(l, 2));
		cprintf("      lane %u: %-5s IFS %s, ILAS %s, errors %u, latency %u",
			l, lane_state[ls & 3], (ls & 0x10) ? "ok" : "--", (ls & 0x20) ? "ok" : "--",
			(unsigned)reg_rd(base + J_LANE_ERRORS(l)), (unsigned)(reg_rd(base + J_LANE_LATENCY(l)) & 0x3FFF));
		if (ls & 0x20)
			cprintf("  [LID %u L %u SCR %u F %u K %u M %u N %u NP %u]",
				(unsigned)(i1 & 0x1F), (unsigned)((i1 >> 8 & 0x1F) + 1), (unsigned)(i1 >> 15 & 1),
				(unsigned)((i1 >> 16 & 0xFF) + 1), (unsigned)((i1 >> 24 & 0x1F) + 1),
				(unsigned)((i2 & 0xFF) + 1), (unsigned)((i2 >> 8 & 0x1F) + 1),
				(unsigned)((i2 >> 16 & 0x1F) + 1));
		cprintf("\r\n");
	}
}

/* ADI TPL cores: release the core resets (REG_RSTN 0x40: bit1 MMCM_RSTN, bit0 RSTN) */
void tpl_enable(void)
{
	reg_wr(TX_TPL_BASE + 0x40, 0);
	reg_wr(ORX_TPL_BASE + 0x40, 0);
	delay_us(10);
	reg_wr(TX_TPL_BASE + 0x40, 0x3);
	reg_wr(ORX_TPL_BASE + 0x40, 0x3);
}
