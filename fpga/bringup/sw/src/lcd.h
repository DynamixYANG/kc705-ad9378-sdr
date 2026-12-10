/* KC705 16x2 character LCD (rtl/axi_lcd1602.v): the hardware refreshes the panel by itself. */
#ifndef LCD_H
#define LCD_H

/* 0 if the LCD block answers with its ID */
int lcd_present(void);
/* write one line (0 or 1); shorter text is padded with spaces, longer is cut at 16 */
void lcd_line(int line, const char *text);
/* re-run the panel initialisation (after the panel was replugged) */
void lcd_reinit(void);

#endif
