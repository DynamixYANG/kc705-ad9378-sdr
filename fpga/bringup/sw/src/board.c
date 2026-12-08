/* KC705 bring-up firmware: register access, timing, console, GPIO, frequency counter, results. */
#include "board.h"
#include "xil_io.h"

uint32_t reg_rd(uint32_t addr) { return Xil_In32(addr); }
void reg_wr(uint32_t addr, uint32_t val) { Xil_Out32(addr, val); }

/* ------------------------------------------------------------------ time */
uint32_t ticks(void)
{
	return reg_rd(FC_BASE + FC_UPTIME_LO);
}

void delay_us(uint32_t us)
{
	uint32_t start = reg_rd(FC_BASE + FC_UPTIME_LO);
	uint32_t ticks = us * 100u;
	while ((uint32_t)(reg_rd(FC_BASE + FC_UPTIME_LO) - start) < ticks)
		;
}

void delay_ms(uint32_t ms)
{
	while (ms--)
		delay_us(1000);
}

/* ------------------------------------------------------------------ console */
int uart_getc_nb(void)
{
	if (reg_rd(UART_BASE + UART_STAT) & UART_STAT_RX_VALID)
		return (int)(reg_rd(UART_BASE + UART_RX_FIFO) & 0xFF);
	return -1;
}

int uart_key_pressed(void)
{
	return uart_getc_nb() >= 0;
}

int uart_getline(char *buf, int len)
{
	int n = 0;
	for (;;) {
		int c = uart_getc_nb();
		if (c < 0)
			continue;
		if (c == '\r' || c == '\n') {
			cprintf("\r\n");
			buf[n] = 0;
			return n;
		}
		if ((c == 8 || c == 127) && n > 0) {
			n--;
			cprintf("\b \b");
			fflush(stdout);
			continue;
		}
		if (c >= 32 && c < 127 && n < len - 1) {
			buf[n++] = (char)c;
			cprintf("%c", c);
			fflush(stdout);
		}
	}
}

/* ------------------------------------------------------------------ GPIO */
static uint32_t fmc_out_shadow;
static uint32_t fmc_tri_shadow;
static uint32_t misc_shadow;
static uint32_t led_shadow;

void fmc_init(void)
{
	/* same as the reset state in bd.tcl: AD9378/AD9528 held in reset, enables low, GPIO high-Z */
	fmc_out_shadow = 0;
	fmc_tri_shadow = ~FMC_OUTPUTS_DEFAULT;
	reg_wr(GPIO_FMC_BASE + GPIO_DATA, fmc_out_shadow);
	reg_wr(GPIO_FMC_BASE + GPIO_TRI, fmc_tri_shadow);
	misc_shadow = MISC_O_SI5324_RST_N | MISC_O_IIC_MUX_RST_N;
	reg_wr(GPIO_MISC_BASE + GPIO_DATA, misc_shadow);
	led_shadow = 0;
	reg_wr(GPIO_BD_BASE + GPIO_DATA, 0);
}

void fmc_write(uint32_t mask, uint32_t val)
{
	fmc_out_shadow = (fmc_out_shadow & ~mask) | (val & mask);
	reg_wr(GPIO_FMC_BASE + GPIO_DATA, fmc_out_shadow);
}

void fmc_drive(uint32_t mask, int drive)
{
	if (drive)
		fmc_tri_shadow &= ~mask;
	else
		fmc_tri_shadow |= mask;
	reg_wr(GPIO_FMC_BASE + GPIO_TRI, fmc_tri_shadow);
}

uint32_t fmc_read(void) { return reg_rd(GPIO_FMC_BASE + GPIO_DATA) & 0x0FFFFFFFu; }
uint32_t fmc_driven(void) { return ~fmc_tri_shadow & 0x0FFFFFFFu; }
uint32_t fmc_latch(void) { return fmc_out_shadow; }

void misc_write(uint32_t mask, uint32_t val)
{
	misc_shadow = (misc_shadow & ~mask) | (val & mask);
	reg_wr(GPIO_MISC_BASE + GPIO_DATA, misc_shadow);
}

uint32_t misc_out(void) { return misc_shadow; }
uint32_t misc_read(void) { return reg_rd(GPIO_MISC_BASE + GPIO2_DATA) & 0xFF; }

void leds_set(uint32_t mask, int on)
{
	if (on)
		led_shadow |= mask;
	else
		led_shadow &= ~mask;
	reg_wr(GPIO_BD_BASE + GPIO_DATA, led_shadow);
}

uint32_t switches_read(void) { return reg_rd(GPIO_BD_BASE + GPIO2_DATA) & 0x1FF; }

/* ------------------------------------------------------------------ frequency counter */
static const char *const fc_names[FC_NUM_CHANNELS] = {
	"FMC GBTCLK1 (AD9528 FPGA_REF_CLK)",
	"FMC GBTCLK0",
	"FMC SYSREF  (AD9528 FPGA_SYSREF)",
	"Si5324 out  (10GbE refclk)",
	"Si570 USER_CLOCK",
	"SMA_MGT_REFCLK",
	"USER_SMA_CLOCK",
	"SYSCLK 200 MHz (self-check)",
};

const char *fc_name(int ch) { return (ch >= 0 && ch < FC_NUM_CHANNELS) ? fc_names[ch] : "?"; }

int fc_check(void)
{
	uint32_t s;
	if (reg_rd(FC_BASE + FC_BLOCK_ID) != FC_BLOCK_ID_VALUE)
		return -1;
	if (reg_rd(FC_BASE + FC_DEVICE_ID) != FC_DEVICE_ID_VALUE)
		return -2;
	s = reg_rd(FC_BASE + FC_SCRATCH);
	reg_wr(FC_BASE + FC_SCRATCH, 0xA5C3965Au);
	if (reg_rd(FC_BASE + FC_SCRATCH) != 0xA5C3965Au)
		return -3;
	reg_wr(FC_BASE + FC_SCRATCH, ~0xA5C3965Au);
	if (reg_rd(FC_BASE + FC_SCRATCH) != ~0xA5C3965Au)
		return -3;
	reg_wr(FC_BASE + FC_SCRATCH, s);
	if (reg_rd(FC_BASE + FC_NUM_CH) != FC_NUM_CHANNELS)
		return -4;
	return 0;
}

void fc_set_gate_ms(uint32_t ms)
{
	uint32_t ref = reg_rd(FC_BASE + FC_REF_HZ);
	if (ms < 1)
		ms = 1;
	if (ms > 10000)
		ms = 10000;
	reg_wr(FC_BASE + FC_GATE_CYCLES, (uint32_t)((uint64_t)ref * ms / 1000u));
}

uint32_t fc_gate_ms(void)
{
	uint32_t ref = reg_rd(FC_BASE + FC_REF_HZ);
	return (uint32_t)((uint64_t)reg_rd(FC_BASE + FC_GATE_CYCLES) * 1000u / ref);
}

int fc_measure(uint32_t hz[FC_NUM_CHANNELS])
{
	uint32_t ref = reg_rd(FC_BASE + FC_REF_HZ);
	uint32_t gate = reg_rd(FC_BASE + FC_GATE_CYCLES);
	uint32_t g0 = reg_rd(FC_BASE + FC_GATE_COUNT);
	uint32_t start = reg_rd(FC_BASE + FC_UPTIME_LO);
	int ch;

	/* two gate ticks guarantee one complete gate that started after this call */
	while ((uint32_t)(reg_rd(FC_BASE + FC_GATE_COUNT) - g0) < 2u) {
		if ((uint32_t)(reg_rd(FC_BASE + FC_UPTIME_LO) - start) > 3u * gate)
			return -1;
	}
	for (ch = 0; ch < FC_NUM_CHANNELS; ch++)
		hz[ch] = (uint32_t)((uint64_t)reg_rd(FC_BASE + FC_FREQ(ch)) * ref / gate);
	return 0;
}

uint32_t fc_total(int ch) { return reg_rd(FC_BASE + FC_TOTAL(ch)); }

void print_hz(uint32_t hz)
{
	cprintf("%4u.%06u MHz", (unsigned)(hz / 1000000u), (unsigned)(hz % 1000000u));
}

void print_build_time(uint32_t t)
{
	/* USR_ACCESS TIMESTAMP format (UG470): ddddd_MMMM_yyyyyy_hhhhh_mmmmmm_ssssss */
	cprintf("20%02u-%02u-%02u %02u:%02u:%02u",
		   (unsigned)((t >> 17) & 0x3F), (unsigned)((t >> 23) & 0xF), (unsigned)((t >> 27) & 0x1F),
		   (unsigned)((t >> 12) & 0x1F), (unsigned)((t >> 6) & 0x3F), (unsigned)(t & 0x3F));
}

/* ------------------------------------------------------------------ results */
static int n_pass, n_fail, n_warn;

void results_reset(void) { n_pass = n_fail = n_warn = 0; }
int results_fail(void) { return n_fail; }
int results_warn(void) { return n_warn; }
int results_pass(void) { return n_pass; }

void result(enum result r, const char *name, const char *detail)
{
	static const char *const tag[] = {"PASS", "FAIL", "WARN", "INFO"};
	if (r == R_PASS)
		n_pass++;
	else if (r == R_FAIL)
		n_fail++;
	else if (r == R_WARN)
		n_warn++;
	cprintf("  [%s] %s%s%s\r\n", tag[r], name, detail ? ": " : "", detail ? detail : "");
}
