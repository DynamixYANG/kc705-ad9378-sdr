#ifndef JESD_LCD_H
#define JESD_LCD_H
void lcd_init(void);
void lcd_print(const char *line1, const char *line2);   /* 16 characters each, padded */
#endif
