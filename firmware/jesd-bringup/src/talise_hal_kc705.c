/*
 * ADI HAL (adi_hal.h) for the Talise API on the KC705 MicroBlaze:
 * AXI Quad SPI chip select 0, AD9378 RESETB on GPIO 52, SYSREF requests through the AD9528.
 */
#include "adi_hal.h"
#include "board.h"
#include "spi.h"
#include "ad9528.h"

int hal_log_spi;   /* 1: print every SPI access */
/* optional: called from ADIHAL_wait_us and during long SPI writes (ARM image) so the application can
 * keep serving its host interface while the Talise API blocks; must not touch the AD9378 SPI */
void (*hal_idle_hook)(void);
static uint32_t hal_spi_count;

/* the Talise API writes the ARM image in small chunks without waits: call the hook every 256 accesses */
static void hal_spi_tick(void)
{
	if (hal_idle_hook && (++hal_spi_count & 0xFF) == 0)
		hal_idle_hook();
}

adiHalErr_t ADIHAL_openHw(void *devHalInfo, uint32_t halTimeout_ms)
{
	(void)devHalInfo; (void)halTimeout_ms;
	return ADIHAL_OK;
}

adiHalErr_t ADIHAL_closeHw(void *devHalInfo) { (void)devHalInfo; return ADIHAL_OK; }

adiHalErr_t ADIHAL_setTimeout(void *devHalInfo, uint32_t halTimeout_ms)
{
	(void)devHalInfo; (void)halTimeout_ms;
	return ADIHAL_OK;
}

adiHalErr_t ADIHAL_resetHw(void *devHalInfo)
{
	(void)devHalInfo;
	gpio_set(G_AD9378_RESETB, 0);
	delay_ms(1);
	gpio_set(G_AD9378_RESETB, G_AD9378_RESETB);
	delay_ms(1);
	return ADIHAL_OK;
}

adiHalErr_t ADIHAL_sysrefReq(void *devHalInfo, sysrefReqMode_t mode)
{
	(void)devHalInfo;
	switch (mode) {
	case SYSREF_CONT_ON:
		return ad9528_sysref_continuous() ? ADIHAL_ERR : ADIHAL_OK;
	case SYSREF_CONT_OFF:
		return ad9528_sysref_stop() ? ADIHAL_ERR : ADIHAL_OK;
	case SYSREF_PULSE:
		if (ad9528_sysref_nshot_pin(4))
			return ADIHAL_ERR;
		gpio_set(G_AD9528_SREQ, G_AD9528_SREQ);
		delay_us(100);
		gpio_set(G_AD9528_SREQ, 0);
		delay_us(100);
		return ADIHAL_OK;
	}
	return ADIHAL_ERR;
}

adiHalErr_t ADIHAL_spiWriteByte(void *devHalInfo, uint16_t addr, uint8_t data)
{
	(void)devHalInfo;
	if (hal_log_spi)
		cprintf("  spi w %04x %02x\r\n", addr, data);
	hal_spi_tick();
	return spi_reg_write(SPI_CS_AD9378, addr, data) ? ADIHAL_SPI_FAIL : ADIHAL_OK;
}

adiHalErr_t ADIHAL_spiWriteBytes(void *devHalInfo, uint16_t *addr, uint8_t *data, uint32_t count)
{
	uint32_t i;
	for (i = 0; i < count; i++) {
		if (ADIHAL_spiWriteByte(devHalInfo, addr[i], data[i]) != ADIHAL_OK)
			return ADIHAL_SPI_FAIL;
	}
	return ADIHAL_OK;
}

adiHalErr_t ADIHAL_spiReadByte(void *devHalInfo, uint16_t addr, uint8_t *readdata)
{
	(void)devHalInfo;
	hal_spi_tick();
	if (spi_reg_read(SPI_CS_AD9378, addr, readdata))
		return ADIHAL_SPI_FAIL;
	if (hal_log_spi)
		cprintf("  spi r %04x %02x\r\n", addr, *readdata);
	return ADIHAL_OK;
}

adiHalErr_t ADIHAL_spiReadBytes(void *devHalInfo, uint16_t *addr, uint8_t *readdata, uint32_t count)
{
	uint32_t i;
	for (i = 0; i < count; i++)
		if (ADIHAL_spiReadByte(devHalInfo, addr[i], &readdata[i]) != ADIHAL_OK)
			return ADIHAL_SPI_FAIL;
	return ADIHAL_OK;
}

adiHalErr_t ADIHAL_spiWriteField(void *devHalInfo, uint16_t addr, uint8_t fieldVal, uint8_t mask,
				 uint8_t startBit)
{
	uint8_t v;
	if (ADIHAL_spiReadByte(devHalInfo, addr, &v) != ADIHAL_OK)
		return ADIHAL_SPI_FAIL;
	v = (uint8_t)((v & ~mask) | ((fieldVal << startBit) & mask));
	return ADIHAL_spiWriteByte(devHalInfo, addr, v);
}

adiHalErr_t ADIHAL_spiReadField(void *devHalInfo, uint16_t addr, uint8_t *fieldVal, uint8_t mask,
				uint8_t startBit)
{
	uint8_t v;
	if (ADIHAL_spiReadByte(devHalInfo, addr, &v) != ADIHAL_OK)
		return ADIHAL_SPI_FAIL;
	*fieldVal = (uint8_t)((v & mask) >> startBit);
	return ADIHAL_OK;
}

adiHalErr_t ADIHAL_wait_us(void *devHalInfo, uint32_t time_us)
{
	(void)devHalInfo;
	if (hal_idle_hook && time_us >= 100u) {
		while (time_us >= 1000u) {
			delay_us(1000u);
			time_us -= 1000u;
			hal_idle_hook();
		}
	}
	delay_us(time_us);
	if (hal_idle_hook)
		hal_idle_hook();
	return ADIHAL_OK;
}

adiHalErr_t ADIHAL_setLogLevel(void *devHalInfo, uint16_t halLogLevel)
{
	(void)devHalInfo; (void)halLogLevel;
	return ADIHAL_OK;
}

adiHalErr_t ADIHAL_writeToLog(void *devHalInfo, adiLogLevel_t logLevel, uint32_t errorCode,
			      const char *comment)
{
	(void)devHalInfo;
	if (logLevel & (ADIHAL_LOG_ERR | ADIHAL_LOG_WARN))
		cprintf("  talise %s %u: %s\r\n", (logLevel & ADIHAL_LOG_ERR) ? "error" : "warning",
			(unsigned)errorCode, comment ? comment : "");
	return ADIHAL_OK;
}
