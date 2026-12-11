/* Timer, UART console and GPIO helpers for the main KC705 design. */
#include "board.h"

static uint32_t gpio2_latch;

void board_init(void)
{
	reg_wr(TIMER_BASE + TMR_TLR0, 0);
	reg_wr(TIMER_BASE + TMR_TCSR0, 1u << 5);            /* load */
	reg_wr(TIMER_BASE + TMR_TCSR0, (1u << 7) | (1u << 4)); /* enable, auto reload, count up */

	/* safe defaults: both chips in reset released later, radio enables low, TEST low */
	gpio2_latch = G_AD9528_RESETB | G_AD9378_RESETB;
	reg_wr(GPIO_BASE + GPIO2_DATA, gpio2_latch);
	reg_wr(GPIO_BASE + GPIO2_TRI, ~G_OUTPUTS);
}

uint32_t ticks(void) { return reg_rd(TIMER_BASE + TMR_TCR0); }

void delay_us(uint32_t us)
{
	uint32_t t0 = ticks();
	while (us > 10000000u) {   /* keep the tick difference inside 32 bits */
		delay_us(10000000u);
		us -= 10000000u;
	}
	while ((uint32_t)(ticks() - t0) < us * TICKS_PER_US)
		;
}

void delay_ms(uint32_t ms)
{
	while (ms--)
		delay_us(1000);
}

int uart_getc_nb(void)
{
	if (reg_rd(UART_BASE + UART_STAT) & UART_STAT_RX_VALID)
		return (int)(reg_rd(UART_BASE + UART_RX_FIFO) & 0xFF);
	return -1;
}

int uart_getline(char *buf, int len)
{
	int n = 0, c;
	for (;;) {
		c = uart_getc_nb();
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
			continue;
		}
		if (c >= 32 && n < len - 1) {
			buf[n++] = (char)c;
			putchar(c);
			fflush(stdout);
		}
	}
}

void gpio_set(uint32_t mask, uint32_t val)
{
	gpio2_latch = (gpio2_latch & ~mask) | (val & mask);
	reg_wr(GPIO_BASE + GPIO2_DATA, gpio2_latch);
}

uint32_t gpio_get(void) { return reg_rd(GPIO_BASE + GPIO2_DATA); }
