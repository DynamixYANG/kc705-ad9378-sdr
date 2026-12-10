/* KC705 I2C devices used by the bring-up: bus scan, FMC FRU EEPROM, Si5324, Si570 presence. */
#include <string.h>
#include "board_i2c.h"
#include "board.h"
#include "iic.h"

void i2c_scan(void)
{
	unsigned ch, a;
	static const char *const names[8] = {"Si570", "FMC HPC", "FMC LPC", "EEPROM", "SFP", "HDMI", "DDR3", "Si5324"};

	for (ch = 0; ch < 8; ch++) {
		if (iic_mux_select(ch)) {
			cprintf("    PCA9548 mux @0x%02x does not answer\r\n", IIC_MUX_ADDR);
			return;
		}
		cprintf("    mux ch%u %-8s:", ch, names[ch]);
		for (a = 0x08; a < 0x78; a++) {
			if (a == IIC_MUX_ADDR)
				continue;
			if (iic_probe((uint8_t)a))
				cprintf(" 0x%02x", a);
		}
		cprintf("\r\n");
	}
}

static void print_field(const char *name, const uint8_t *f, unsigned len, unsigned type)
{
	unsigned i;
	cprintf("    %-14s: ", name);
	if (type == 3) {   /* 8-bit ASCII + Latin 1 */
		for (i = 0; i < len; i++)
			cprintf("%c", (f[i] >= 32 && f[i] < 127) ? f[i] : '.');
	} else {
		for (i = 0; i < len; i++)
			cprintf("%02x", f[i]);
	}
	cprintf("\r\n");
}

static unsigned sum8(const uint8_t *p, unsigned n)
{
	unsigned s = 0;
	while (n--)
		s += *p++;
	return s & 0xFF;
}

/* IPMI Platform Management FRU Information Storage Definition v1.0, board info area */
int fru_parse(const uint8_t *buf, unsigned len, int print)
{
	static const char *const field_names[] = {"manufacturer", "product name", "serial number", "part number", "FRU file ID"};
	unsigned off, area_len, pos, i;

	if (len < 8 || buf[0] != 0x01 || sum8(buf, 8) != 0)
		return -1;   /* common header missing or bad checksum */
	off = buf[3] * 8u;
	if (off == 0 || off + 6 > len)
		return -2;   /* no board area */
	area_len = buf[off + 1] * 8u;
	if (area_len < 8 || off + area_len > len || sum8(buf + off, area_len) != 0)
		return -3;
	pos = off + 6;   /* format version, length, language, 3 bytes manufacturing date */
	for (i = 0; i < 5 && pos < off + area_len; i++) {
		uint8_t tl = buf[pos++];
		unsigned flen = tl & 0x3F;
		if (tl == 0xC1)
			break;
		if (pos + flen > off + area_len)
			return -4;
		if (print)
			print_field(field_names[i], buf + pos, flen, tl >> 6);
		pos += flen;
	}
	return 0;
}

int fmc_fru_read(int verbose)
{
	static uint8_t buf[256];
	uint8_t a;
	unsigned alen, off;
	int ret = -10;

	if (iic_mux_select(IIC_CH_FMC_HPC))
		return -11;
	for (a = 0x50; a <= 0x57; a++)
		if (iic_probe(a))
			break;
	if (a > 0x57) {
		cprintf("    no EEPROM at 0x50..0x57 on the FMC HPC I2C bus (card not seated, or no FRU)\r\n");
		return -12;
	}
	cprintf("    FMC HPC EEPROM at 0x%02x\r\n", a);
	/* small parts (24C02) take a 1-byte offset, larger ones a 2-byte offset: try both */
	for (alen = 1; alen <= 2; alen++) {
		memset(buf, 0xFF, sizeof(buf));
		for (off = 0; off < sizeof(buf); off += 16)
			if (iic_read_reg(a, (uint16_t)off, alen, buf + off, 16))
				break;
		if (off < sizeof(buf))
			continue;
		ret = fru_parse(buf, sizeof(buf), 0);
		if (ret == 0) {
			fru_parse(buf, sizeof(buf), 1);
			return 0;
		}
	}
	cprintf("    EEPROM content is not a valid IPMI FRU (code %d)\r\n", ret);
	if (verbose) {
		for (off = 0; off < 64; off++)
			cprintf("%s%02x", (off % 16) ? " " : "\r\n    ", buf[off]);
		cprintf("\r\n");
	}
	return ret;
}

int si5324_check(void)
{
	uint8_t id[2], st[3];
	unsigned partnum;

	if (iic_mux_select(IIC_CH_SI5324))
		return -11;
	if (iic_read_reg(0x68, 134, 1, id, 2)) {
		cprintf("    Si5324 @0x68 does not answer\r\n");
		return -1;
	}
	/* reg134:reg135 read 0x01 0x82 on a real KC705: a 16-bit device ID, not the
	 * PARTNUM[11:0]/REVID[3:0] split some Si53xx documents describe */
	partnum = ((unsigned)id[0] << 8) | id[1];
	cprintf("    Si5324 device ID 0x%04x (reg134 0x%02x, reg135 0x%02x, expect 0x0182)\r\n",
		partnum, id[0], id[1]);
	if (iic_read_reg(0x68, 128, 1, st, 3) == 0)
		cprintf("    Si5324 reg128 CK_ACTV 0x%02x, reg129 LOS 0x%02x, reg130 LOL 0x%02x "
			"(unconfigured after power-up, LOL expected)\r\n", st[0], st[1], st[2]);
	return partnum == 0x0182 ? 0 : -2;
}

int si570_present(void)
{
	if (iic_mux_select(IIC_CH_SI570))
		return 0;
	return iic_probe(0x5D);
}
