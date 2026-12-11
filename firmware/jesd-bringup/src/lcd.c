/* KC705 16x2 character LCD (HD44780, 4-bit, write only) on the ADI axi_gpio_lcd:
 * bits [3:0] DB4..DB7, [4] RW, [5] RS, [6] E. */
#include "lcd.h"
#include "board.h"

#define LCD_RS (1u << 5)
#define LCD_E  (1u << 6)

static void nibble(unsigned rs, unsigned v)
{
	uint32_t d = (v & 0xF) | (rs ? LCD_RS : 0);
	reg_wr(GPIO_LCD_BASE + GPIO_DATA, d);
	delay_us(1);
	reg_wr(GPIO_LCD_BASE + GPIO_DATA, d | LCD_E);
	delay_us(1);
	reg_wr(GPIO_LCD_BASE + GPIO_DATA, d);
	delay_us(50);
}

static void lcd_byte(unsigned rs, unsigned v)
{
	nibble(rs, v >> 4);
	nibble(rs, v);
}

void lcd_init(void)
{
	reg_wr(GPIO_LCD_BASE + GPIO_TRI, 0);
	reg_wr(GPIO_LCD_BASE + GPIO_DATA, 0);
	delay_ms(50);
	nibble(0, 0x3); delay_ms(5);
	nibble(0, 0x3); delay_us(200);
	nibble(0, 0x3); delay_us(200);
	nibble(0, 0x2); delay_us(200);
	lcd_byte(0, 0x28);   /* 4-bit, 2 lines, 5x8 */
	lcd_byte(0, 0x0C);   /* display on, no cursor */
	lcd_byte(0, 0x01);   /* clear */
	delay_ms(2);
	lcd_byte(0, 0x06);   /* entry mode: increment */
}

static void line(unsigned addr, const char *s)
{
	int i;
	lcd_byte(0, 0x80 | addr);
	for (i = 0; i < 16; i++)
		lcd_byte(1, (s && *s) ? (unsigned char)*s++ : ' ');
}

void lcd_print(const char *l1, const char *l2)
{
	line(0x00, l1);
	line(0x40, l2);
}
