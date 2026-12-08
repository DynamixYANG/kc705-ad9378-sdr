/* AXI Quad SPI master (standard mode, manual chip select) for the AD9378 and AD9528. */
#ifndef BRINGUP_SPI_H
#define BRINGUP_SPI_H

#include <stdint.h>

void spi_init(void);
/* Full-duplex transfer of n (<= 16) bytes in place with chip select cs held low. 0 on success. */
int spi_xfer(unsigned cs, uint8_t *buf, unsigned n);

/* ADI 3-byte register access: 16-bit instruction (bit 15 = read) + 8-bit data, MSB first.
 * Used by both the AD9378 (Talise, 15-bit address) and the AD9528 (12-bit address). */
int spi_reg_write(unsigned cs, uint16_t addr, uint8_t val);
int spi_reg_read(unsigned cs, uint16_t addr, uint8_t *val);

#endif
