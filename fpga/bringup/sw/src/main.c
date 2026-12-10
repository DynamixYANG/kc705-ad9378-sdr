/*
 * KC705 + AD9378 hardware bring-up firmware (MicroBlaze, standalone BSP).
 *
 * At boot it runs the full self-test once ("all") and then offers a console on the KC705
 * USB-UART (115200 8N1). Type "help" for the commands.
 */
#include <stdlib.h>
#include <string.h>
#include "board.h"
#include "spi.h"
#include "iic.h"
#include "board_i2c.h"
#include "ad9528.h"
#include "ad9378.h"
#include "lcd.h"

#define FW_VERSION "0.2"

static struct ad9528_cfg clk_cfg = {
	.dev_clk_hz = 245760000u,  /* AD9378 device clock = FPGA GTX reference */
	.sysref_hz = 960000u,      /* 61.44 MHz / 64, divides any LMFC that is a multiple of 960 kHz */
};

static char msg[96];

/* ------------------------------------------------------------------ LCD status
 * line 1: AD9528   "9528 P1:-- P2:LK"   LK = PLL locked, -- = not locked; "9528 SPI FAIL"
 * line 2: AD9378 SPI and self-test totals  "9378 OK   F0 W1"  (F = failures, W = warnings)
 * Line 1 is refreshed every 0.5 s from the AD9528 while the console is idle. */
enum { ST_UNTESTED = -1, ST_FAIL = 0, ST_OK = 1 };
static int st_clk = ST_UNTESTED, st_ad9378 = ST_UNTESTED, have_lcd;

/* Mirror of the LCD on the console: read the text back from the LCD block, so what is printed
 * is what the hardware drives onto the panel. */
static void lcd_print(void)
{
	char t[33];
	lcd_read(t);
	cprintf("  LCD +----------------+\r\n");
	cprintf("      |%.16s|\r\n", t);
	cprintf("      |%.16s|\r\n", t + 16);
	cprintf("      +----------------+\r\n");
}

/* print the mirror when the panel text changed (always when idle == 0, the end of a self-test);
 * idle = 1: the console prompt is on screen and is reprinted */
static void lcd_mirror(int idle)
{
	static char last[33];
	char t[33];
	if (!have_lcd)
		return;
	lcd_read(t);
	if (idle && !memcmp(t, last, 33))
		return;
	memcpy(last, t, 33);
	cprintf(idle ? "\r\n" : "");
	lcd_print();
	if (idle)
		cprintf("bringup> ");
}

static void lcd_status(int read_pll)
{
	static uint32_t rb;
	char l[24];
	if (!have_lcd)
		return;
	if (st_clk == ST_UNTESTED)
		lcd_line(0, "9528 --");
	else if (st_clk == ST_FAIL)
		lcd_line(0, "9528 SPI FAIL");
	else {
		if (read_pll && ad9528_readback(&rb))
			rb = 0;
		csprintf(l, "9528 P1:%s P2:%s", (rb & AD9528_RB_PLL1_LOCKED) ? "LK" : "--",
			 (rb & AD9528_RB_PLL2_LOCKED) ? "LK" : "--");
		lcd_line(0, l);
	}
	csprintf(l, "9378 %-4s F%d W%d", st_ad9378 == ST_OK ? "OK" : st_ad9378 == ST_FAIL ? "FAIL" : "--",
		 results_fail(), results_warn());
	lcd_line(1, l);
}

/* ------------------------------------------------------------------ helpers */
static uint32_t ppm_off(uint32_t meas, uint32_t want)
{
	uint32_t d = meas > want ? meas - want : want - meas;
	if (want == 0)
		return meas ? 0xFFFFFFFFu : 0;
	return (uint32_t)((uint64_t)d * 1000000u / want);
}

static void fmt_hz(char *out, uint32_t hz)
{
	/* small local formatter so result() lines can carry a frequency */
	char tmp[16];
	int i = 0, j;
	uint32_t mhz = hz / 1000000u, frac = hz % 1000000u;
	do {
		tmp[i++] = (char)('0' + mhz % 10);
		mhz /= 10;
	} while (mhz);
	for (j = 0; j < i; j++)
		out[j] = tmp[i - 1 - j];
	out[i++] = '.';
	for (j = 5; j >= 0; j--) {
		out[i + j] = (char)('0' + frac % 10);
		frac /= 10;
	}
	strcpy(out + i + 6, " MHz");
}

static int check_freq(const char *name, uint32_t meas, uint32_t want, uint32_t tol_ppm, int fail_is_warn)
{
	char a[24], b[24];
	uint32_t ppm = ppm_off(meas, want);
	fmt_hz(a, meas);
	fmt_hz(b, want);
	strcpy(msg, a);
	strcat(msg, " (expect ");
	strcat(msg, b);
	strcat(msg, ")");
	if (ppm <= tol_ppm) {
		result(R_PASS, name, msg);
		return 0;
	}
	result(fail_is_warn ? R_WARN : R_FAIL, name, msg);
	return -1;
}

static void print_freqs(const uint32_t hz[FC_NUM_CHANNELS])
{
	int ch;
	for (ch = 0; ch < FC_NUM_CHANNELS; ch++) {
		cprintf("    %d %-36s ", ch, fc_name(ch));
		if (hz[ch])
			print_hz(hz[ch]);
		else
			cprintf("   -- no clock --");
		cprintf("\r\n");
	}
}

static const char *line_name(int bit)
{
	static const char *const names[] = {
		"AD9378_RESETB", "AD9378_TEST", "TX1_ENABLE", "TX2_ENABLE", "RX1_ENABLE", "RX2_ENABLE",
		"AD9528_SYSREF_REQ", "AD9528_RESETB"};
	if (bit == 19)
		return "AD9378_GPINT";
	if (bit >= 20 && bit <= 27)
		return names[bit - 20];
	return "AD9378_GPIO";
}

static void print_lines(void)
{
	uint32_t in = fmc_read(), drv = fmc_driven(), m = misc_read(), mo = misc_out();
	int b;
	for (b = 19; b < 28; b++)
		cprintf("    %-18s %s %u\r\n", line_name(b), (drv >> b) & 1 ? "out" : "in ", (unsigned)((in >> b) & 1));
	cprintf("    AD9378_GPIO[18:0]  %s 0x%05x\r\n", (drv & FMC_AD9378_GPIO_MASK) ? "out" : "in ",
		(unsigned)(in & FMC_AD9378_GPIO_MASK));
	cprintf("    JESD SYNCOUTB0 (tx_sync)   in  %u\r\n", (unsigned)(m & MISC_I_TX_SYNC ? 1 : 0));
	cprintf("    JESD SYNCOUTB1 (tx_sync_1) in  %u\r\n", (unsigned)(m & MISC_I_TX_SYNC_1 ? 1 : 0));
	cprintf("    JESD SYNCINB0  (rx_sync)   out %u\r\n", (unsigned)(mo & MISC_O_RX_SYNC ? 1 : 0));
	cprintf("    JESD SYNCINB1  (rx_os_sync) out %u\r\n", (unsigned)(mo & MISC_O_RX_OS_SYNC ? 1 : 0));
	cprintf("    Si5324 INT                 in  %u\r\n", (unsigned)(m & MISC_I_SI5324_INT ? 1 : 0));
}

static void print_info(void)
{
	uint32_t up_lo = reg_rd(FC_BASE + FC_UPTIME_LO);
	uint32_t up_hi = reg_rd(FC_BASE + FC_UPTIME_HI);
	uint64_t up = ((uint64_t)up_hi << 32) | up_lo;
	cprintf("  firmware %s, bitstream built ", FW_VERSION);
	print_build_time(reg_rd(FC_BASE + FC_BUILD_TIME));
	cprintf(" (USR_ACCESS 0x%08x)\r\n", (unsigned)reg_rd(FC_BASE + FC_BUILD_TIME));
	cprintf("  uptime %u s, DIP/buttons 0x%03x, frequency gate %u ms\r\n",
		(unsigned)(up / 100000000u), (unsigned)switches_read(), (unsigned)fc_gate_ms());
}

/* ------------------------------------------------------------------ test steps */
static int step_platform(void)
{
	int r = fc_check();
	cprintf("\r\n[1] FPGA platform\r\n");
	if (r) {
		cprintf("    frequency counter block check failed (%d)\r\n", r);
		result(R_FAIL, "AXI register access (bring-up block ID/scratch)", NULL);
		return -1;
	}
	result(R_PASS, "AXI register access (bring-up block ID/scratch)", NULL);
	print_info();
	return 0;
}

static void step_board_i2c(int verbose)
{
	int r;
	cprintf("\r\n[2] KC705 I2C bus and FMC card identity\r\n");
	if (iic_mux_select(0)) {
		result(R_FAIL, "PCA9548 I2C mux @0x74", "no ACK");
		return;
	}
	result(R_PASS, "PCA9548 I2C mux @0x74", NULL);
	if (verbose)
		i2c_scan();
	result(si570_present() ? R_PASS : R_WARN, "Si570 USER_CLOCK @0x5D", NULL);
	r = si5324_check();
	result(r == 0 ? R_PASS : R_WARN, "Si5324 identity", NULL);
	r = fmc_fru_read(verbose);
	result(r == 0 ? R_PASS : R_WARN, "FMC HPC FRU EEPROM",
	       r == 0 ? NULL : "card I2C/EEPROM not readable; continue, the card may have no FRU");
}

static void step_clocks_board(void)
{
	uint32_t hz[FC_NUM_CHANNELS];
	cprintf("\r\n[3] Clock inputs before configuring the AD9528 (AD9528 held in reset)\r\n");
	if (fc_measure(hz)) {
		result(R_FAIL, "frequency counter", "gate never completed");
		return;
	}
	print_freqs(hz);
	check_freq("200 MHz SYSCLK (counter self-check)", hz[FC_CH_SYSCLK], 200000000u, 10, 0);
	check_freq("Si570 USER_CLOCK", hz[FC_CH_SI570], 156250000u, 200, 1);
	if (hz[FC_CH_FMC_REFCLK])
		result(R_INFO, "FMC GBTCLK1 already toggling with AD9528 in reset", "card may have another clock source");
}

static int step_ad9528(void)
{
	uint32_t id = 0;
	int r;
	char b[24];

	cprintf("\r\n[4] AD9528 clock chip (SPI CS1)\r\n");
	r = ad9528_reset_and_id(&id);
	cprintf("    chip ID regs 0x006..0x003 = 0x%08x (expect 0x..00FF05)\r\n", (unsigned)id);
	if (r) {
		st_clk = ST_FAIL;
		result(R_FAIL, "AD9528 SPI read of chip ID",
		       id == 0 || id == 0xFFFFFFFFu ? "MISO stuck: check SPI wiring, CS1, card power, VADJ = 2.5 V" : "unexpected ID");
		return -1;
	}
	result(R_PASS, "AD9528 SPI read of chip ID", NULL);
	st_clk = ST_OK;

	fmt_hz(b, clk_cfg.dev_clk_hz);
	cprintf("    configuring: VCXO 122.88 MHz, PLL2 VCO 3686.4 MHz, device clock %s\r\n", b);
	r = ad9528_setup(&clk_cfg);
	ad9528_print_status();
	if (r == -3) {
		result(R_FAIL, "AD9528 configuration", "SPI error");
		return -1;
	}
	if (r == -1) {
		result(R_FAIL, "AD9528 VCXO", "VCXO not detected");
		return -1;
	}
	result(r == 0 ? R_PASS : R_FAIL, "AD9528 PLL2 lock", NULL);
	{
		uint32_t rb = 0;
		ad9528_readback(&rb);
		result((rb & AD9528_RB_PLL1_LOCKED) ? R_PASS : R_WARN, "AD9528 PLL1 lock",
		       (rb & AD9528_RB_PLL1_LOCKED) ? NULL : "no REFA reference; VCXO free-runs, fine for bring-up");
	}
	leds_set(LED_CLK, r == 0);
	return r;
}

static void step_clocks_card(void)
{
	uint32_t hz[FC_NUM_CHANNELS];
	int ok_ref, ok_sr;
	cprintf("\r\n[5] AD9528 outputs measured in the FPGA\r\n");
	if (fc_measure(hz)) {
		result(R_FAIL, "frequency counter", "gate never completed");
		return;
	}
	print_freqs(hz);
	/* VCXO accuracy is the limit when PLL1 is not locked to a reference */
	ok_ref = check_freq("FPGA_REF_CLK on FMC GBTCLK1 (GTX refclk)", hz[FC_CH_FMC_REFCLK], ad9528_dev_clk_hz(), 100, 0) == 0;
	ok_sr = check_freq("FPGA SYSREF on FMC LA00_CC (continuous)", hz[FC_CH_FMC_SYSREF], ad9528_sysref_hz(), 100, 0) == 0;
	leds_set(LED_REFCLK, ok_ref);
	leds_set(LED_SYSREF, ok_sr);
}

static int step_sysref_request(void)
{
	uint32_t t0, t1;
	cprintf("\r\n[6] SYSREF_REQUEST line: 4-pulse N-shot triggered from the FPGA pin\r\n");
	if (ad9528_sysref_nshot_pin(4)) {
		result(R_FAIL, "AD9528 SYSREF N-shot setup", "SPI error");
		return -1;
	}
	fmc_write(FMC_AD9528_SYSREF_REQ, 0);
	delay_ms(5);
	t0 = fc_total(FC_CH_FMC_SYSREF);
	fmc_write(FMC_AD9528_SYSREF_REQ, FMC_AD9528_SYSREF_REQ);
	delay_ms(5);
	fmc_write(FMC_AD9528_SYSREF_REQ, 0);
	delay_ms(5);
	t1 = fc_total(FC_CH_FMC_SYSREF);
	cprintf("    SYSREF edges seen by the FPGA: %u\r\n", (unsigned)(t1 - t0));
	result((t1 - t0) == 4 ? R_PASS : R_FAIL, "SYSREF_REQUEST -> AD9528 -> FPGA SYSREF (expect 4 edges)",
	       (t1 - t0) == 0 ? "no pulse: check FMC D27 LA26_N SYSREF_REQUEST" : NULL);
	/* back to continuous for the rest of the session */
	ad9528_sysref_continuous();
	return (t1 - t0) == 4 ? 0 : -1;
}

static int step_ad9378(void)
{
	struct ad9378_id id;
	int fails;
	cprintf("\r\n[7] AD9378 transceiver (SPI CS0): reset, 4-wire SPI setup, Talise SPI verification\r\n");
	memset(&id, 0, sizeof(id));
	ad9378_reset();
	fails = ad9378_spi_verify(&id);
	if (fails) {
		st_ad9378 = ST_FAIL;
		result(R_FAIL, "AD9378 SPI read/write verification",
		       "check RESETB (H10), CS0 (D14), SPI wiring, card supplies");
		leds_set(LED_SPI, 0);
		return -1;
	}
	result(R_PASS, "AD9378 SPI read/write verification", NULL);
	st_ad9378 = ST_OK;
	result(id.product_id == 3 ? R_PASS : R_WARN, "AD9378 product ID = 3 (AD9378-2 Tx/ORx)",
	       ad9378_product_name(id.product_id));
	result(id.silicon_rev >= 0xB1 ? R_PASS : R_WARN, "AD9378 silicon revision >= 0xB1", NULL);
	leds_set(LED_SPI, 1);
	return 0;
}

static void step_ad9378_gpio(void)
{
	int32_t e;
	cprintf("\r\n[8] AD9378 GPIO_0..18 <-> FPGA wiring (Talise SPI bit-bang mode)\r\n");
	e = ad9378_gpio_loop_test();
	if (e < 0) {
		result(R_FAIL, "AD9378 GPIO test", "SPI error");
		return;
	}
	if (e == 0) {
		result(R_PASS, "AD9378 GPIO_0..18 both directions", NULL);
		return;
	}
	if (e == 0x7FFFF)
		result(R_WARN, "AD9378 GPIO test: no bit follows",
		       "GPIO bit-bang may need the device clock / full init; not proof of a wiring fault");
	else {
		csprintf(msg, "bad bits 0x%05x (bit n = GPIO_n, see constr/fmc_ad9378.xdc)", (unsigned)e);
		result(R_FAIL, "AD9378 GPIO wiring", msg);
	}
}

static void step_lines(void)
{
	cprintf("\r\n[9] Static control and JESD SYNC lines (levels for reference)\r\n");
	print_lines();
	if (fmc_read() & FMC_AD9378_TEST)
		result(R_FAIL, "AD9378 TEST pin reads high", "must be low in operation");
}

static void run_all(int verbose)
{
	int clk_ok;
	results_reset();
	st_clk = st_ad9378 = ST_UNTESTED;
	if (have_lcd) {
		lcd_line(0, "self-test ...");
		lcd_line(1, "");
	}
	leds_set(LED_CLK | LED_SPI | LED_REFCLK | LED_SYSREF | LED_PASS, 0);
	cprintf("\r\n===== KC705 + AD9378 bring-up self-test =====\r\n");
	if (step_platform())
		goto out;
	step_board_i2c(verbose);
	step_clocks_board();
	clk_ok = step_ad9528() == 0;
	if (clk_ok) {
		step_clocks_card();
		step_sysref_request();
	}
	if (step_ad9378() == 0)
		step_ad9378_gpio();
	step_lines();
out:
	cprintf("\r\n===== %d passed, %d failed, %d warnings: %s =====\r\n", results_pass(), results_fail(),
		results_warn(), results_fail() ? "FAIL" : "PASS");
	leds_set(LED_PASS, results_fail() == 0);
	lcd_status(1);
	lcd_mirror(0);
}

/* ------------------------------------------------------------------ console */
static void help(void)
{
	cprintf(
	"commands:\r\n"
	"  all [v]               full self-test (v = verbose: I2C scan, EEPROM dump)\r\n"
	"  info                  build time, uptime, switches\r\n"
	"  freq [n]              measure all clock inputs n times (any key stops)\r\n"
	"  gate <ms>             frequency gate time (default 1000 ms)\r\n"
	"  clk [MHz] [sysrefkHz] reset + configure AD9528 (default 245.76 MHz, 960 kHz)\r\n"
	"  clkstat               AD9528 lock status\r\n"
	"  sysref cont|pulse [n] continuous SYSREF, or n-pulse (1,2,4,6,8) via SYSREF_REQ pin\r\n"
	"  adrv                  reset AD9378 and run the SPI verification\r\n"
	"  gpiotest              AD9378 GPIO_0..18 wiring test\r\n"
	"  r adrv|clk <addr>     SPI register read\r\n"
	"  w adrv|clk <addr> <v> SPI register write\r\n"
	"  dump adrv|clk <addr> <n>  read n registers\r\n"
	"  pins                  show FMC control / SYNC line levels\r\n"
	"  pin <bit> 0|1|z       drive gpio_fmc bit (19..27, see rtl/system_top.v) or release it\r\n"
	"  sync <0|1>            drive JESD SYNCINB0/1 (rx_sync, rx_os_sync)\r\n"
	"  i2c                   scan all PCA9548 channels\r\n"
	"  fru                   read FMC FRU EEPROM\r\n"
	"  si5324                Si5324 identity / status\r\n"
	"  lcd [init]            show the 16x2 LCD text (mirror); init = re-initialise the panel\r\n");
}

static int parse_dev(const char *s)
{
	if (!s)
		return -1;
	if (!strcmp(s, "adrv") || !strcmp(s, "ad9378") || !strcmp(s, "0"))
		return SPI_CS_AD9378;
	if (!strcmp(s, "clk") || !strcmp(s, "ad9528") || !strcmp(s, "1"))
		return SPI_CS_AD9528;
	return -1;
}

static uint32_t parse_num(const char *s, uint32_t dflt)
{
	return s ? (uint32_t)strtoul(s, NULL, 0) : dflt;
}

/* "245.76" -> 245760000 (MHz with up to 6 decimals) */
static uint32_t parse_mhz(const char *s, uint32_t dflt)
{
	uint32_t ip = 0, fp = 0, scale = 1000000u;
	if (!s)
		return dflt;
	while (*s >= '0' && *s <= '9')
		ip = ip * 10 + (uint32_t)(*s++ - '0');
	if (*s == '.') {
		s++;
		while (*s >= '0' && *s <= '9' && scale > 1) {
			scale /= 10;
			fp += (uint32_t)(*s++ - '0') * scale;
		}
	}
	return ip * 1000000u + fp;
}

static void cmd(char *line)
{
	char *argv[6];
	int argc = 0;
	char *t = strtok(line, " \t");
	while (t && argc < 6) {
		argv[argc++] = t;
		t = strtok(NULL, " \t");
	}
	for (; argc < 6; argc++)
		argv[argc] = NULL;
	if (!argv[0])
		return;

	if (!strcmp(argv[0], "help") || !strcmp(argv[0], "?")) {
		help();
	} else if (!strcmp(argv[0], "all")) {
		run_all(argv[1] != NULL);
	} else if (!strcmp(argv[0], "info")) {
		print_info();
	} else if (!strcmp(argv[0], "freq")) {
		uint32_t hz[FC_NUM_CHANNELS], n = parse_num(argv[1], 1), i;
		for (i = 0; i < n; i++) {
			if (fc_measure(hz)) {
				cprintf("  gate timeout\r\n");
				break;
			}
			print_freqs(hz);
			cprintf("\r\n");
			if (uart_key_pressed())
				break;
		}
	} else if (!strcmp(argv[0], "gate")) {
		fc_set_gate_ms(parse_num(argv[1], 1000));
		cprintf("  gate %u ms\r\n", (unsigned)fc_gate_ms());
	} else if (!strcmp(argv[0], "clk")) {
		uint32_t id;
		clk_cfg.dev_clk_hz = parse_mhz(argv[1], clk_cfg.dev_clk_hz);
		clk_cfg.sysref_hz = parse_num(argv[2], clk_cfg.sysref_hz / 1000u) * 1000u;
		if (ad9528_reset_and_id(&id)) {
			cprintf("  AD9528 chip ID mismatch: 0x%08x\r\n", (unsigned)id);
			st_clk = ST_FAIL;
			lcd_status(0);
			return;
		}
		st_clk = ST_OK;
		cprintf("  AD9528 setup: %d (0 = PLL2 locked); device clock ", ad9528_setup(&clk_cfg));
		print_hz(ad9528_dev_clk_hz());
		cprintf(", SYSREF %u Hz\r\n", (unsigned)ad9528_sysref_hz());
		ad9528_print_status();
	} else if (!strcmp(argv[0], "clkstat")) {
		ad9528_print_status();
	} else if (!strcmp(argv[0], "sysref")) {
		if (argv[1] && !strcmp(argv[1], "pulse")) {
			uint32_t n = parse_num(argv[2], 4), t0;
			if (ad9528_sysref_nshot_pin(n)) {
				cprintf("  n must be 1, 2, 4, 6 or 8\r\n");
				return;
			}
			t0 = fc_total(FC_CH_FMC_SYSREF);
			fmc_write(FMC_AD9528_SYSREF_REQ, FMC_AD9528_SYSREF_REQ);
			delay_ms(5);
			fmc_write(FMC_AD9528_SYSREF_REQ, 0);
			delay_ms(5);
			cprintf("  SYSREF edges at the FPGA: %u (AD9528 stays in pin-request N-shot mode)\r\n",
				(unsigned)(fc_total(FC_CH_FMC_SYSREF) - t0));
		} else {
			cprintf("  continuous SYSREF: %d\r\n", ad9528_sysref_continuous());
		}
	} else if (!strcmp(argv[0], "adrv")) {
		struct ad9378_id id;
		ad9378_reset();
		cprintf("  %d failed checks\r\n", ad9378_spi_verify(&id));
	} else if (!strcmp(argv[0], "gpiotest")) {
		int32_t e = ad9378_gpio_loop_test();
		cprintf("  result: %d (0 = pass, else mismatch mask 0x%05x)\r\n", (int)(e < 0 ? e : (e != 0)), (unsigned)(e < 0 ? 0 : e));
	} else if (!strcmp(argv[0], "r") || !strcmp(argv[0], "dump")) {
		int dev = parse_dev(argv[1]);
		uint32_t a = parse_num(argv[2], 0), n = !strcmp(argv[0], "r") ? 1 : parse_num(argv[3], 16), i;
		uint8_t v;
		if (dev < 0 || !argv[2]) {
			cprintf("  usage: r adrv|clk <addr>\r\n");
			return;
		}
		for (i = 0; i < n; i++) {
			int e = spi_reg_read((unsigned)dev, (uint16_t)(a + i), &v);
			cprintf("  0x%04x = 0x%02x%s\r\n", (unsigned)(a + i), v, e ? " (SPI error)" : "");
		}
	} else if (!strcmp(argv[0], "w")) {
		int dev = parse_dev(argv[1]);
		if (dev < 0 || !argv[3]) {
			cprintf("  usage: w adrv|clk <addr> <val>\r\n");
			return;
		}
		cprintf("  %d\r\n", spi_reg_write((unsigned)dev, (uint16_t)parse_num(argv[2], 0), (uint8_t)parse_num(argv[3], 0)));
	} else if (!strcmp(argv[0], "pins")) {
		print_lines();
	} else if (!strcmp(argv[0], "pin")) {
		uint32_t bit = parse_num(argv[1], 99), m;
		if (bit > 27 || !argv[2]) {
			cprintf("  usage: pin <0..27> 0|1|z\r\n");
			return;
		}
		m = 1u << bit;
		if (argv[2][0] == 'z') {
			fmc_drive(m, 0);
		} else {
			fmc_write(m, argv[2][0] == '1' ? m : 0);
			fmc_drive(m, 1);
		}
		cprintf("  %s (bit %u) reads %u\r\n", line_name((int)bit), (unsigned)bit, (unsigned)((fmc_read() >> bit) & 1));
	} else if (!strcmp(argv[0], "sync")) {
		uint32_t v = parse_num(argv[1], 0) ? (MISC_O_RX_SYNC | MISC_O_RX_OS_SYNC) : 0;
		misc_write(MISC_O_RX_SYNC | MISC_O_RX_OS_SYNC, v);
		print_lines();
	} else if (!strcmp(argv[0], "i2c")) {
		i2c_scan();
	} else if (!strcmp(argv[0], "fru")) {
		fmc_fru_read(1);
	} else if (!strcmp(argv[0], "si5324")) {
		si5324_check();
	} else if (!strcmp(argv[0], "lcd")) {
		have_lcd = lcd_present() == 0;
		if (!have_lcd) {
			cprintf("  LCD block not found at 0x%08x\r\n", (unsigned)LCD_BASE);
			return;
		}
		if (argv[1] && !strcmp(argv[1], "init")) {
			lcd_reinit();
			lcd_status(1);
		}
		lcd_print();
	} else {
		cprintf("  unknown command, type help\r\n");
	}
}

int main(void)
{
	static char line[80];
	uint32_t last = 0;

	setvbuf(stdout, NULL, _IONBF, 0);
	fmc_init();
	spi_init();
	iic_init();
	leds_set(LED_ALIVE, 1);
	cprintf("\r\n\r\nKC705 + AD9378 bring-up firmware %s\r\n", FW_VERSION);
	have_lcd = lcd_present() == 0;
	if (!have_lcd)
		cprintf("LCD block not found at 0x%08x, LCD status disabled\r\n", (unsigned)LCD_BASE);

	run_all(0);
	help();
	for (;;) {
		cprintf("bringup> ");
		/* blink LED0 while waiting for input */
		while (!(reg_rd(UART_BASE + UART_STAT) & UART_STAT_RX_VALID)) {
			uint32_t now = ticks();
			if ((uint32_t)(now - last) > 500000u * TICKS_PER_US) {
				static int on;
				on = !on;
				leds_set(LED_ALIVE, on);
				last = now;
				lcd_status(1);   /* live AD9528 PLL state */
				lcd_mirror(1);   /* console copy when the text changed */
			}
		}
		uart_getline(line, sizeof(line));
		cmd(line);
	}
	return 0;
}
