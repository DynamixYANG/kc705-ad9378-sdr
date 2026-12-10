/* KC705 I2C devices used by the bring-up: bus scan, FMC FRU EEPROM, Si5324, Si570 presence. */
#ifndef BRINGUP_BOARD_I2C_H
#define BRINGUP_BOARD_I2C_H

#include <stdint.h>

void i2c_scan(void);
/* find the FMC HPC FRU EEPROM, read it and print the IPMI FRU board info. 0 = valid FRU found */
int fmc_fru_read(int verbose);
/* Si5324: read device ID (reg134:reg135, expect 0x0182) and LOS/LOL status. 0 = ID ok */
int si5324_check(void);
int si570_present(void);

/* exposed for the host unit test */
int fru_parse(const uint8_t *buf, unsigned len, int print);

#endif
