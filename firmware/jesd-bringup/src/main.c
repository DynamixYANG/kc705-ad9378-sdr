/*
 * KC705 + AD9378-2: JESD204B link bring-up.
 * AD9528 (VCXO free-running, PLL2 only) -> Talise init (ADI Talise API, AD9378-2 Tx ARM image,
 * Tx + ORx profile at 491.52 MSPS, both links 9.8304 Gb/s) -> FPGA transceivers and JESD cores ->
 * link enable with SYSREF -> status on the UART console and the KC705 LCD.
 * Sequence after ADI no-OS projects/adrv9009/src/app/app_talise.c talise_setup().
 */
#include <string.h>
#include "xil_cache.h"
#include <stdlib.h>
#include "board.h"
#include "spi.h"
#include "ad9528.h"
#include "jesd.h"
#include "lcd.h"
#include "adi_hal.h"
#include "talise.h"
#include "talise_jesd204.h"
#include "talise_arm.h"
#include "talise_radioctrl.h"
#include "talise_cals.h"
#include "talise_tx.h"
#include "talise_error.h"
#include "talise_reg_addr_macros.h"
#include "talise_config.h"

extern uint8_t armBinary[];
extern const uint32_t armBinary_size;
extern uint8_t streamBinary[];
extern int hal_log_spi;

static int hal_dummy;
static int talise_up;          /* 1 once TALISE_initialize ran */
static uint64_t rf_lo_hz = 2400000000ull;

/* FPGA link parameters; must match talInit.jesd204Settings and ad9378_bd.tcl */
static const struct jesd_link_cfg tx_cfg  = { .lanes = 4, .F = 2, .K = 32, .M = 4, .N = 14, .NP = 16,
					      .CS = 2, .HD = 1, .subclass = 1, .scramble = 1 };
static const struct jesd_link_cfg orx_cfg = { .lanes = 2, .F = 2, .K = 32, .M = 2, .N = 16, .NP = 16,
					      .CS = 0, .HD = 1, .subclass = 1, .scramble = 1 };

#define CHECK(call) do { uint32_t _a = (call); if (_a != TALACT_NO_ACTION) { \
	cprintf("  [FAIL] %s -> recovery action %u\r\n", #call, (unsigned)_a); goto fail; } } while (0)

static void status(int verbose);

static const char *defr_bits(uint16_t s)
{
	/* TALISE_readDeframerStatus: [7] valid checksum, [6] EOF/EOMF, [5] FS lost, [4] CGS/ILAS? see UG */
	(void)s;
	return "";
}

static int clocks_up(void)
{
	uint32_t id;
	struct ad9528_cfg cc = { .dev_clk_hz = 245760000u, .sysref_hz = 960000u };
	cprintf("[1] AD9528: VCXO 122.88 MHz free-running (no REFA), PLL2 -> 245.76 MHz, SYSREF 960 kHz\r\n");
	if (ad9528_reset_and_id(&id)) {
		cprintf("  [FAIL] AD9528 chip ID 0x%08x\r\n", (unsigned)id);
		return -1;
	}
	if (ad9528_setup(&cc)) {
		cprintf("  [FAIL] AD9528 PLL2 did not lock\r\n");
		ad9528_print_status();
		return -1;
	}
	ad9528_sysref_stop();
	ad9528_print_status();

	cprintf("[2] FPGA device clock (axi_clkgen), transceivers\r\n");
	if (clkgen_enable()) {
		cprintf("  [FAIL] axi_clkgen MMCM not locked (no FMC GBTCLK1 / ref_clk?)\r\n");
		return -1;
	}
	cprintf("    axi_clkgen: MMCM locked\r\n");
	if (xcvr_reset(TX_XCVR_BASE, "tx_xcvr (QPLL)") || xcvr_reset(ORX_XCVR_BASE, "orx_xcvr"))
		return -1;
	tpl_enable();
	if (jesd_tx_setup(&tx_cfg) || jesd_rx_setup(ORX_JESD_BASE, &orx_cfg))
		return -1;
	return 0;
}

static int talise_bringup(void)
{
	uint8_t pll = 0, mcs = 0, err = 0, rev = 0, framer = 0;
	uint16_t deframer = 0;
	uint32_t api[4];
	taliseArmVersionInfo_t arm;
	uint32_t initCalMask = TAL_TX_BB_FILTER | TAL_ADC_TUNER | TAL_TIA_3DB_CORNER | TAL_DC_OFFSET |
			       TAL_FLASH_CAL | TAL_PATH_DELAY | TAL_TX_LO_LEAKAGE_INTERNAL | TAL_TX_QEC_INIT |
			       TAL_LOOPBACK_RX_LO_DELAY | TAL_LOOPBACK_RX_RX_QEC_INIT | TAL_ORX_QEC_INIT |
			       TAL_TX_DAC | TAL_ADC_STITCHING;

	talDevice.devHalInfo = &hal_dummy;
	cprintf("[3] AD9378: reset, TALISE_initialize (Tx 491.52 MSPS L=4, ORx1 491.52 MSPS L=2)\r\n");
	CHECK(TALISE_openHw(&talDevice));
	CHECK(TALISE_resetDevice(&talDevice));
	CHECK(TALISE_initialize(&talDevice, &talInit));
	talise_up = 1;
	CHECK(TALISE_getPllsLockStatus(&talDevice, &pll));
	cprintf("    CLKPLL %s\r\n", (pll & 1) ? "locked" : "NOT LOCKED");
	if (!(pll & 1))
		goto fail;

	cprintf("[4] multi-chip sync (SYSREF pulses)\r\n");
	CHECK(TALISE_enableMultichipSync(&talDevice, 1, &mcs));
	ADIHAL_sysrefReq(talDevice.devHalInfo, SYSREF_PULSE);
	delay_ms(1);
	ADIHAL_sysrefReq(talDevice.devHalInfo, SYSREF_PULSE);
	TALISE_enableMultichipSync(&talDevice, 0, &mcs);
	cprintf("    MCS status 0x%02x (%s)\r\n", mcs, ((mcs & 0x0B) == 0x0B) ? "ok" : "INCOMPLETE");

	cprintf("[5] ARM: stream + firmware (%u bytes), checksum\r\n", (unsigned)armBinary_size);
	CHECK(TALISE_initArm(&talDevice, &talInit));
	CHECK(TALISE_loadStreamFromBinary(&talDevice, &streamBinary[0]));
	CHECK(TALISE_loadArmFromBinary(&talDevice, &armBinary[0], armBinary_size));
	CHECK(TALISE_verifyArmChecksum(&talDevice));
	TALISE_getDeviceRev(&talDevice, &rev);
	TALISE_getArmVersion_v2(&talDevice, &arm);
	TALISE_getApiVersion(&talDevice, &api[0], &api[1], &api[2], &api[3]);
	cprintf("    silicon rev 0x%02x, ARM firmware %u.%u.%u, API %u.%u.%u.%u\r\n", rev, arm.majorVer,
		arm.minorVer, arm.rcVer, (unsigned)api[0], (unsigned)api[1], (unsigned)api[2], (unsigned)api[3]);

	cprintf("[6] RF PLL %u MHz, init calibrations\r\n", (unsigned)(rf_lo_hz / 1000000u));
	CHECK(TALISE_setRfPllFrequency(&talDevice, TAL_RF_PLL, rf_lo_hz));
	delay_ms(200);
	TALISE_getPllsLockStatus(&talDevice, &pll);
	cprintf("    PLLs: CLK %s, RF %s, AUX %s\r\n", (pll & 1) ? "locked" : "UNLOCKED",
		(pll & 2) ? "locked" : "UNLOCKED", (pll & 4) ? "locked" : "UNLOCKED");
	if ((pll & 0x07) != 0x07)
		goto fail;
	CHECK(TALISE_runInitCals(&talDevice, initCalMask));
	CHECK(TALISE_waitInitCals(&talDevice, 20000, &err));
	if (err) {
		cprintf("  [WARN] init calibrations reported an error (flag %u); continuing to the link\r\n", err);
	} else {
		cprintf("    init calibrations done\r\n");
	}

	cprintf("[7] JESD links: framer B (ORx), deframer A (Tx), SYSREF\r\n");
	CHECK(TALISE_enableFramerLink(&talDevice, TAL_FRAMER_B, 0));
	CHECK(TALISE_enableFramerLink(&talDevice, TAL_FRAMER_B, 1));
	CHECK(TALISE_enableSysrefToFramer(&talDevice, TAL_FRAMER_B, 1));
	CHECK(TALISE_enableDeframerLink(&talDevice, TAL_DEFRAMER_A, 0));
	CHECK(TALISE_enableDeframerLink(&talDevice, TAL_DEFRAMER_A, 1));
	CHECK(TALISE_enableSysrefToDeframer(&talDevice, TAL_DEFRAMER_A, 1));

	ADIHAL_sysrefReq(talDevice.devHalInfo, SYSREF_CONT_ON);
	jesd_enable(ORX_JESD_BASE, 1);
	jesd_enable(TX_JESD_BASE, 1);
	{
		/* as no-OS: toggle the deserializer PHY enable after the FPGA Tx link starts */
		uint8_t phy;
		ADIHAL_spiReadByte(talDevice.devHalInfo, TALISE_ADDR_DES_PHY_GENERAL_CTL_1, &phy);
		ADIHAL_spiWriteByte(talDevice.devHalInfo, TALISE_ADDR_DES_PHY_GENERAL_CTL_1, phy & ~0x80);
		ADIHAL_spiWriteByte(talDevice.devHalInfo, TALISE_ADDR_DES_PHY_GENERAL_CTL_1, phy);
	}
	delay_ms(10);
	ADIHAL_sysrefReq(talDevice.devHalInfo, SYSREF_CONT_OFF);
	delay_ms(100);

	TALISE_readDeframerStatus(&talDevice, TAL_DEFRAMER_A, &deframer);
	TALISE_readFramerStatus(&talDevice, TAL_FRAMER_B, &framer);
	cprintf("    AD9378 deframer A status 0x%04x (expect 0x86 in bits 7:0 with mask 0xF7)%s\r\n", deframer,
		defr_bits(deframer));
	cprintf("    AD9378 framer B status 0x%02x (expect 0x05 in bits 2:0)\r\n", framer);
	return 0;
fail:
	return -1;
}


/* ---- test signal and capture (after the links are up) */
#define DP_ORX_BASE    (REG_WINDOW + 0x4000u)   /* regmap ORX block */
#define DP_BURST_BASE  (REG_WINDOW + 0x5000u)   /* regmap BURST block, DDR3 offset 0 = 0x8400_0000 */
#define DAC_CH(ch)     (TX_TPL_BASE + 0x400u + (ch) * 0x40u)
static uint16_t tx_att_mdb = 30000;     /* start low: 30 dB Tx attenuation */
static uint8_t orx_gain = 255;

static void radio_on(void)
{
	uint32_t r, st = 0;
	if (!talise_up) { cprintf("run init first\r\n"); return; }
	r = TALISE_setTxAttenuation(&talDevice, TAL_TX1, tx_att_mdb);
	r |= TALISE_setTxAttenuation(&talDevice, TAL_TX2, 41950);
	r |= TALISE_setObsRxManualGain(&talDevice, TAL_ORX1, orx_gain);
	r |= TALISE_setTxToOrxMapping(&talDevice, 0, TAL_MAP_TX1_ORX, TAL_MAP_NONE);
	r |= TALISE_radioOn(&talDevice);
	r |= TALISE_setRxTxEnable(&talDevice, TAL_ORX1_EN, TAL_TX1);
	TALISE_getRadioState(&talDevice, &st);
	cprintf("radio on (Tx1 atten %u mdB, ORx1 gain index %u): API %s, radio state 0x%08x\r\n",
		tx_att_mdb, orx_gain, r ? "ERROR" : "ok", (unsigned)st);
}

/* complex tone on Tx1 (converters 0 = I, 1 = Q) from the TPL DDS; Tx2 silent */
static void cw(int32_t khz, uint32_t scale)
{
	int32_t incr = (int32_t)(((int64_t)khz * 65536 + 245760) / 491520);   /* fs = 491.52 MSPS */
	uint16_t inc = (uint16_t)incr;
	for (int ch = 0; ch < 4; ch++) {
		uint32_t sc = ch < 2 ? scale : 0;
		reg_wr(DAC_CH(ch) + 0x00, sc);
		reg_wr(DAC_CH(ch) + 0x04, ((ch == 1 ? 0x4000u : 0u) << 16) | inc);
		reg_wr(DAC_CH(ch) + 0x08, 0);
		reg_wr(DAC_CH(ch) + 0x0C, 0);
		reg_wr(DAC_CH(ch) + 0x18, 0);              /* DAC_DDS_SEL = DDS */
	}
	reg_wr(TX_TPL_BASE + 0x44, 1);                    /* SYNC */
	cprintf("CW: DDS incr %d (%d kHz requested, %d Hz actual), scale 0x%04x on Tx1 I/Q\r\n", incr, (int)khz,
		(int)(((int64_t)incr * 491520000) / 65536), (unsigned)scale);
}

/* Tx1 average power at the AD9378 JESD input (proves the FPGA samples reach the deframer) */
static void tx_power(void)
{
	taliseTxPaProtectCfg_t pa;
	uint16_t p = 0;
	uint32_t r;
	memset(&pa, 0, sizeof pa);
	pa.avgDuration = 10;
	pa.tx1PowerThreshold = 8191;
	pa.tx2PowerThreshold = 8191;
	pa.tx1PeakThreshold = 255;
	pa.tx2PeakThreshold = 255;
	r = TALISE_setPaProtectionCfg(&talDevice, &pa);
	delay_ms(10);
	r |= TALISE_getTxSamplePower(&talDevice, TAL_TX1, &p);
	cprintf("Tx1 JESD input power %u (32768 = 0 dBFS)%s\r\n", p, r ? " API ERROR" : "");
}

/*
 * Digital Tx -> ORx alignment: DDR3 playback of a marker (ORX.SRC = 2, Tx digital loopback) with
 * capture armed in the same cycle, TX.INTERP = ORX.DECIM = log2. The marker index in the capture
 * (after the dump) is the residual Tx/ORx timestamp offset in host samples.
 */
#define DP_TX_BASE     (REG_WINDOW + 0x3000u)
#define WAVE_OFF       0x00100000u
#define WAVE_SAMPS     4096u
static void align_test(uint32_t log2, uint32_t cap_bytes)
{
	volatile uint32_t *w = (volatile uint32_t *)(0x84000000u + WAVE_OFF);
	uint32_t st = 0, t;
	for (t = 0; t < WAVE_SAMPS; t++)
		w[t] = 0;
	/* marker: triangular low-frequency pulse centred on host sample 64 (I = +, Q = -), 15 samples wide,
	   so the halfbands pass it and its centroid stays at 64 if the filter delay is compensated */
	for (t = 57; t <= 71; t++) {
		int32_t a = 16000 - 2000 * (int32_t)(t > 64 ? t - 64 : 64 - t);
		w[t] = ((uint32_t)(uint16_t)(int16_t)(-a) << 16) | (uint16_t)(int16_t)a;
	}
	Xil_DCacheFlushRange((UINTPTR)w, WAVE_SAMPS * 4);
	reg_wr(DP_BURST_BASE + 0x04, 2);
	reg_wr(DP_BURST_BASE + 0x04, 0);
	reg_wr(DP_TX_BASE + 0x08, 1);        /* Tx1 only */
	reg_wr(DP_TX_BASE + 0x30, log2);
	reg_wr(DP_ORX_BASE + 0x08, 1);
	reg_wr(DP_ORX_BASE + 0x30, 2);       /* digital Tx loopback */
	reg_wr(DP_ORX_BASE + 0x34, log2);
	reg_wr(DP_BURST_BASE + 0x0C, WAVE_OFF);
	reg_wr(DP_BURST_BASE + 0x10, WAVE_SAMPS * 4);
	reg_wr(DP_BURST_BASE + 0x14, 1);
	reg_wr(DP_BURST_BASE + 0x18, 0);
	reg_wr(DP_BURST_BASE + 0x1C, cap_bytes & ~63u);
	reg_wr(DP_BURST_BASE + 0x08, 0x7);   /* play + capture, immediate */
	reg_wr(DP_BURST_BASE + 0x04, 1);
	reg_wr(DP_BURST_BASE + 0x04, 0);
	for (t = 0; t < 1000; t++) {
		st = reg_rd(DP_BURST_BASE + 0x28);
		if (st & 0x4)
			break;
		delay_ms(1);
	}
	cprintf("ALIGN log2 %u: %s, status 0x%03x, errors %u (marker centred on host sample 64)\r\n", (unsigned)log2,
		(st & 4) ? "DONE" : "TIMEOUT", (unsigned)st, (unsigned)reg_rd(DP_BURST_BASE + 0x2C));
	reg_wr(DP_TX_BASE + 0x30, 0);
	reg_wr(DP_ORX_BASE + 0x34, 0);
	reg_wr(DP_ORX_BASE + 0x30, 0);
}

static void capture(uint32_t bytes, uint32_t src)
{
	uint32_t st = 0, t;
	bytes &= ~63u;
	reg_wr(DP_ORX_BASE + 0x08, 1);       /* one ORx slot */
	reg_wr(DP_ORX_BASE + 0x30, src);     /* 0 JESD ORx, 2 Tx digital loopback */
	reg_wr(DP_ORX_BASE + 0x34, 0);       /* no decimation */
	reg_wr(DP_BURST_BASE + 0x04, 2);     /* abort anything pending */
	reg_wr(DP_BURST_BASE + 0x04, 0);
	reg_wr(DP_BURST_BASE + 0x18, 0);
	reg_wr(DP_BURST_BASE + 0x1C, bytes);
	reg_wr(DP_BURST_BASE + 0x08, 0x6);   /* capture, immediate */
	reg_wr(DP_BURST_BASE + 0x04, 1);     /* arm */
	reg_wr(DP_BURST_BASE + 0x04, 0);
	for (t = 0; t < 1000; t++) {
		st = reg_rd(DP_BURST_BASE + 0x28);
		if (st & 0x4)
			break;
		delay_ms(1);
	}
	cprintf("CAPTURE %s: %u bytes at 0x84000000, src %u, status 0x%03x, errors %u, %u ms\r\n",
		(st & 4) ? "DONE" : "TIMEOUT", (unsigned)bytes, (unsigned)src, (unsigned)st,
		(unsigned)reg_rd(DP_BURST_BASE + 0x2C), (unsigned)t);
}

static void lcd_status(void)
{
	char l1[17], l2[17];
	uint32_t tx = jesd_link_state(TX_JESD_BASE), rx = jesd_link_state(ORX_JESD_BASE);
	static const char *ts[] = { "WAIT", "CGS ", "ILAS", "DATA" };
	static const char *rs[] = { "RST ", "PHY ", "CGS ", "DATA" };
	snprintf(l1, sizeof l1, "TX %s SYNC%c", ts[tx & 3], (tx & 0x10) ? '1' : '0');
	snprintf(l2, sizeof l2, "ORX %s", rs[rx & 3]);
	lcd_print(l1, l2);
}

static void status(int verbose)
{
	uint8_t framer = 0;
	uint16_t deframer = 0;
	cprintf("JESD204B link status\r\n");
	jesd_tx_print();
	jesd_rx_print(ORX_JESD_BASE, "ORx link");
	if (talise_up && verbose) {
		TALISE_readDeframerStatus(&talDevice, TAL_DEFRAMER_A, &deframer);
		TALISE_readFramerStatus(&talDevice, TAL_FRAMER_B, &framer);
		cprintf("    AD9378 deframer A 0x%04x, framer B 0x%02x\r\n", deframer, framer);
	}
	ad9528_print_status();
	lcd_status();
}

static void verdict(void)
{
	uint32_t tx = jesd_link_state(TX_JESD_BASE), rx = jesd_link_state(ORX_JESD_BASE);
	int tx_ok = (tx & 3) == 3 && (tx & 0x10), rx_ok = (rx & 3) == 3;
	cprintf("\r\n===== Tx link %s, ORx link %s =====\r\n", tx_ok ? "DATA (up)" : "DOWN",
		rx_ok ? "DATA (up)" : "DOWN");
}

static int bringup(void)
{
	int ret = clocks_up();
	if (!ret)
		ret = talise_bringup();
	status(1);
	verdict();
	return ret;
}

static void help(void)
{
	cprintf("commands:\r\n"
		"  s | status    link status (FPGA cores, AD9378 framer/deframer, AD9528)\r\n"
		"  init          redo the whole bring-up\r\n"
		"  relink        disable and re-enable both links with SYSREF\r\n"
		"  lo <MHz>      RF PLL frequency used by the next init (now %u MHz)\r\n"
		"  spilog 0|1    print every AD9378 SPI access\r\n"
		"  r <addr>      AD9378 register read (hex)\r\n"
		"  w <addr> <v>  AD9378 register write (hex)\r\n"
		"  txatt <mdB>   Tx1 attenuation for radio (now %u)\r\n"
		"  orxgain <n>   ORx1 manual gain index for radio (now %u)\r\n"
		"  radio         radio on, Tx1 + ORx1 enabled\r\n"
		"  cw <kHz> <scale hex>  Tx1 DDS tone\r\n"
		"  cap <bytes> [src]     ORx capture to DDR3 0x84000000 (src 0 JESD, 2 Tx loopback)\r\n",
		(unsigned)(rf_lo_hz / 1000000u), tx_att_mdb, orx_gain);
}

static void relink(void)
{
	jesd_enable(TX_JESD_BASE, 0);
	jesd_enable(ORX_JESD_BASE, 0);
	TALISE_enableSysrefToFramer(&talDevice, TAL_FRAMER_B, 0);
	TALISE_enableFramerLink(&talDevice, TAL_FRAMER_B, 0);
	TALISE_enableFramerLink(&talDevice, TAL_FRAMER_B, 1);
	TALISE_enableSysrefToFramer(&talDevice, TAL_FRAMER_B, 1);
	TALISE_enableSysrefToDeframer(&talDevice, TAL_DEFRAMER_A, 0);
	TALISE_enableDeframerLink(&talDevice, TAL_DEFRAMER_A, 0);
	TALISE_enableDeframerLink(&talDevice, TAL_DEFRAMER_A, 1);
	TALISE_enableSysrefToDeframer(&talDevice, TAL_DEFRAMER_A, 1);
	ADIHAL_sysrefReq(talDevice.devHalInfo, SYSREF_CONT_ON);
	jesd_enable(ORX_JESD_BASE, 1);
	jesd_enable(TX_JESD_BASE, 1);
	delay_ms(10);
	ADIHAL_sysrefReq(talDevice.devHalInfo, SYSREF_CONT_OFF);
	delay_ms(100);
	status(1);
	verdict();
}

int main(void)
{
	char line[64];
	uint32_t last = 0;

	board_init();
	spi_init();
	lcd_init();
	lcd_print("KC705 AD9378", "JESD bring-up...");
	cprintf("\r\n===== KC705 + AD9378-2 JESD204B link bring-up =====\r\n");
	bringup();
	help();

	for (;;) {
		cprintf("jesd> ");
		fflush(stdout);
		while (reg_rd(UART_BASE + UART_STAT) & UART_STAT_RX_VALID ? 0 : 1) {
			if ((uint32_t)(ticks() - last) > 500u * 1000u * TICKS_PER_US) {   /* LCD refresh 0.5 s */
				last = ticks();
				lcd_status();
			}
		}
		uart_getline(line, sizeof line);
		if (!strcmp(line, "s") || !strcmp(line, "status")) {
			status(1);
			verdict();
		} else if (!strcmp(line, "init")) {
			bringup();
		} else if (!strcmp(line, "relink")) {
			relink();
		} else if (!strncmp(line, "lo ", 3)) {
			rf_lo_hz = (uint64_t)strtoul(line + 3, NULL, 10) * 1000000ull;
			cprintf("RF PLL for the next init: %u MHz\r\n", (unsigned)(rf_lo_hz / 1000000u));
		} else if (!strncmp(line, "spilog ", 7)) {
			hal_log_spi = line[7] == '1';
		} else if (line[0] == 'r' && line[1] == ' ') {
			uint8_t v = 0;
			unsigned a = strtoul(line + 2, NULL, 16);
			spi_reg_read(SPI_CS_AD9378, a, &v);
			cprintf("0x%04x = 0x%02x\r\n", a, v);
		} else if (line[0] == 'w' && line[1] == ' ') {
			char *e;
			unsigned a = strtoul(line + 2, &e, 16), v = strtoul(e, NULL, 16);
			spi_reg_write(SPI_CS_AD9378, a, v);
			cprintf("0x%04x <- 0x%02x\r\n", a, v);
		} else if (!strncmp(line, "txatt ", 6)) {
			tx_att_mdb = strtoul(line + 6, NULL, 10);
			if (talise_up)
				TALISE_setTxAttenuation(&talDevice, TAL_TX1, tx_att_mdb);
			cprintf("Tx1 attenuation %u mdB\r\n", tx_att_mdb);
		} else if (!strncmp(line, "orxgain ", 8)) {
			orx_gain = strtoul(line + 8, NULL, 10);
			if (talise_up)
				TALISE_setObsRxManualGain(&talDevice, TAL_ORX1, orx_gain);
			cprintf("ORx1 gain index %u\r\n", orx_gain);
		} else if (!strncmp(line, "align ", 6)) {
			align_test(strtoul(line + 6, NULL, 10), 65536);
		} else if (!strcmp(line, "txpwr")) {
			tx_power();
		} else if (!strcmp(line, "radio")) {
			radio_on();
		} else if (!strncmp(line, "cw ", 3)) {
			char *e;
			long k = strtol(line + 3, &e, 10);
			cw(k, strtoul(e, NULL, 16));
		} else if (!strncmp(line, "cap ", 4)) {
			char *e;
			unsigned long n = strtoul(line + 4, &e, 0);
			capture(n, strtoul(e, NULL, 0));
		} else if (line[0]) {
			help();
		}
	}
	return 0;
}
