/* AXI Quad SPI master (standard mode, manual chip select) for the AD9378 and AD9528. */
#include "spi.h"
#include "board.h"

#define CR_IDLE (SPI_CR_SPE | SPI_CR_MASTER | SPI_CR_MANUAL_SS | SPI_CR_INHIBIT)

void spi_init(void)
{
	reg_wr(SPI_BASE + SPI_SRR, 0x0000000Au);   /* soft reset */
	delay_us(10);
	reg_wr(SPI_BASE + SPI_SSR, 0xFFFFFFFFu);    /* all chip selects high */
	reg_wr(SPI_BASE + SPI_CR, CR_IDLE | SPI_CR_TXFIFO_RST | SPI_CR_RXFIFO_RST);
}

int spi_xfer(unsigned cs, uint8_t *buf, unsigned n)
{
	unsigned i, got = 0;
	uint32_t t0;

	if (n == 0 || n > 16 || cs > 1)
		return -1;
	reg_wr(SPI_BASE + SPI_CR, CR_IDLE | SPI_CR_TXFIFO_RST | SPI_CR_RXFIFO_RST);
	for (i = 0; i < n; i++)
		reg_wr(SPI_BASE + SPI_DTR, buf[i]);
	reg_wr(SPI_BASE + SPI_SSR, ~(1u << cs));
	reg_wr(SPI_BASE + SPI_CR, CR_IDLE & ~SPI_CR_INHIBIT);   /* start shifting */

	t0 = ticks();
	while (got < n) {
		if (!(reg_rd(SPI_BASE + SPI_SR) & SPI_SR_RX_EMPTY)) {
			buf[got++] = (uint8_t)reg_rd(SPI_BASE + SPI_DRR);
			continue;
		}
		if ((uint32_t)(ticks() - t0) > 1000u * TICKS_PER_US)
			break;
	}
	reg_wr(SPI_BASE + SPI_CR, CR_IDLE);
	reg_wr(SPI_BASE + SPI_SSR, 0xFFFFFFFFu);
	return got == n ? 0 : -2;
}

int spi_reg_write(unsigned cs, uint16_t addr, uint8_t val)
{
	uint8_t b[3];
	b[0] = (uint8_t)((addr >> 8) & 0x7F);
	b[1] = (uint8_t)(addr & 0xFF);
	b[2] = val;
	return spi_xfer(cs, b, 3);
}

int spi_reg_read(unsigned cs, uint16_t addr, uint8_t *val)
{
	uint8_t b[3];
	int ret;
	b[0] = (uint8_t)(0x80 | ((addr >> 8) & 0x7F));
	b[1] = (uint8_t)(addr & 0xFF);
	b[2] = 0;
	ret = spi_xfer(cs, b, 3);
	*val = b[2];
	return ret;
}
