/* KC705 main I2C bus via AXI IIC, using the polled low-level driver of the Xilinx BSP. */
#include "iic.h"
#include "board.h"
#include "xiic_l.h"

/* After a NACK or arbitration loss, reset the core so it releases SCL/SDA and the master state. */
static void iic_recover(void)
{
	reg_wr(IIC_BASE + XIIC_RESETR_OFFSET, XIIC_RESET_MASK);
	delay_us(50);
}

void iic_init(void)
{
	/* pulse the PCA9548 reset, then soft-reset the AXI IIC core */
	misc_write(MISC_O_IIC_MUX_RST_N, 0);
	delay_us(10);
	misc_write(MISC_O_IIC_MUX_RST_N, MISC_O_IIC_MUX_RST_N);
	delay_us(100);
	reg_wr(IIC_BASE + XIIC_RESETR_OFFSET, XIIC_RESET_MASK);
	delay_us(100);
}

int iic_write(uint8_t addr, const uint8_t *buf, unsigned n)
{
	unsigned sent = XIic_Send(IIC_BASE, addr, (u8 *)buf, n, XIIC_STOP);
	if (sent != n) {
		iic_recover();
		return -1;
	}
	return 0;
}

int iic_read(uint8_t addr, uint8_t *buf, unsigned n)
{
	unsigned got = XIic_Recv(IIC_BASE, addr, buf, n, XIIC_STOP);
	if (got != n) {
		iic_recover();
		return -1;
	}
	return 0;
}

int iic_read_reg(uint8_t addr, uint16_t reg, unsigned alen, uint8_t *buf, unsigned n)
{
	uint8_t a[2];
	unsigned sent;
	if (alen == 2) {
		a[0] = (uint8_t)(reg >> 8);
		a[1] = (uint8_t)reg;
	} else {
		a[0] = (uint8_t)reg;
	}
	sent = XIic_Send(IIC_BASE, addr, a, alen, XIIC_REPEATED_START);
	if (sent != alen) {
		iic_recover();
		return -1;
	}
	return iic_read(addr, buf, n);
}

int iic_mux_select(unsigned ch)
{
	uint8_t m = (uint8_t)(1u << ch);
	return iic_write(IIC_MUX_ADDR, &m, 1);
}

int iic_probe(uint8_t addr)
{
	uint8_t b;
	return iic_read(addr, &b, 1) == 0;
}
