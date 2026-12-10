#ifndef JESD_BOARD_H
#define JESD_BOARD_H

#include <stdint.h>
#include <stdio.h>
#include "hw.h"

#define cprintf printf

static inline uint32_t reg_rd(uint32_t a) { return *(volatile uint32_t *)a; }
static inline void reg_wr(uint32_t a, uint32_t v) { *(volatile uint32_t *)a = v; }

void board_init(void);
uint32_t ticks(void);
void delay_us(uint32_t us);
void delay_ms(uint32_t ms);

int uart_getc_nb(void);
int uart_getline(char *buf, int len);

void gpio_set(uint32_t mask, uint32_t val);   /* gpio 63..32 (G2 bits) */
uint32_t gpio_get(void);

#endif
