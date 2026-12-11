/* Minimal AD9528 bring-up driver, see ad9528.h for the origin of the register sequence. */
#include "ad9528.h"
#include "board.h"
#include "spi.h"

/* registers (ADI no-OS ad9528.h); multi-byte fields are little endian, lowest address = LSB */
#define REG_SERIAL_PORT_CONFIG    0x000
#define REG_SERIAL_PORT_CONFIG_B  0x001
#define REG_CHIP_ID               0x003   /* 4 bytes */
#define REG_IO_UPDATE             0x00F
#define REG_PLL1_REF_A_DIV        0x100   /* 2 */
#define REG_PLL1_REF_B_DIV        0x102   /* 2 */
#define REG_PLL1_FB_DIV           0x104   /* 2 */
#define REG_PLL1_CP_CTRL          0x106   /* 2 */
#define REG_PLL1_CTRL             0x108   /* 3 */
#define REG_PLL2_CP               0x200
#define REG_PLL2_FB_DIV_AB        0x201
#define REG_PLL2_CTRL             0x202
#define REG_PLL2_VCO_CTRL         0x203
#define REG_PLL2_VCO_DIV          0x204
#define REG_PLL2_LF_CTRL          0x205   /* 2 */
#define REG_PLL2_R1_DIV           0x207
#define REG_PLL2_N2_DIV           0x208
#define REG_CHANNEL_OUTPUT(ch)    (0x300 + 3 * (ch))   /* 3 */
#define REG_CHANNEL_SYNC          0x32A
#define REG_CHANNEL_SYNC_IGNORE   0x32B   /* 2 */
#define REG_SYSREF_K_DIV          0x400   /* 2 */
#define REG_SYSREF_CTRL           0x402   /* 2 */
#define REG_PD_EN                 0x500
#define REG_CHANNEL_PD_EN         0x501   /* 2 */
#define REG_STAT_MON0             0x505
#define REG_STAT_MON1             0x506
#define REG_STAT_PIN_EN           0x507
#define REG_READBACK              0x508   /* 2 */

#define CHIP_ID_MAGIC             0x00FF05u

/* SYSREF_CTRL fields */
#define SR_SOURCE_INTERNAL        (2u << 14)
#define SR_PATTERN(x)             ((uint32_t)(x) << 12)
#define SR_PATTERN_NSHOT          0
#define SR_PATTERN_CONTINUOUS     1
#define SR_PATTERN_STOP           3
#define SR_NSHOT(x)               ((uint32_t)(x) << 9)
#define SR_PATTERN_REQ            (1u << 8)
#define SR_REQUEST_BY_PIN         (1u << 7)
#define SR_TRIGGER(x)             ((uint32_t)(x) << 5)
#define SR_TRIGGER_LEVEL_HIGH     0
#define SR_TRIGGER_EDGE_RISING    2

/* outputs used on ADRV9009-W style cards (incl. AD9378-2CE01B) */
#define OUT_FPGA_REF_CLK   1
#define OUT_FPGA_SYSREF    3
#define OUT_DEV_SYSREF     12
#define OUT_DEV_CLK        13
#define SRC_VCO            0
#define SRC_SYSREF_VCO     2
#define DRIVER_LVDS        0

static uint32_t cur_dev_clk_hz, cur_sysref_hz;

int ad9528_write(uint16_t addr, uint8_t val) { return spi_reg_write(SPI_CS_AD9528, addr, val); }
int ad9528_read(uint16_t addr, uint8_t *val) { return spi_reg_read(SPI_CS_AD9528, addr, val); }

/* write an n-byte little-endian field, highest address first (as no-OS ad9528_spi_write_n) */
static int wr_n(uint16_t addr, unsigned n, uint32_t val)
{
	int i, ret = 0;
	for (i = (int)n - 1; i >= 0; i--)
		ret |= ad9528_write((uint16_t)(addr + i), (uint8_t)(val >> (8 * i)));
	return ret;
}

static int rd_n(uint16_t addr, unsigned n, uint32_t *val)
{
	int i, ret = 0;
	uint8_t b;
	*val = 0;
	for (i = (int)n - 1; i >= 0; i--) {
		ret |= ad9528_read((uint16_t)(addr + i), &b);
		*val = (*val << 8) | b;
	}
	return ret;
}

static int io_update(void) { return ad9528_write(REG_IO_UPDATE, 0x01); }

int ad9528_readback(uint32_t *rb) { return rd_n(REG_READBACK, 2, rb); }

static int poll_readback(uint32_t mask, uint32_t want, unsigned timeout_ms)
{
	uint32_t rb = 0;
	while (timeout_ms--) {
		if (ad9528_readback(&rb) == 0 && (rb & mask) == want)
			return 0;
		delay_ms(1);
	}
	return -1;
}

int ad9528_reset_and_id(uint32_t *chip_id)
{
	int ret = 0;

	gpio_set(G_AD9528_RESETB, 0);
	delay_ms(100);
	gpio_set(G_AD9528_RESETB, G_AD9528_RESETB);
	delay_ms(100);
	/* soft reset (bits 0 and 7), SDO active for 4-wire SPI (bits 3 and 4) */
	ret |= ad9528_write(REG_SERIAL_PORT_CONFIG, 0x81 | 0x18);
	delay_ms(100);
	ret |= ad9528_write(REG_SERIAL_PORT_CONFIG_B, 0x00);
	delay_ms(10);
	ret |= ad9528_write(REG_SERIAL_PORT_CONFIG_B, 0x20);   /* read buffered registers */
	ret |= io_update();
	ret |= rd_n(REG_CHIP_ID, 4, chip_id);
	if (ret)
		return -2;
	return ((*chip_id & 0xFFFFFFu) == CHIP_ID_MAGIC) ? 0 : -1;
}

static uint32_t div_round(uint32_t num, uint32_t den) { return (num + den / 2) / den; }

int ad9528_setup(const struct ad9528_cfg *cfg)
{
	uint32_t ch_div, k_div, sysref_ctrl, active;
	int ret = 0;

	ch_div = div_round(AD9528_CHAN_SRC_HZ, cfg->dev_clk_hz);
	if (ch_div < 1)
		ch_div = 1;
	if (ch_div > 256)
		ch_div = 256;
	k_div = div_round(AD9528_SYSREF_SRC_HZ, cfg->sysref_hz);
	if (k_div < 1)
		k_div = 1;
	if (k_div > 65535)
		k_div = 65535;
	cur_dev_clk_hz = div_round(AD9528_CHAN_SRC_HZ, ch_div);
	cur_sysref_hz = div_round(AD9528_SYSREF_SRC_HZ, k_div);

	/* PLL1: REFA differential receiver, R = 1, feedback from the VCO divider = 4, CP 5 uA */
	ret |= wr_n(REG_PLL1_REF_A_DIV, 2, 1);
	ret |= wr_n(REG_PLL1_REF_B_DIV, 2, 1);
	ret |= wr_n(REG_PLL1_FB_DIV, 2, 4);
	ret |= wr_n(REG_PLL1_CP_CTRL, 2, (1u << 12) | (3u << 8) | (5000u / 500u));
	ret |= wr_n(REG_PLL1_CTRL, 3,
		    (1u << 19) |   /* OSC_CTRL_FAIL_VCC_BY2_EN */
		    (1u << 5) |    /* REFA_DIFF_RCV_EN */
		    (1u << 3) |    /* REFA_RCV_EN */
		    (1u << 1) |    /* OSC_IN_CMOS_NEG_INP_EN */
		    (1u << 0));    /* OSC_IN_DIFF_EN */

	/* PLL2: N = M1 * N2 = 3 * 10 = 30 (A = 2, B = 7), VCO = 122.88 MHz * 30 = 3686.4 MHz */
	ret |= ad9528_write(REG_PLL2_CP, (uint8_t)(805000u / 3500u));
	ret |= ad9528_write(REG_PLL2_FB_DIV_AB, (uint8_t)((2u << 6) | 7u));
	ret |= ad9528_write(REG_PLL2_CTRL, 0x03);              /* charge pump normal */
	ret |= ad9528_write(REG_PLL2_VCO_CTRL, 0x00);
	ret |= ad9528_write(REG_PLL2_VCO_DIV, 3);              /* M1 = 3 */
	ret |= wr_n(REG_PLL2_LF_CTRL, 2, (0u << 6) | (7u << 3) | 2u);  /* RPOLE2 900R, RZERO 1850R, CPOLE1 16pF */
	ret |= ad9528_write(REG_PLL2_R1_DIV, 1);
	ret |= ad9528_write(REG_PLL2_N2_DIV, 10 - 1);

	/* outputs: LVDS; device clocks from the VCO divider, SYSREFs from the SYSREF generator */
	ret |= wr_n(REG_CHANNEL_OUTPUT(OUT_DEV_CLK), 3,
		    (DRIVER_LVDS << 14) | ((ch_div - 1) << 16) | (SRC_VCO << 5));
	ret |= wr_n(REG_CHANNEL_OUTPUT(OUT_FPGA_REF_CLK), 3,
		    (DRIVER_LVDS << 14) | ((ch_div - 1) << 16) | (SRC_VCO << 5));
	ret |= wr_n(REG_CHANNEL_OUTPUT(OUT_DEV_SYSREF), 3, (DRIVER_LVDS << 14) | (SRC_SYSREF_VCO << 5));
	ret |= wr_n(REG_CHANNEL_OUTPUT(OUT_FPGA_SYSREF), 3, (DRIVER_LVDS << 14) | (SRC_SYSREF_VCO << 5));
	active = (1u << OUT_DEV_CLK) | (1u << OUT_FPGA_REF_CLK) | (1u << OUT_DEV_SYSREF) | (1u << OUT_FPGA_SYSREF);
	ret |= wr_n(REG_CHANNEL_PD_EN, 2, ~active & 0x3FFFu);
	ret |= wr_n(REG_CHANNEL_SYNC_IGNORE, 2, 0);

	ret |= wr_n(REG_SYSREF_K_DIV, 2, k_div);
	sysref_ctrl = SR_SOURCE_INTERNAL | SR_PATTERN(SR_PATTERN_CONTINUOUS);
	ret |= wr_n(REG_SYSREF_CTRL, 2, sysref_ctrl);
	ret |= ad9528_write(REG_PD_EN, 0x10);
	ret |= io_update();

	/* VCO calibration */
	ret |= ad9528_write(REG_PLL2_VCO_CTRL, 0x01);
	ret |= io_update();
	if (ret)
		return -3;
	if (poll_readback(AD9528_RB_CALIBRATING, 0, 100))
		cprintf("    AD9528: VCO calibration did not finish\r\n");

	/* start SYSREF, status pins (STATUS0 = PLL1 & PLL2 locked, STATUS1 = REFA correct) */
	ret |= wr_n(REG_SYSREF_CTRL, 2, sysref_ctrl | SR_PATTERN_REQ);
	ret |= ad9528_write(REG_STAT_MON0, 0x01);
	ret |= ad9528_write(REG_STAT_MON1, 0x07);
	ret |= ad9528_write(REG_STAT_PIN_EN, (1u << 2) | (1u << 3));
	ret |= io_update();

	/* output divider sync */
	ret |= ad9528_write(REG_CHANNEL_SYNC, 0x01);
	ret |= io_update();
	ret |= ad9528_write(REG_CHANNEL_SYNC, 0x00);
	ret |= io_update();
	if (ret)
		return -3;

	if (poll_readback(AD9528_RB_VCXO_OK, AD9528_RB_VCXO_OK, 100))
		return -1;
	if (poll_readback(AD9528_RB_PLL2_LOCKED, AD9528_RB_PLL2_LOCKED, 100))
		return -2;
	return 0;
}

int ad9528_sysref_continuous(void)
{
	int ret = 0;
	uint32_t ctrl = SR_SOURCE_INTERNAL | SR_PATTERN(SR_PATTERN_CONTINUOUS);
	ret |= wr_n(REG_SYSREF_CTRL, 2, ctrl);
	ret |= io_update();
	ret |= wr_n(REG_SYSREF_CTRL, 2, ctrl | SR_PATTERN_REQ);
	ret |= io_update();
	return ret;
}

int ad9528_sysref_nshot_pin(unsigned pulses)
{
	unsigned code;
	int ret = 0;
	switch (pulses) {
	case 1: code = 1; break;
	case 2: code = 2; break;
	case 4: code = 3; break;
	case 6: code = 4; break;
	case 8: code = 5; break;
	default: return -1;
	}
	/* stop the generator, then arm N-shot triggered by a rising edge on SYSREF_REQUEST */
	ret |= wr_n(REG_SYSREF_CTRL, 2, SR_SOURCE_INTERNAL | SR_PATTERN(SR_PATTERN_STOP) | SR_PATTERN_REQ);
	ret |= io_update();
	delay_us(100);
	ret |= wr_n(REG_SYSREF_CTRL, 2, SR_SOURCE_INTERNAL | SR_PATTERN(SR_PATTERN_NSHOT) | SR_NSHOT(code) |
		    SR_REQUEST_BY_PIN | SR_TRIGGER(SR_TRIGGER_EDGE_RISING));
	ret |= io_update();
	return ret;
}

uint32_t ad9528_dev_clk_hz(void) { return cur_dev_clk_hz; }
uint32_t ad9528_sysref_hz(void) { return cur_sysref_hz; }

void ad9528_print_status(void)
{
	uint32_t rb;
	if (ad9528_readback(&rb)) {
		cprintf("    AD9528 readback: SPI error\r\n");
		return;
	}
	cprintf("    AD9528 readback 0x%03x: PLL1 %s, PLL2 %s, VCXO %s, REFA %s, REFB %s%s\r\n",
		(unsigned)rb,
		(rb & AD9528_RB_PLL1_LOCKED) ? "locked" : "UNLOCKED",
		(rb & AD9528_RB_PLL2_LOCKED) ? "locked" : "UNLOCKED",
		(rb & AD9528_RB_VCXO_OK) ? "ok" : "MISSING",
		(rb & AD9528_RB_REFA_OK) ? "ok" : "missing",
		(rb & AD9528_RB_REFB_OK) ? "ok" : "missing",
		(rb & AD9528_RB_CALIBRATING) ? ", VCO calibrating" : "");
}

int ad9528_sysref_stop(void)
{
	int ret = 0;
	ret |= wr_n(REG_SYSREF_CTRL, 2, SR_SOURCE_INTERNAL | SR_PATTERN(SR_PATTERN_STOP) | SR_PATTERN_REQ);
	ret |= io_update();
	return ret;
}
