#ifndef EMU_H
#define EMU_H
#include <stdint.h>
struct emu {
	uint32_t fmc_out, fmc_tri, misc_out, misc_in, leds;
	uint32_t clk_hz[8];
	uint32_t uptime_hi_latch;
	uint32_t ad9528_sysref_ctrl;
	unsigned ad9528_writes, spi_frames;
	int ad9378_4wire, ad9378_dead, ad9528_dead, fru_present, sysref_req_broken;
	int lcd_present, lcd_reinits;
	char lcd[32];   /* LCD text buffer, chars 0..15 line 1 */
	uint32_t gpio_stuck_mask, gpio_stuck_val;
};
extern struct emu emu;
void emu_reset(void);
void emu_build_fru(uint8_t *img);
uint8_t emu_ad9528_reg(uint16_t a);
#endif
