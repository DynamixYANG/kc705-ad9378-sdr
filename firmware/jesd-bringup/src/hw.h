/*
 * KC705 + AD9378-2 JESD204B link bring-up: hardware map of the main design
 * (fpga/projects/kc705_ad9378, ADI hdl_2023_r2 kc705 base + ad9378_bd.tcl).
 */
#ifndef JESD_HW_H
#define JESD_HW_H

#include <stdint.h>

/* ---- ADI kc705 base (projects/common/kc705/kc705_system_bd.tcl) */
#define GPIO_BASE        0x40000000u   /* axi_gpio: ch1 = gpio[31:0], ch2 = gpio[63:32] */
#define GPIO_LCD_BASE    0x40010000u   /* axi_gpio_lcd: [3:0] DB4..DB7, [4] RW, [5] RS, [6] E */
#define UART_BASE        0x40600000u
#define TIMER_BASE       0x41C00000u
#define SPI_BASE         0x44A70000u
#define SYSID_BASE       0x45000000u
#define CLKGEN_BASE      0x43C00000u   /* axi_ad9378_clkgen: device clock */

/* ---- JESD cores, MicroBlaze register window (fpga/README.md, firmware/kc705-cfgd/README.md) */
#define REG_WINDOW       0x7C000000u
#define TX_XCVR_BASE     (REG_WINDOW + 0x10000u)
#define ORX_XCVR_BASE    (REG_WINDOW + 0x11000u)
#define TX_JESD_BASE     (REG_WINDOW + 0x14000u)   /* 16 KB */
#define ORX_JESD_BASE    (REG_WINDOW + 0x18000u)   /* 16 KB */
#define TX_TPL_BASE      (REG_WINDOW + 0x12000u)   /* 8 KB */
#define ORX_TPL_BASE     (REG_WINDOW + 0x1C000u)   /* 8 KB */
#define PANEL_BASE       (REG_WINDOW + 0x9000u)    /* regmap PANEL: LEDs / LCD driven by the FPGA */
#define PANEL_ERRORS     0x08u                      /* write any value: clear latched errors */

/* ---- axi_gpio bits (rtl system_top.v): ch2 holds gpio 63..32 */
#define GPIO_DATA   0x00u
#define GPIO_TRI    0x04u
#define GPIO2_DATA  0x08u
#define GPIO2_TRI   0x0Cu
#define G2(n)       (1u << ((n) - 32))
#define G_ORX_TDD_SEL     G2(60)
#define G_AD9528_RESETB   G2(59)
#define G_AD9528_SREQ     G2(58)
#define G_TX1_EN          G2(57)
#define G_TX2_EN          G2(56)
#define G_ORX1_EN         G2(55)
#define G_ORX2_EN         G2(54)
#define G_AD9378_TEST     G2(53)
#define G_AD9378_RESETB   G2(52)
#define G_AD9378_GPINT    G2(51)
#define G_OUTPUTS         (G_ORX_TDD_SEL | G_AD9528_RESETB | G_AD9528_SREQ | G_TX1_EN | G_TX2_EN | \
                           G_ORX1_EN | G_ORX2_EN | G_AD9378_TEST | G_AD9378_RESETB)

/* ---- AXI UART Lite */
#define UART_RX_FIFO  0x00u
#define UART_TX_FIFO  0x04u
#define UART_STAT     0x08u
#define UART_STAT_RX_VALID  (1u << 0)

/* ---- AXI Timer (timer 0 free-running up counter) */
#define TMR_TCSR0   0x00u
#define TMR_TLR0    0x04u
#define TMR_TCR0    0x08u
#define CPU_HZ      100000000u
#define TICKS_PER_US (CPU_HZ / 1000000u)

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
#define SPI_CS_AD9378   0u
#define SPI_CS_AD9528   1u

#endif
