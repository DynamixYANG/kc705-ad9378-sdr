/* KC705 16x2 character LCD: text buffer in rtl/axi_lcd1602.v. */
#include "lcd.h"
#include "board.h"
#include "hw.h"

int lcd_present(void)
{
	return reg_rd(LCD_BASE + LCD_BLOCK_ID) == LCD_BLOCK_ID_VALUE ? 0 : -1;
}

void lcd_line(int line, const char *text)
{
	char c[16];
	int i, end = 0;
	if (line < 0 || line > 1)
		return;
	for (i = 0; i < 16; i++) {
		if (!end && text[i] == '\0')
			end = 1;
		c[i] = end ? ' ' : text[i];
	}
	for (i = 0; i < 4; i++)
		reg_wr(LCD_BASE + LCD_TEXT(4 * line + i),
		       (uint32_t)(uint8_t)c[4 * i] | (uint32_t)(uint8_t)c[4 * i + 1] << 8 |
		       (uint32_t)(uint8_t)c[4 * i + 2] << 16 | (uint32_t)(uint8_t)c[4 * i + 3] << 24);
}

void lcd_read(char *out)
{
	int k, i;
	for (k = 0; k < 8; k++) {
		uint32_t v = reg_rd(LCD_BASE + LCD_TEXT(k));
		for (i = 0; i < 4; i++) {
			char c = (char)(v >> (8 * i));
			out[4 * k + i] = (c >= 0x20 && c < 0x7F) ? c : '?';
		}
	}
	out[32] = '\0';
}

void lcd_reinit(void)
{
	reg_wr(LCD_BASE + LCD_CTRL, 1);
}
