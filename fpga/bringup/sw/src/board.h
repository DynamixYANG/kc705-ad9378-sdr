/* KC705 bring-up firmware: register access, timing, console, GPIO, frequency counter, results. */
#ifndef BRINGUP_BOARD_H
#define BRINGUP_BOARD_H

#include <stdint.h>
#include <stdio.h>
#include "hw.h"

/* Integer-only newlib printf on the MicroBlaze (smaller than printf, no floats needed). */
#ifdef __MICROBLAZE__
#define cprintf iprintf
#define csprintf siprintf
#else
#define cprintf printf
#define csprintf sprintf
#endif

uint32_t reg_rd(uint32_t addr);
void reg_wr(uint32_t addr, uint32_t val);

/* time base: 100 MHz uptime counter in the frequency counter block; use differences only */
#define TICKS_PER_US 100u
uint32_t ticks(void);
void delay_us(uint32_t us);
void delay_ms(uint32_t ms);

/* console */
int uart_getc_nb(void);                 /* -1 if no character waiting */
int uart_key_pressed(void);             /* consumes the key */
int uart_getline(char *buf, int len);   /* blocking, with echo and backspace */

/* gpio_fmc: AD9378 / AD9528 control lines */
void fmc_init(void);
void fmc_write(uint32_t mask, uint32_t val);  /* sets the output latch of the masked bits */
void fmc_drive(uint32_t mask, int drive);     /* drive = 1: output, 0: high-Z input */
uint32_t fmc_read(void);                      /* pad levels */
uint32_t fmc_driven(void);                    /* bits currently driven */
uint32_t fmc_latch(void);                     /* output latch */

void misc_write(uint32_t mask, uint32_t val);
uint32_t misc_out(void);
uint32_t misc_read(void);

void leds_set(uint32_t mask, int on);
uint32_t switches_read(void);

/* frequency counter */
int fc_check(void);                                 /* 0 if the block answers correctly */
void fc_set_gate_ms(uint32_t ms);
uint32_t fc_gate_ms(void);
int fc_measure(uint32_t hz[FC_NUM_CHANNELS]);       /* waits for a fresh complete gate */
uint32_t fc_total(int ch);
const char *fc_name(int ch);
void print_hz(uint32_t hz);                         /* "245.760000 MHz" */
void print_build_time(uint32_t usr_access);

/* test bookkeeping */
enum result { R_PASS, R_FAIL, R_WARN, R_INFO };
void result(enum result r, const char *name, const char *detail);
void results_reset(void);
int results_fail(void);
int results_warn(void);
int results_pass(void);

#endif
