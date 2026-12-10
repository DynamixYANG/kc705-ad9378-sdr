/*
 * Host emulator of the bring-up hardware for testing the firmware logic without a board:
 * AXI GPIO, AXI Quad SPI (with AD9378 and AD9528 register models), frequency counter,
 * UART (no input) and the KC705 I2C devices (PCA9548, Si570, Si5324, FMC FRU EEPROM).
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "xil_io.h"
#include "xiic_l.h"
#include "../src/hw.h"
#include "emu.h"

struct emu emu;

/* ------------------------------------------------------------------ device models */
static uint8_t ad9528_regs[0x1000];
static uint8_t ad9378_regs[0x4000];

static void ad9528_reset_model(void)
{
	memset(ad9528_regs, 0, sizeof(ad9528_regs));
	ad9528_regs[0x003] = 0x05;
	ad9528_regs[0x004] = 0xFF;
	ad9528_regs[0x005] = 0x00;
	ad9528_regs[0x006] = 0x00;
}

static uint8_t ad9528_rd(uint16_t a)
{
	if (!(emu.fmc_out & FMC_AD9528_RESETB) || emu.ad9528_dead)
		return 0xFF;
	if (a == 0x508)   /* readback low: PLL2 locked, VCXO ok, PLL2 ok; PLL1 not locked (no REFA) */
		return (1u << 1) | (1u << 5) | (1u << 7);
	if (a == 0x509)
		return 0;     /* not calibrating */
	return ad9528_regs[a & 0xFFF];
}

static void ad9528_wr(uint16_t a, uint8_t v)
{
	if (!(emu.fmc_out & FMC_AD9528_RESETB))
		return;
	a &= 0xFFF;
	if (a == 0x000 && (v & 0x81) == 0x81) {
		ad9528_reset_model();
		return;
	}
	ad9528_regs[a] = v;
	emu.ad9528_writes++;
	if (a == 0x00F && (v & 1)) {
		/* IO update: SYSREF N-shot armed by pin? remember the control word */
		emu.ad9528_sysref_ctrl = ad9528_regs[0x402] | (ad9528_regs[0x403] << 8);
	}
}

static void ad9378_reset_model(void)
{
	memset(ad9378_regs, 0, sizeof(ad9378_regs));
	ad9378_regs[0x004] = 3;      /* AD9378-2 */
	ad9378_regs[0x005] = 0xC0;
	ad9378_regs[0x00C] = 0x56;
	ad9378_regs[0x00D] = 0x04;
	ad9378_regs[0x3EE1] = 0xA5;
	emu.ad9378_4wire = 0;
}

static uint8_t ad9378_rd(uint16_t a)
{
	if (!(emu.fmc_out & FMC_AD9378_RESETB) || !emu.ad9378_4wire || emu.ad9378_dead)
		return 0xFF;            /* SDO high-Z: pulled up */
	if (a >= 0x10C6 && a <= 0x10C8) {
		/* GPIO SPI read: pin levels driven by the FPGA (with an optional stuck bit) */
		uint32_t lv = emu.fmc_out & ~emu.fmc_tri & 0x7FFFF;
		lv = (lv & ~emu.gpio_stuck_mask) | (emu.gpio_stuck_val & emu.gpio_stuck_mask);
		return (uint8_t)(lv >> (8 * (a - 0x10C6)));
	}
	return ad9378_regs[a & 0x3FFF];
}

static void ad9378_wr(uint16_t a, uint8_t v)
{
	if (!(emu.fmc_out & FMC_AD9378_RESETB))
		return;
	a &= 0x3FFF;
	if (a == 0x3EE1 || a == 0x004 || a == 0x005 || a == 0x00C || a == 0x00D)
		return;   /* read-only */
	ad9378_regs[a] = v;
	if (a == 0x000)
		emu.ad9378_4wire = (v & 0x18) == 0x18;
}

static uint32_t ad9378_gpio_pins(void)
{
	uint32_t oe = ad9378_regs[0x10C0] | (ad9378_regs[0x10C1] << 8) | ((ad9378_regs[0x10C2] & 7) << 16);
	uint32_t lv = ad9378_regs[0x10C3] | (ad9378_regs[0x10C4] << 8) | ((ad9378_regs[0x10C5] & 7) << 16);
	uint32_t pins = 0;
	if (emu.fmc_out & FMC_AD9378_RESETB)
		pins = lv & oe;
	pins = (pins & ~emu.gpio_stuck_mask) | (emu.gpio_stuck_val & emu.gpio_stuck_mask);
	return pins & 0x7FFFF;
}

/* ------------------------------------------------------------------ SPI core */
static uint8_t spi_tx[16], spi_rx[16];
static unsigned spi_ntx, spi_nrx, spi_rd_pos;
static uint32_t spi_cr, spi_ssr = 0xFFFFFFFF;

static void spi_run(void)
{
	int cs = -1;
	uint16_t a;
	if (spi_ssr == 0xFFFFFFFE) cs = 0;
	if (spi_ssr == 0xFFFFFFFD) cs = 1;
	memset(spi_rx, 0xFF, sizeof(spi_rx));
	if (cs >= 0 && spi_ntx == 3) {
		a = (uint16_t)(((spi_tx[0] & 0x7F) << 8) | spi_tx[1]);
		spi_rx[0] = spi_rx[1] = 0xFF;
		if (spi_tx[0] & 0x80)
			spi_rx[2] = cs ? ad9528_rd(a) : ad9378_rd(a);
		else if (cs)
			ad9528_wr(a, spi_tx[2]);
		else
			ad9378_wr(a, spi_tx[2]);
		emu.spi_frames++;
	}
	spi_nrx = spi_ntx;
	spi_rd_pos = 0;
	spi_ntx = 0;
}

/* ------------------------------------------------------------------ register map */
static uint64_t uptime;
static uint32_t gate_count, fc_scratch, fc_gate = 100000000u;
static uint32_t sysref_total;

uint32_t Xil_In32(uint32_t addr)
{
	uptime += 50;   /* every access costs 0.5 us of emulated time */
	if (addr >= LCD_BASE && addr < LCD_BASE + 0x1000) {
		uint32_t o = addr - LCD_BASE;
		if (o == LCD_BLOCK_ID) return emu.lcd_present ? LCD_BLOCK_ID_VALUE : 0;
		if (o == LCD_CTRL) return 1;
		if (o >= LCD_TEXT(0) && o <= LCD_TEXT(7))
			return (uint32_t)(uint8_t)emu.lcd[o - LCD_TEXT(0)] | (uint32_t)(uint8_t)emu.lcd[o - LCD_TEXT(0) + 1] << 8 |
			       (uint32_t)(uint8_t)emu.lcd[o - LCD_TEXT(0) + 2] << 16 | (uint32_t)(uint8_t)emu.lcd[o - LCD_TEXT(0) + 3] << 24;
		return 0;
	}
	if (addr >= FC_BASE && addr < FC_BASE + 0x1000) {
		uint32_t o = addr - FC_BASE;
		switch (o) {
		case FC_BLOCK_ID: return FC_BLOCK_ID_VALUE;
		case FC_DEVICE_ID: return FC_DEVICE_ID_VALUE;
		case FC_BUILD_TIME: return (8u << 27) | (12u << 23) | (26u << 17) | (22u << 12) | (30u << 6) | 5u;
		case FC_SCRATCH: return fc_scratch;
		case FC_NUM_CH: return FC_NUM_CHANNELS;
		case FC_GATE_CYCLES: return fc_gate;
		case FC_GATE_COUNT: return gate_count = (uint32_t)(uptime / fc_gate);
		case FC_REF_HZ: return 100000000u;
		case FC_UPTIME_LO: emu.uptime_hi_latch = (uint32_t)(uptime >> 32); return (uint32_t)uptime;
		case FC_UPTIME_HI: return emu.uptime_hi_latch;
		}
		if (o >= 0x40 && o < 0x60) {
			int ch = (o - 0x40) / 4;
			uint32_t hz = emu.clk_hz[ch];
			int ad9528_on = (emu.fmc_out & FMC_AD9528_RESETB) && ad9528_regs[0x208] == 9;
			if (ch == FC_CH_FMC_REFCLK)
				hz = ad9528_on ? 1228800000u / ((ad9528_regs[0x329]) + 1) : 0;
			if (ch == FC_CH_FMC_SYSREF) {
				uint32_t k = ad9528_regs[0x400] | (ad9528_regs[0x401] << 8);
				hz = (ad9528_on && k && ((emu.ad9528_sysref_ctrl >> 12) & 3) == 1) ? 61440000u / k : 0;
			}
			return (uint32_t)((uint64_t)hz * fc_gate / 100000000u);
		}
		if (o >= 0x80 && o < 0xA0) {
			int ch = (o - 0x80) / 4;
			return ch == FC_CH_FMC_SYSREF ? sysref_total : 0;
		}
		return 0;
	}
	switch (addr) {
	case GPIO_FMC_BASE + GPIO_DATA: {
		uint32_t v = emu.fmc_out & ~emu.fmc_tri;              /* driven bits read back */
		uint32_t gp = ad9378_gpio_pins();
		v |= gp & emu.fmc_tri & 0x7FFFF;                       /* AD9378 drives GPIO */
		return v & 0x0FFFFFFF;
	}
	case GPIO_MISC_BASE + GPIO2_DATA: return emu.misc_in;
	case GPIO_BD_BASE + GPIO2_DATA: return 0x001;
	case UART_BASE + UART_STAT: return 0;
	case SPI_BASE + SPI_SR: return (spi_rd_pos < spi_nrx ? 0 : SPI_SR_RX_EMPTY) | SPI_SR_TX_EMPTY;
	case SPI_BASE + SPI_DRR: return spi_rd_pos < spi_nrx ? spi_rx[spi_rd_pos++] : 0;
	}
	return 0;
}

void Xil_Out32(uint32_t addr, uint32_t val)
{
	uptime += 50;
	if (addr >= LCD_BASE + LCD_TEXT(0) && addr <= LCD_BASE + LCD_TEXT(7)) {
		unsigned o = addr - LCD_BASE - LCD_TEXT(0), i;
		for (i = 0; i < 4; i++)
			emu.lcd[o + i] = (char)(val >> (8 * i));
		return;
	}
	if (addr == LCD_BASE + LCD_CTRL) { emu.lcd_reinits++; return; }
	if (addr == FC_BASE + FC_SCRATCH) { fc_scratch = val; return; }
	if (addr == FC_BASE + FC_GATE_CYCLES) { fc_gate = val < 1000 ? 1000 : val; return; }
	switch (addr) {
	case GPIO_FMC_BASE + GPIO_DATA: {
		uint32_t old = emu.fmc_out;
		emu.fmc_out = val;
		if ((old & FMC_AD9378_RESETB) && !(val & FMC_AD9378_RESETB))
			ad9378_reset_model();
		if (!(old & FMC_AD9528_SYSREF_REQ) && (val & FMC_AD9528_SYSREF_REQ) && !emu.sysref_req_broken) {
			uint32_t c = emu.ad9528_sysref_ctrl;
			/* N-shot, by pin, rising edge */
			if (((c >> 12) & 3) == 0 && (c & (1u << 7))) {
				static const unsigned n[] = {0, 1, 2, 4, 6, 8, 0, 0};
				sysref_total += n[(c >> 9) & 7];
			}
		}
		break;
	}
	case GPIO_FMC_BASE + GPIO_TRI: emu.fmc_tri = val; break;
	case GPIO_MISC_BASE + GPIO_DATA: emu.misc_out = val; break;
	case GPIO_BD_BASE + GPIO_DATA: emu.leds = val; break;
	case UART_BASE + UART_TX_FIFO: break;
	case SPI_BASE + SPI_SSR: spi_ssr = val; break;
	case SPI_BASE + SPI_DTR: if (spi_ntx < 16) spi_tx[spi_ntx++] = (uint8_t)val; break;
	case SPI_BASE + SPI_CR:
		if ((spi_cr & SPI_CR_INHIBIT) && !(val & SPI_CR_INHIBIT))
			spi_run();
		if (val & SPI_CR_RXFIFO_RST) { spi_nrx = 0; spi_rd_pos = 0; }
		spi_cr = val & ~(SPI_CR_TXFIFO_RST | SPI_CR_RXFIFO_RST);
		break;
	}
}

/* ------------------------------------------------------------------ I2C */
static uint8_t mux_sel;
static uint8_t eeprom[256];
static unsigned eeprom_ptr, si_ptr;

static int present(uint8_t a)
{
	if (a == 0x74) return 1;
	if (mux_sel == 0x01 && a == 0x5D) return 1;
	if (mux_sel == 0x02 && a == 0x50 && emu.fru_present) return 1;
	if (mux_sel == 0x80 && a == 0x68) return 1;
	return 0;
}

unsigned XIic_Send(UINTPTR b, u8 a, u8 *buf, unsigned n, u8 opt)
{
	(void)b; (void)opt;
	if (!present(a)) return 0;
	if (a == 0x74 && n == 1) mux_sel = buf[0];
	if (a == 0x50 && n >= 1) eeprom_ptr = buf[0];
	if (a == 0x68 && n >= 1) si_ptr = buf[0];
	return n;
}

unsigned XIic_Recv(UINTPTR b, u8 a, u8 *buf, unsigned n, u8 opt)
{
	unsigned i;
	(void)b; (void)opt;
	if (!present(a)) return 0;
	for (i = 0; i < n; i++) {
		if (a == 0x50) buf[i] = eeprom[(eeprom_ptr++) & 0xFF];
		else if (a == 0x68) {
			uint8_t v = 0;
			if (si_ptr == 134) v = 0x01;	/* as read on a real KC705 */
			if (si_ptr == 135) v = 0x82;
			if (si_ptr == 130) v = 0x01;
			buf[i] = v; si_ptr++;
		} else buf[i] = 0;
	}
	return n;
}

static void fru_add(uint8_t *p, unsigned *pos, const char *s)
{
	unsigned l = (unsigned)strlen(s);
	p[(*pos)++] = (uint8_t)(0xC0 | l);
	memcpy(p + *pos, s, l);
	*pos += l;
}

void emu_build_fru(uint8_t *img)
{
	unsigned pos, i, s;
	memset(img, 0xFF, 256);
	memset(img, 0, 8);
	img[0] = 0x01;
	img[3] = 1;           /* board area at 8 */
	s = 0; for (i = 0; i < 7; i++) s += img[i];
	img[7] = (uint8_t)(-s);
	pos = 8;
	img[pos++] = 0x01; img[pos++] = 0; img[pos++] = 0; img[pos++] = 0; img[pos++] = 0; img[pos++] = 0;
	fru_add(img + 0, &pos, "Analog Devices");
	fru_add(img + 0, &pos, "ADRV9009-W/PCBZ");
	fru_add(img + 0, &pos, "SN0001");
	fru_add(img + 0, &pos, "9009CE01A");
	fru_add(img + 0, &pos, "");
	img[pos++] = 0xC1;
	while ((pos - 8 + 1) % 8) img[pos++] = 0;
	img[9] = (uint8_t)((pos - 8 + 1) / 8);
	s = 0; for (i = 8; i < pos; i++) s += img[i];
	img[pos++] = (uint8_t)(-s);
}

void emu_reset(void)
{
	memset(&emu, 0, sizeof(emu));
	emu.clk_hz[FC_CH_SI570] = 156250000u;
	emu.clk_hz[FC_CH_SYSCLK] = 200000000u;
	emu.misc_in = MISC_I_TX_SYNC | MISC_I_TX_SYNC_1;
	emu.fru_present = 1;
	emu.lcd_present = 1;
	emu.fmc_tri = ~FMC_OUTPUTS_DEFAULT;
	ad9528_reset_model();
	ad9378_reset_model();
	emu_build_fru(eeprom);
	sysref_total = 0;
}

uint8_t emu_ad9528_reg(uint16_t a) { return ad9528_regs[a & 0xFFF]; }
