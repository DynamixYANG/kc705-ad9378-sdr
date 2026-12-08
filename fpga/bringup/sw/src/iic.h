/* KC705 main I2C bus behind the PCA9548 mux (UG810 table "IIC bus topology"). */
#ifndef BRINGUP_IIC_H
#define BRINGUP_IIC_H

#include <stdint.h>

#define IIC_MUX_ADDR      0x74
#define IIC_CH_SI570      0   /* USER_CLOCK Si570 @ 0x5D */
#define IIC_CH_FMC_HPC    1   /* FMC HPC (J22) management bus, FRU EEPROM @ 0x50..0x57 */
#define IIC_CH_FMC_LPC    2
#define IIC_CH_EEPROM     3
#define IIC_CH_SFP        4
#define IIC_CH_HDMI       5
#define IIC_CH_DDR3       6
#define IIC_CH_SI5324     7   /* Si5324 @ 0x68 */

void iic_init(void);
int iic_mux_select(unsigned ch);                     /* 0 on ACK */
int iic_probe(uint8_t addr);                          /* 1 if the address ACKs */
int iic_write(uint8_t addr, const uint8_t *buf, unsigned n);
int iic_read(uint8_t addr, uint8_t *buf, unsigned n);
/* register read: write "alen" address bytes (1 or 2), repeated start, read n bytes */
int iic_read_reg(uint8_t addr, uint16_t reg, unsigned alen, uint8_t *buf, unsigned n);

#endif
