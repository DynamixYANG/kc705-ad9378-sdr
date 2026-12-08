/* AD9378 (Talise family) bring-up checks over SPI, see ad9378.h. */
#include "ad9378.h"
#include "board.h"
#include "spi.h"

#define TAL_SPI_INTERFACE_CONFIG_A   0x0000
#define TAL_SPI_INTERFACE_CONFIG_B   0x0001
#define TAL_PRODUCT_ID_0             0x0004
#define TAL_PRODUCT_ID_1             0x0005
#define TAL_SCRATCH_PAD              0x000A
#define TAL_VENDOR_ID_0              0x000C
#define TAL_VENDOR_ID_1              0x000D
#define TAL_SCRATCH_PAD_UPPER        0x3EE0
#define TAL_SCRATCH_PAD_RO_UPPER     0x3EE1
#define TAL_GPIO_DIR_7_0             0x10C0
#define TAL_GPIO_DIR_15_8            0x10C1
#define TAL_GPIO_DIR_18_16           0x10C2
#define TAL_GPIO_SPI_SOURCE_7_0      0x10C3
#define TAL_GPIO_SPI_SOURCE_15_8     0x10C4
#define TAL_GPIO_SPI_SOURCE_18_16    0x10C5
#define TAL_GPIO_SPI_READ_7_0        0x10C6
#define TAL_GPIO_SPI_READ_15_8       0x10C7
#define TAL_GPIO_SPI_READ_18_16      0x10C8
#define TAL_GPIO_SRC_CTRL_LOWER      0x10C9
#define TAL_GPIO_SRC_CTRL_UPPER      0x10CA
#define TAL_GPIO_SRC_CTRL_EXTRA      0x10CB

#define GPIO_MASK 0x7FFFFu

int ad9378_write(uint16_t addr, uint8_t val) { return spi_reg_write(SPI_CS_AD9378, addr, val); }
int ad9378_read(uint16_t addr, uint8_t *val) { return spi_reg_read(SPI_CS_AD9378, addr, val); }

void ad9378_reset(void)
{
	fmc_write(FMC_AD9378_TEST | FMC_AD9378_TX1_EN | FMC_AD9378_TX2_EN |
		  FMC_AD9378_RX1_EN | FMC_AD9378_RX2_EN, 0);
	fmc_write(FMC_AD9378_RESETB, 0);
	delay_ms(10);
	fmc_write(FMC_AD9378_RESETB, FMC_AD9378_RESETB);
	delay_ms(50);
}

const char *ad9378_product_name(uint8_t id)
{
	switch (id) {
	case 1: return "AD9379 (TDD)";
	case 2: return "AD9378-1 (Rx only)";
	case 3: return "AD9378-2 (Tx/ORx)";
	default: return "not an AD9378/AD9379 code (ADRV9009 or other Talise part?)";
	}
}

static int check(const char *what, uint16_t addr, uint8_t got, uint8_t want, int spi_err)
{
	if (spi_err) {
		cprintf("    %-34s reg 0x%04x: SPI transfer error\r\n", what, addr);
		return 1;
	}
	cprintf("    %-34s reg 0x%04x = 0x%02x (expect 0x%02x) %s\r\n", what, addr, got, want,
		got == want ? "ok" : "MISMATCH");
	return got != want;
}

static int write_check(const char *what, uint16_t addr, uint8_t val)
{
	uint8_t r = 0;
	int e = ad9378_write(addr, val);
	e |= ad9378_read(addr, &r);
	return check(what, addr, r, val, e);
}

int ad9378_spi_verify(struct ad9378_id *id)
{
	int fails = 0, e;
	uint8_t v = 0;

	/* Before configuration the part may still be in 3-wire mode (SDO high-Z): informational */
	e = ad9378_read(TAL_VENDOR_ID_0, &v);
	cprintf("    before SPI config, VENDOR_ID_0 reads 0x%02x%s\r\n", v, e ? " (SPI error)" : "");

	/* TALISE_setSpiSettings with the ADRV9009 default: MSB first, address ascend, 4-wire,
	 * single-instruction mode */
	e = ad9378_write(TAL_SPI_INTERFACE_CONFIG_A, 0x24 | 0x18);
	e |= ad9378_write(TAL_SPI_INTERFACE_CONFIG_B, 0x80);
	if (e) {
		cprintf("    SPI controller error while configuring the AD9378 SPI port\r\n");
		return 99;
	}

	/* TALISE_verifySpiReadWrite */
	e = ad9378_read(TAL_VENDOR_ID_0, &id->vendor_id[0]);
	fails += check("vendor ID 0", TAL_VENDOR_ID_0, id->vendor_id[0], 0x56, e);
	e = ad9378_read(TAL_VENDOR_ID_1, &id->vendor_id[1]);
	fails += check("vendor ID 1", TAL_VENDOR_ID_1, id->vendor_id[1], 0x04, e);
	fails += write_check("scratch pad write 0xB6", TAL_SCRATCH_PAD, 0xB6);
	fails += write_check("scratch pad write 0x49", TAL_SCRATCH_PAD, 0x49);
	e = ad9378_read(TAL_SCRATCH_PAD_RO_UPPER, &v);
	fails += check("upper read-only scratch", TAL_SCRATCH_PAD_RO_UPPER, v, 0xA5, e);
	fails += write_check("upper scratch pad write 0xB6", TAL_SCRATCH_PAD_UPPER, 0xB6);
	fails += write_check("upper scratch pad write 0x49", TAL_SCRATCH_PAD_UPPER, 0x49);

	/* identity */
	e = ad9378_read(TAL_PRODUCT_ID_0, &id->product_id);
	e |= ad9378_read(TAL_PRODUCT_ID_1, &id->silicon_rev);
	if (e) {
		fails++;
	} else {
		cprintf("    product ID 0x%02x: %s\r\n", id->product_id, ad9378_product_name(id->product_id));
		cprintf("    silicon rev 0x%02x (%X.%X)%s\r\n", id->silicon_rev, id->silicon_rev >> 4,
			id->silicon_rev & 0xF, id->silicon_rev < 0xB1 ? " - below 0xB1, Talise API refuses it" : "");
	}
	return fails;
}

static int tal_gpio_write3(uint16_t base, uint32_t v)
{
	int e = ad9378_write(base, (uint8_t)(v & 0xFF));
	e |= ad9378_write((uint16_t)(base + 1), (uint8_t)((v >> 8) & 0xFF));
	e |= ad9378_write((uint16_t)(base + 2), (uint8_t)((v >> 16) & 0x07));
	return e;
}

static int tal_gpio_read3(uint16_t base, uint32_t *v)
{
	uint8_t b0 = 0, b1 = 0, b2 = 0;
	int e = ad9378_read(base, &b0);
	e |= ad9378_read((uint16_t)(base + 1), &b1);
	e |= ad9378_read((uint16_t)(base + 2), &b2);
	*v = ((uint32_t)(b2 & 0x07) << 16) | ((uint32_t)b1 << 8) | b0;
	return e;
}

static int pattern(int i, uint32_t *p)
{
	/* walking one, walking zero, then all-zero / all-one / alternating */
	if (i < 19) {
		*p = 1u << i;
	} else if (i < 38) {
		*p = ~(1u << (i - 19)) & GPIO_MASK;
	} else {
		static const uint32_t fixed[] = {0x00000, GPIO_MASK, 0x55555, 0x2AAAA};
		if (i - 38 >= 4)
			return 0;
		*p = fixed[i - 38];
	}
	return 1;
}

int32_t ad9378_gpio_loop_test(void)
{
	uint32_t errs = 0, errs2 = 0, p, got;
	int i, e = 0;

	/* all GPIO_n in SPI bit-bang mode (source control nibble = 3) */
	e |= ad9378_write(TAL_GPIO_SRC_CTRL_LOWER, 0x33);
	e |= ad9378_write(TAL_GPIO_SRC_CTRL_UPPER, 0x33);
	e |= ad9378_write(TAL_GPIO_SRC_CTRL_EXTRA, 0x03);

	/* direction 1: AD9378 drives, FPGA listens */
	fmc_drive(FMC_AD9378_GPIO_MASK, 0);
	e |= tal_gpio_write3(TAL_GPIO_DIR_7_0, GPIO_MASK);
	for (i = 0; pattern(i, &p); i++) {
		e |= tal_gpio_write3(TAL_GPIO_SPI_SOURCE_7_0, p);
		delay_us(20);
		got = fmc_read() & GPIO_MASK;
		errs |= got ^ p;
	}
	if (errs)
		cprintf("    AD9378 -> FPGA mismatching GPIO bits: 0x%05x\r\n", (unsigned)errs);

	/* direction 2: FPGA drives, AD9378 listens (AD9378 outputs off first) */
	e |= tal_gpio_write3(TAL_GPIO_DIR_7_0, 0);
	delay_us(20);
	fmc_drive(FMC_AD9378_GPIO_MASK, 1);
	for (i = 0; pattern(i, &p); i++) {
		fmc_write(FMC_AD9378_GPIO_MASK, p);
		delay_us(20);
		e |= tal_gpio_read3(TAL_GPIO_SPI_READ_7_0, &got);
		errs2 |= (got & GPIO_MASK) ^ p;
	}
	if (errs2)
		cprintf("    FPGA -> AD9378 mismatching GPIO bits: 0x%05x\r\n", (unsigned)errs2);
	errs |= errs2;
	fmc_drive(FMC_AD9378_GPIO_MASK, 0);
	fmc_write(FMC_AD9378_GPIO_MASK, 0);

	/* back to defaults: inputs, source control 0 */
	e |= ad9378_write(TAL_GPIO_SRC_CTRL_LOWER, 0);
	e |= ad9378_write(TAL_GPIO_SRC_CTRL_UPPER, 0);
	e |= ad9378_write(TAL_GPIO_SRC_CTRL_EXTRA, 0);
	if (e)
		return -1;
	return (int32_t)errs;
}
