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


/* ---- calibration settings (Talise User Guide v4.11, Table 70 init cals, taliseTrackingCalibrations_t) */
#define DEFAULT_INIT_CALS (TAL_TX_BB_FILTER | TAL_ADC_TUNER | TAL_TIA_3DB_CORNER | TAL_DC_OFFSET | \
			   TAL_FLASH_CAL | TAL_PATH_DELAY | TAL_TX_LO_LEAKAGE_INTERNAL | TAL_TX_QEC_INIT | \
			   TAL_LOOPBACK_RX_LO_DELAY | TAL_LOOPBACK_RX_RX_QEC_INIT | TAL_ORX_QEC_INIT | \
			   TAL_TX_DAC | TAL_ADC_STITCHING)
static uint32_t init_cal_mask = DEFAULT_INIT_CALS;   /* used by init and by "cal" without argument */
static uint32_t track_cal_mask;                      /* enabled after init cals (radio off) */
static uint8_t dc_offset_mask = 0;
static int radio_is_on;                   /* TALISE_setDigDcOffsetEn, ORx1 = 0x04 */

static const struct { const char *name; uint32_t bit; } init_cal_names[] = {
	{ "txbbf", TAL_TX_BB_FILTER }, { "adctuner", TAL_ADC_TUNER }, { "tia", TAL_TIA_3DB_CORNER },
	{ "dcoffset", TAL_DC_OFFSET }, { "txattdelay", TAL_TX_ATTENUATION_DELAY }, { "flash", TAL_FLASH_CAL },
	{ "pathdelay", TAL_PATH_DELAY }, { "txlolint", TAL_TX_LO_LEAKAGE_INTERNAL },
	{ "txlolext", TAL_TX_LO_LEAKAGE_EXTERNAL }, { "txqec", TAL_TX_QEC_INIT },
	{ "lbrxlodelay", TAL_LOOPBACK_RX_LO_DELAY }, { "lbrxqec", TAL_LOOPBACK_RX_RX_QEC_INIT },
	{ "orxlodelay", TAL_ORX_LO_DELAY }, { "orxqec", TAL_ORX_QEC_INIT }, { "txdac", TAL_TX_DAC },
	{ "adcstitch", TAL_ADC_STITCHING },
};
static const struct { const char *name; uint32_t bit; } track_cal_names[] = {
	{ "orx1qec", TAL_TRACK_ORX1_QEC }, { "orx2qec", TAL_TRACK_ORX2_QEC }, { "tx1lol", TAL_TRACK_TX1_LOL },
	{ "tx2lol", TAL_TRACK_TX2_LOL }, { "tx1qec", TAL_TRACK_TX1_QEC }, { "tx2qec", TAL_TRACK_TX2_QEC },
};
#define NNAMES(t) (sizeof(t) / sizeof((t)[0]))

/* "0x1234", "default", "none", or names joined by ',' / '+' ("txqec,txlolext"); a leading '-' removes */
static int parse_mask(const char *s, uint32_t cur, uint32_t dflt, int track, uint32_t *out)
{
	char tok[24];
	uint32_t m = 0;
	int add = 1;
	if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) { *out = strtoul(s, NULL, 16); return 0; }
	if (!strcmp(s, "default")) { *out = dflt; return 0; }
	if (!strcmp(s, "none")) { *out = 0; return 0; }
	if (s[0] == '+' || s[0] == '-') { m = cur; }
	while (*s) {
		unsigned n = 0, i, found = 0;
		if (*s == ',' || *s == '+') { add = 1; s++; continue; }
		if (*s == '-') { add = 0; s++; continue; }
		while (*s && *s != ',' && *s != '+' && *s != '-' && n < sizeof tok - 1)
			tok[n++] = *s++;
		tok[n] = 0;
		for (i = 0; i < (track ? NNAMES(track_cal_names) : NNAMES(init_cal_names)); i++) {
			const char *nm = track ? track_cal_names[i].name : init_cal_names[i].name;
			uint32_t b = track ? track_cal_names[i].bit : init_cal_names[i].bit;
			if (!strcmp(tok, nm)) { m = add ? (m | b) : (m & ~b); found = 1; }
		}
		if (!found) { cprintf("unknown calibration '%s' (try calnames)\r\n", tok); return -1; }
	}
	*out = m;
	return 0;
}

static void print_mask(uint32_t m, int track)
{
	unsigned i, n = track ? NNAMES(track_cal_names) : NNAMES(init_cal_names);
	cprintf("0x%05x [", (unsigned)m);
	for (i = 0; i < n; i++) {
		uint32_t b = track ? track_cal_names[i].bit : init_cal_names[i].bit;
		if (m & b)
			cprintf(" %s", track ? track_cal_names[i].name : init_cal_names[i].name);
	}
	cprintf(" ]");
}

/* runs with the radio off; maps Tx1 onto the ORx path first so the external-loopback cals see Tx1 */
static int run_init_cals(uint32_t mask)
{
	uint8_t err = 0, ecal = 0, ecode = 0;
	uint32_t since = 0, last = 0, min = 0, r, t0 = ticks();
	TALISE_setTxToOrxMapping(&talDevice, 1, TAL_MAP_TX1_ORX, TAL_MAP_NONE);
	r = TALISE_runInitCals(&talDevice, mask);
	if (!r)
		r = TALISE_waitInitCals(&talDevice, 60000, &err);
	TALISE_getInitCalStatus(&talDevice, &since, &last, &min, &ecal, &ecode);
	cprintf("    init cals 0x%05x: %s, %u ms; last run 0x%05x, since power-up 0x%05x, err cal %u code %u\r\n",
		(unsigned)mask, (r || err) ? "ERROR" : "done", (unsigned)((ticks() - t0) / (1000u * TICKS_PER_US)),
		(unsigned)last, (unsigned)since, ecal, ecode);
	return (r || err) ? -1 : 0;
}

static int talise_bringup(void)
{
	uint8_t pll = 0, mcs = 0, rev = 0, framer = 0;
	uint16_t deframer = 0;
	uint32_t api[4];
	taliseArmVersionInfo_t arm;

	talDevice.devHalInfo = &hal_dummy;
	radio_is_on = 0;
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
	cprintf("    init cal mask "); print_mask(init_cal_mask, 0); cprintf("\r\n");
	if (run_init_cals(init_cal_mask))
		cprintf("  [WARN] init calibrations reported an error; continuing to the link\r\n");
	if (track_cal_mask) {
		uint32_t r = TALISE_enableTrackingCals(&talDevice, track_cal_mask);
		cprintf("    tracking cals 0x%03x enabled%s\r\n", (unsigned)track_cal_mask, r ? " (API ERROR)" : "");
	}
	if (TALISE_setDigDcOffsetEn(&talDevice, dc_offset_mask))
		cprintf("  [WARN] TALISE_setDigDcOffsetEn(0x%x) failed\r\n", dc_offset_mask);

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
	r |= TALISE_setTxToOrxMapping(&talDevice, 1, TAL_MAP_TX1_ORX, TAL_MAP_NONE);   /* Tx cals may use ORx */
	r |= TALISE_radioOn(&talDevice);
	radio_is_on = 1;
	r |= TALISE_setRxTxEnable(&talDevice, TAL_ORX1_EN, TAL_TX1);
	TALISE_getRadioState(&talDevice, &st);
	cprintf("radio on (Tx1 atten %u mdB, ORx1 gain index %u): API %s, radio state 0x%08x\r\n",
		tx_att_mdb, orx_gain, r ? "ERROR" : "ok", (unsigned)st);
}


/* ---- calibration commands: init cals and the tracking-cal mask need the radio off (ARM READY) */
static int radio_pause(void)
{
	int was = radio_is_on;
	if (was) {
		TALISE_radioOff(&talDevice);
		radio_is_on = 0;
	}
	return was;
}

static void radio_resume(int was)
{
	if (was)
		radio_on();
}

static int32_t aux_off_khz;            /* ORx AUX LO offset from the RF LO (orxlo aux) */
static int orx_on_aux;
static void orx_lo(int aux, int32_t off_khz);

static void cal_once(uint32_t mask)
{
	int was;
	if (!talise_up) { cprintf("run init first\r\n"); return; }
	if (orx_on_aux) orx_lo(0, 0);
	was = radio_pause();
	run_init_cals(mask);
	radio_resume(was);
}

static void track_set(uint32_t mask)
{
	int was;
	uint32_t r, en = 0;
	track_cal_mask = mask;
	if (!talise_up) return;
	was = radio_pause();
	r = TALISE_enableTrackingCals(&talDevice, mask);
	radio_resume(was);
	TALISE_getEnabledTrackingCals(&talDevice, &en);
	cprintf("tracking cals requested 0x%03x, enabled 0x%03x%s\r\n", (unsigned)mask, (unsigned)en,
		r ? " (API ERROR)" : "");
}

/*
 * ORx on the AUX LO for measurement (talise_radioctrl.h, TALISE_setOrxLoCfg / TALISE_setOrxLoSource):
 * with the ORx LO offset from the Tx LO, the Tx image, the ORx image and the Tx LO leakage land on
 * separate ORx bins (and Tx LOL no longer sits on the ORx DC). Tracking cals need the AUX PLL, so
 * switch back to the RF LO before running or tracking calibrations. Radio off only; applies on the
 * next ORx enable rising edge, which radio_resume() provides.
 */
static void orx_lo(int aux, int32_t off_khz)
{
	taliseOrxLoCfg_t c;
	uint32_t r = 0;
	uint8_t pll = 0;
	int was;
	if (!talise_up) { cprintf("run init first\r\n"); return; }
	was = radio_pause();
	memset(&c, 0, sizeof c);
	c.gpioSelect = TAL_GPIO_INVALID;
	c.disableAuxPllRelocking = aux ? 1 : 0;
	r |= TALISE_setOrxLoCfg(&talDevice, &c);
	if (aux) {
		aux_off_khz = off_khz;
		r |= TALISE_setRfPllFrequency(&talDevice, TAL_AUX_PLL, (uint64_t)((int64_t)rf_lo_hz + (int64_t)off_khz * 1000));
		delay_ms(50);
	}
	r |= TALISE_setOrxLoSource(&talDevice, aux ? TAL_OBSLO_AUX_PLL : TAL_OBSLO_RF_PLL);
	orx_on_aux = aux;
	TALISE_getPllsLockStatus(&talDevice, &pll);
	radio_resume(was);
	if (radio_is_on) {                       /* source applies on an ORx enable rising edge */
		TALISE_setRxTxEnable(&talDevice, TAL_RXOFF_EN, TAL_TX1);
		delay_ms(5);
		TALISE_setRxTxEnable(&talDevice, TAL_ORX1_EN, TAL_TX1);
	}
	{
		taliseObsRxLoSource_t s1 = 0, s2 = 0;
		uint64_t fa = 0, fr = 0;
		TALISE_getOrxLoSource(&talDevice, &s1, &s2);
		TALISE_getRfPllFrequency(&talDevice, TAL_AUX_PLL, &fa);
		TALISE_getRfPllFrequency(&talDevice, TAL_RF_PLL, &fr);
		cprintf("  readback: ORx1 LO source %s, RF PLL %u kHz, AUX PLL %u kHz\r\n", s1 ? "AUX" : "RF",
			(unsigned)(fr / 1000u), (unsigned)(fa / 1000u));
	}
	if (aux)
		cprintf("ORx1 LO = AUX PLL, RF LO %+d kHz, PLL lock 0x%x%s\r\n", (int)off_khz, pll, r ? " (API ERROR)" : "");
	else
		cprintf("ORx1 LO = RF PLL, PLL lock 0x%x%s\r\n", pll, r ? " (API ERROR)" : "");
}

/*
 * Converge Tx QEC / Tx LOL tracking: alternate ORx1 off (the ARM may use the ORx) and on, like a
 * TDD frame, for secs seconds. Prints the Tx QEC / LOL counters once a second. Ends with ORx1 on.
 */
static void track_run(uint32_t secs, uint32_t off_ms, uint32_t on_ms)
{
	taliseTxQecStatus_t q;
	taliseTxLolStatus_t l;
	uint32_t t, next = 0, pend = 0;
	if (!radio_is_on) { cprintf("radio is off\r\n"); return; }
	if (orx_on_aux) cprintf("note: ORx on AUX LO, Tx tracking cals may not run (orxlo rf first)\r\n");
	if (!off_ms) off_ms = 200;
	for (t = 0; t < secs * 1000u; t += off_ms + on_ms) {
		TALISE_setRxTxEnable(&talDevice, TAL_RXOFF_EN, TAL_TX1);
		delay_ms(off_ms);
		TALISE_setRxTxEnable(&talDevice, TAL_ORX1_EN, TAL_TX1);
		if (on_ms) delay_ms(on_ms);
		if (t >= next) {
			next += 1000;
			memset(&q, 0, sizeof q); memset(&l, 0, sizeof l);
			TALISE_getTxQecStatus(&talDevice, TAL_TX1, &q);
			TALISE_getTxLolStatus(&talDevice, TAL_TX1, &l);
			TALISE_getPendingTrackingCals(&talDevice, &pend);
			cprintf("  %3us QEC err %u iter %u upd %u metric %u | LOL err %u iter %u upd %u var %u | pending 0x%03x\r\n",
				(unsigned)(t / 1000), (unsigned)q.errorCode, (unsigned)q.iterCount, (unsigned)q.updateCount,
				(unsigned)q.correctionMetric, (unsigned)l.errorCode, (unsigned)l.iterCount,
				(unsigned)l.updateCount, (unsigned)l.varianceMetric, (unsigned)pend);
		}
	}
	cprintf("trackrun done, ORx1 on\r\n");
}

/* ORx enable low for ms: Tx QEC / LOL tracking only run while the ORx is not in use (UG p.113) */
static void orx_window(uint32_t ms)
{
	if (!radio_is_on) { cprintf("radio is off\r\n"); return; }
	TALISE_setRxTxEnable(&talDevice, TAL_RXOFF_EN, TAL_TX1);
	delay_ms(ms);
	TALISE_setRxTxEnable(&talDevice, TAL_ORX1_EN, TAL_TX1);
	cprintf("ORx1 released for %u ms\r\n", (unsigned)ms);
}

static void cal_status(void)
{
	uint32_t since = 0, last = 0, min = 0, en = 0, pend = 0, st = 0;
	uint8_t ecal = 0, ecode = 0, dco = 0;
	taliseTxQecStatus_t q;
	taliseTxLolStatus_t l;
	taliseOrxQecStatus_t o;
	if (!talise_up) { cprintf("run init first\r\n"); return; }
	TALISE_getInitCalStatus(&talDevice, &since, &last, &min, &ecal, &ecode);
	TALISE_getEnabledTrackingCals(&talDevice, &en);
	TALISE_getPendingTrackingCals(&talDevice, &pend);
	TALISE_getRadioState(&talDevice, &st);
	TALISE_getDigDcOffsetEn(&talDevice, &dco);
	cprintf("CALSTAT radio state 0x%x, ORx digital DC offset enable 0x%x\r\n", (unsigned)st, dco);
	cprintf("  init cal mask (next init) "); print_mask(init_cal_mask, 0); cprintf("\r\n");
	cprintf("  init cals last run 0x%05x, since power-up 0x%05x, minimum 0x%05x, error cal %u code %u\r\n",
		(unsigned)last, (unsigned)since, (unsigned)min, ecal, ecode);
	cprintf("  tracking enabled "); print_mask(en, 1); cprintf(", pending 0x%03x\r\n", (unsigned)pend);
	memset(&q, 0, sizeof q); memset(&l, 0, sizeof l); memset(&o, 0, sizeof o);
	if (!TALISE_getTxQecStatus(&talDevice, TAL_TX1, &q))
		cprintf("  Tx1 QEC : err %u, %u%%, metric %u, iter %u, updates %u\r\n", (unsigned)q.errorCode,
			(unsigned)q.percentComplete, (unsigned)q.correctionMetric, (unsigned)q.iterCount,
			(unsigned)q.updateCount);
	if (!TALISE_getTxLolStatus(&talDevice, TAL_TX1, &l))
		cprintf("  Tx1 LOL : err %u, %u%%, metric %u, iter %u, updates %u\r\n", (unsigned)l.errorCode,
			(unsigned)l.percentComplete, (unsigned)l.varianceMetric, (unsigned)l.iterCount,
			(unsigned)l.updateCount);
	if (!TALISE_getOrxQecStatus(&talDevice, TAL_ORX1, &o))
		cprintf("  ORx1 QEC: err %u, %u%%, self-check IRR %u dB, iter %u, updates %u\r\n", (unsigned)o.errorCode,
			(unsigned)o.percentComplete, (unsigned)o.selfcheckIrrDb, (unsigned)o.iterCount,
			(unsigned)o.updateCount);
}

static void cal_names(void)
{
	unsigned i;
	cprintf("init cals:");
	for (i = 0; i < NNAMES(init_cal_names); i++)
		cprintf(" %s=0x%x", init_cal_names[i].name, (unsigned)init_cal_names[i].bit);
	cprintf("\r\ntracking cals:");
	for (i = 0; i < NNAMES(track_cal_names); i++)
		cprintf(" %s=0x%x", track_cal_names[i].name, (unsigned)track_cal_names[i].bit);
	cprintf("\r\nmasks: hex, names joined by ',' (prefix +/- edits the current mask), 'default', 'none'\r\n");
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
		"  calnames      calibration names and bits\r\n"
		"  initcal [m]   init cal mask for init / cal (names or hex)\r\n"
		"  cal [m]       run init cals now (radio off, run, radio back on)\r\n"
		"  track [m]     tracking cals (tx1qec,tx1lol,orx1qec); applied now and after init\r\n"
		"  calstat       init cal result, tracking state and Tx/ORx QEC/LOL status\r\n"
		"  dcoff <hex>   ORx digital DC offset enable (ORx1 = 4)\r\n"
		"  orxoff <ms>   release ORx1 so Tx tracking cals can run\r\n"
		"  trackrun <s> [off_ms] [on_ms]  ORx1 off/on cycles so Tx QEC/LOL tracking converge\r\n"
		"  orxlo rf | aux <kHz>  ORx1 LO source (AUX = RF LO + offset, for measurement only)\r\n"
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
		} else if (!strcmp(line, "calnames")) {
			cal_names();
		} else if (!strncmp(line, "initcal", 7)) {
			uint32_t m;
			if (line[7] == ' ' && !parse_mask(line + 8, init_cal_mask, DEFAULT_INIT_CALS, 0, &m))
				init_cal_mask = m;
			cprintf("init cal mask "); print_mask(init_cal_mask, 0); cprintf(" (used by init and cal)\r\n");
		} else if (!strcmp(line, "cal") || !strncmp(line, "cal ", 4)) {
			uint32_t m = init_cal_mask;
			if (line[3] == ' ' && parse_mask(line + 4, init_cal_mask, DEFAULT_INIT_CALS, 0, &m))
				continue;
			cal_once(m);
		} else if (!strncmp(line, "track", 5)) {
			uint32_t m;
			if (line[5] == ' ' && !parse_mask(line + 6, track_cal_mask, 0, 1, &m))
				track_set(m);
			cprintf("tracking mask "); print_mask(track_cal_mask, 1); cprintf("\r\n");
		} else if (!strcmp(line, "calstat")) {
			cal_status();
		} else if (!strncmp(line, "dcoff ", 6)) {
			dc_offset_mask = strtoul(line + 6, NULL, 16);
			if (talise_up)
				cprintf("ORx digital DC offset enable 0x%x: %s\r\n", dc_offset_mask,
					TALISE_setDigDcOffsetEn(&talDevice, dc_offset_mask) ? "API ERROR" : "ok");
		} else if (!strncmp(line, "orxoff ", 7)) {
			orx_window(strtoul(line + 7, NULL, 10));
		} else if (!strncmp(line, "trackrun ", 9)) {
			char *e, *e2;
			unsigned long secs = strtoul(line + 9, &e, 10), off = strtoul(e, &e2, 10);
			track_run(secs, off, strtoul(e2, NULL, 10));
		} else if (!strcmp(line, "orxlo rf")) {
			orx_lo(0, 0);
		} else if (!strncmp(line, "orxlo aux ", 10)) {
			orx_lo(1, strtol(line + 10, NULL, 10));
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
