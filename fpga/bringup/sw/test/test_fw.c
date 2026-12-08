/*
 * Host test of the bring-up firmware against the emulator in emu.c:
 *   make -C fpga/bringup/sw/test
 * Checks the AD9528 register programming against the values derived from ADI no-OS, the FRU
 * parser, and that the self-test reports PASS on a good board and FAIL on injected faults.
 */
#include <stdio.h>
#include <string.h>
#include "emu.h"

#define main fw_main
#include "../src/main.c"
#undef main

static int failures;
#define EXPECT(cond, ...) do { if (!(cond)) { failures++; printf("TEST FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void boot(void)
{
	emu_reset();
	fmc_init();
	spi_init();
	iic_init();
	clk_cfg.dev_clk_hz = 245760000u;
	clk_cfg.sysref_hz = 960000u;
}

static void test_ad9528_regs(void)
{
	static const struct { uint16_t a; uint8_t v; } exp[] = {
		{0x100, 0x01}, {0x101, 0x00}, {0x104, 0x04}, {0x105, 0x00},
		{0x106, 0x0A}, {0x107, 0x13},                 /* CP 5 uA, normal, auto-tristate off */
		{0x108, 0x2B}, {0x109, 0x00}, {0x10A, 0x08},  /* PLL1_CTRL 0x08002B */
		{0x200, 0xE6}, {0x201, 0x87}, {0x202, 0x03}, {0x204, 0x03},
		{0x205, 0x3A}, {0x206, 0x00}, {0x207, 0x01}, {0x208, 0x09},
		{0x327, 0x00}, {0x328, 0x00}, {0x329, 0x04},  /* OUT13 LVDS, VCO, /5 = 245.76 MHz */
		{0x303, 0x00}, {0x304, 0x00}, {0x305, 0x04},  /* OUT1 */
		{0x324, 0x40}, {0x309, 0x40},                 /* OUT12 / OUT3 from the SYSREF generator */
		{0x501, 0xF5}, {0x502, 0x0F},                 /* power down all other outputs */
		{0x400, 0x40}, {0x401, 0x00},                 /* K = 64 -> 960 kHz */
		{0x402, 0x00}, {0x403, 0x91},                 /* internal, continuous, requested */
		{0x500, 0x10}, {0x505, 0x01}, {0x506, 0x07}, {0x507, 0x0C},
	};
	uint32_t id;
	unsigned i;
	boot();
	EXPECT(ad9528_reset_and_id(&id) == 0, "chip id 0x%08x", (unsigned)id);
	EXPECT(ad9528_setup(&clk_cfg) == 0, "setup");
	for (i = 0; i < sizeof(exp) / sizeof(exp[0]); i++)
		EXPECT(emu_ad9528_reg(exp[i].a) == exp[i].v, "AD9528 reg 0x%03x = 0x%02x, expected 0x%02x",
		       exp[i].a, emu_ad9528_reg(exp[i].a), exp[i].v);
	EXPECT(ad9528_dev_clk_hz() == 245760000u, "dev clk %u", (unsigned)ad9528_dev_clk_hz());
	EXPECT(ad9528_sysref_hz() == 960000u, "sysref %u", (unsigned)ad9528_sysref_hz());

	clk_cfg.dev_clk_hz = 122880000u;
	EXPECT(ad9528_setup(&clk_cfg) == 0, "setup 122.88");
	EXPECT(emu_ad9528_reg(0x329) == 9, "divider for 122.88 MHz = 10");
}

static void test_fru(void)
{
	uint8_t img[256];
	emu_build_fru(img);
	EXPECT(fru_parse(img, 256, 1) == 0, "valid FRU");
	img[20] ^= 1;
	EXPECT(fru_parse(img, 256, 0) == -3, "corrupt board area detected");
	img[0] = 0xFF;
	EXPECT(fru_parse(img, 256, 0) == -1, "blank EEPROM detected");
}

static void test_selftest(const char *name, void (*inject)(void), int expect_fail, int expect_warn_max)
{
	printf("\n######## scenario: %s\n", name);
	boot();
	if (inject)
		inject();
	run_all(1);
	EXPECT((results_fail() > 0) == expect_fail, "%s: %d failures", name, results_fail());
	EXPECT(results_warn() <= expect_warn_max, "%s: %d warnings", name, results_warn());
	if (!expect_fail)
		EXPECT((emu.leds & 0x3E) == 0x3E, "%s: LEDs 0x%02x", name, (unsigned)emu.leds);
}

static void no_ad9378(void) { emu.ad9378_dead = 1; }
static void no_ad9528(void) { emu.ad9528_dead = 1; }
static void gpio_short(void) { emu.gpio_stuck_mask = 1u << 7; emu.gpio_stuck_val = 0; }
static void sysref_req_open(void) { emu.sysref_req_broken = 1; }
static void no_fru(void) { emu.fru_present = 0; }

int main(void)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	test_ad9528_regs();
	test_fru();
	/* good board: only the PLL1 (no REFA) warning */
	test_selftest("good board", NULL, 0, 1);
	test_selftest("FMC card without FRU EEPROM", no_fru, 0, 2);
	test_selftest("AD9378 SPI dead", no_ad9378, 1, 9);
	test_selftest("AD9528 SPI dead", no_ad9528, 1, 9);
	test_selftest("GPIO_7 stuck low", gpio_short, 1, 9);
	test_selftest("SYSREF_REQ open", sysref_req_open, 1, 9);
	/* console commands must not crash */
	boot();
	{
		char c1[] = "freq", c2[] = "r adrv 0x4", c3[] = "dump clk 0x3 4", c4[] = "pin 26 1",
		     c5[] = "pins", c6[] = "clk 122.88 480", c7[] = "sysref pulse 8", c8[] = "i2c", c9[] = "help",
		     c10[] = "gate 100", c11[] = "info", c12[] = "w clk 0x00F 1", c13[] = "bogus";
		char *cmds[] = {c1, c2, c3, c4, c5, c6, c7, c8, c9, c10, c11, c12, c13};
		unsigned i;
		for (i = 0; i < sizeof(cmds) / sizeof(cmds[0]); i++) {
			printf("bringup> %s\n", cmds[i]);
			cmd(cmds[i]);
		}
		EXPECT(ad9528_sysref_hz() == 480000u, "sysref 480 kHz -> %u", (unsigned)ad9528_sysref_hz());
	}
	printf("\n%s (%d failures)\n", failures ? "TESTS FAILED" : "ALL TESTS PASSED", failures);
	return failures != 0;
}
