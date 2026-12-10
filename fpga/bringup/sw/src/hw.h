/*
 * KC705 + AD9378 bring-up firmware: hardware map.
 * Base addresses are fixed in scripts/bd.tcl; register layouts per the Xilinx product guides
 * (AXI GPIO PG144, AXI Quad SPI PG153, AXI UART Lite PG142) and rtl/bringup_freq_counter.v.
 */
#ifndef BRINGUP_HW_H
#define BRINGUP_HW_H

#include <stdint.h>

/* ---- base addresses (scripts/bd.tcl) */
#define GPIO_FMC_BASE   0x40000000u
#define GPIO_MISC_BASE  0x40010000u
#define GPIO_BD_BASE    0x40020000u
#define UART_BASE       0x40600000u
#define IIC_BASE        0x40800000u
#define SPI_BASE        0x44A00000u
#define FC_BASE         0x44A10000u
#define LCD_BASE        0x44A20000u

/* ---- AXI GPIO */
#define GPIO_DATA   0x00u
#define GPIO_TRI    0x04u   /* 1 = input */
#define GPIO2_DATA  0x08u
#define GPIO2_TRI   0x0Cu

/* gpio_fmc bit order (rtl/system_top.v) */
#define FMC_AD9378_GPIO_MASK  0x0007FFFFu   /* [18:0] AD9378 GPIO_0..18 */
#define FMC_AD9378_GPINT      (1u << 19)
#define FMC_AD9378_RESETB     (1u << 20)
#define FMC_AD9378_TEST       (1u << 21)
#define FMC_AD9378_TX1_EN     (1u << 22)
#define FMC_AD9378_TX2_EN     (1u << 23)
#define FMC_AD9378_RX1_EN     (1u << 24)
#define FMC_AD9378_RX2_EN     (1u << 25)
#define FMC_AD9528_SYSREF_REQ (1u << 26)
#define FMC_AD9528_RESETB     (1u << 27)
#define FMC_OUTPUTS_DEFAULT   0x0FF00000u   /* bits driven by default (bd.tcl C_TRI_DEFAULT) */

/* gpio_misc */
#define MISC_O_RX_SYNC        (1u << 0)
#define MISC_O_RX_OS_SYNC     (1u << 1)
#define MISC_O_SYSREF_OUT     (1u << 2)
#define MISC_O_SI5324_RST_N   (1u << 3)
#define MISC_O_IIC_MUX_RST_N  (1u << 4)
#define MISC_I_TX_SYNC        (1u << 0)
#define MISC_I_TX_SYNC_1      (1u << 1)
#define MISC_I_SI5324_INT     (1u << 2)

/* gpio_bd: ch1 LED0..5 (LED6/7 are hardware heartbeats), ch2 DIP[3:0] + buttons C,N,S,W,E */
#define LED_ALIVE   (1u << 0)
#define LED_CLK     (1u << 1)
#define LED_SPI     (1u << 2)
#define LED_REFCLK  (1u << 3)
#define LED_SYSREF  (1u << 4)
#define LED_PASS    (1u << 5)

/* ---- AXI UART Lite */
#define UART_RX_FIFO  0x00u
#define UART_TX_FIFO  0x04u
#define UART_STAT     0x08u
#define UART_STAT_RX_VALID  (1u << 0)

/* ---- AXI Quad SPI (standard mode) */
#define SPI_SRR     0x40u
#define SPI_CR      0x60u
#define SPI_SR      0x64u
#define SPI_DTR     0x68u
#define SPI_DRR     0x6Cu
#define SPI_SSR     0x70u
#define SPI_CR_SPE          (1u << 1)
#define SPI_CR_MASTER       (1u << 2)
#define SPI_CR_TXFIFO_RST   (1u << 5)
#define SPI_CR_RXFIFO_RST   (1u << 6)
#define SPI_CR_MANUAL_SS    (1u << 7)
#define SPI_CR_INHIBIT      (1u << 8)
#define SPI_SR_RX_EMPTY     (1u << 0)
#define SPI_SR_TX_EMPTY     (1u << 2)
#define SPI_CS_AD9378   0u   /* ss_o[0] -> FMC LA09_P SPI_CS0 */
#define SPI_CS_AD9528   1u   /* ss_o[1] -> FMC LA09_N SPI_CS1 */

/* ---- bring-up frequency counter (rtl/bringup_freq_counter.v, docs/regmap_bringup.yaml) */
#define FC_BLOCK_ID     0x00u
#define FC_DEVICE_ID    0x04u
#define FC_BUILD_TIME   0x08u
#define FC_SCRATCH      0x0Cu
#define FC_NUM_CH       0x10u
#define FC_GATE_CYCLES  0x14u
#define FC_GATE_COUNT   0x18u
#define FC_REF_HZ       0x1Cu
#define FC_UPTIME_LO    0x20u
#define FC_UPTIME_HI    0x24u
#define FC_FREQ(n)      (0x40u + 4u * (n))
#define FC_TOTAL(n)     (0x80u + 4u * (n))
#define FC_BLOCK_ID_VALUE  0x42520001u

/* 16x2 LCD (rtl/axi_lcd1602.v) */
#define LCD_BLOCK_ID    0x00u
#define LCD_CTRL        0x04u       /* write bit0: re-init panel; read bit0: ready */
#define LCD_TEXT(k)     (0x10u + 4u * (k))   /* k = 0..7, 4 chars each, char 4k in bits 7:0 */
#define LCD_BLOCK_ID_VALUE 0x4C434431u
#define FC_DEVICE_ID_VALUE 0x4B373035u

enum fc_channel {
	FC_CH_FMC_REFCLK = 0,  /* FMC GBTCLK1: AD9528 OUT1 -> FPGA GTX refclk */
	FC_CH_FMC_GBTCLK0,     /* FMC GBTCLK0: not fitted on ADRV9009-W style cards */
	FC_CH_FMC_SYSREF,      /* FMC LA00_CC: AD9528 OUT3 -> FPGA SYSREF */
	FC_CH_SI5324,          /* KC705 Si5324 output (10GbE refclk) */
	FC_CH_SI570,           /* KC705 Si570 USER_CLOCK, 156.25 MHz at power-up */
	FC_CH_SMA_MGT,         /* KC705 SMA_MGT_REFCLK */
	FC_CH_USER_SMA,        /* KC705 USER_SMA_CLOCK */
	FC_CH_SYSCLK,          /* KC705 200 MHz SYSCLK, counter self-check */
	FC_NUM_CHANNELS
};

#endif
