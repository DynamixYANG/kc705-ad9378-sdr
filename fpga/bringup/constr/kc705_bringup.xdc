###############################################################################
## KC705 board pins and timing for the bring-up image (xc7k325tffg900-2).
## Pins per UG810 / KC705 master XDC (cross-checked with ADI hdl kc705 and LiteX kc705).
###############################################################################

set_property CFGBVS VCCO [current_design]
set_property CONFIG_VOLTAGE 2.5 [current_design]
set_property BITSTREAM.GENERAL.COMPRESS TRUE [current_design]
# USR_ACCESS register = bitstream build time, read back by the firmware
set_property BITSTREAM.CONFIG.USR_ACCESS TIMESTAMP [current_design]

# 200 MHz system clock (SYSCLK_P/N) and CPU_RESET push button (active high)
set_property -dict {PACKAGE_PIN AD12 IOSTANDARD LVDS} [get_ports sys_clk_p]
set_property -dict {PACKAGE_PIN AD11 IOSTANDARD LVDS} [get_ports sys_clk_n]
create_clock -name sys_clk_200 -period 5.000 [get_ports sys_clk_p]
set_property -dict {PACKAGE_PIN AB7 IOSTANDARD LVCMOS15} [get_ports sys_rst]

# USB-UART (CP2103), 115200 8N1
set_property -dict {PACKAGE_PIN M19 IOSTANDARD LVCMOS25} [get_ports uart_rxd]
set_property -dict {PACKAGE_PIN K24 IOSTANDARD LVCMOS25} [get_ports uart_txd]

# I2C main bus to the PCA9548 mux (Si570, FMC HPC/LPC, Si5324, ...)
set_property -dict {PACKAGE_PIN K21 IOSTANDARD LVCMOS25 DRIVE 8 SLEW SLOW} [get_ports iic_scl]
set_property -dict {PACKAGE_PIN L21 IOSTANDARD LVCMOS25 DRIVE 8 SLEW SLOW} [get_ports iic_sda]
set_property -dict {PACKAGE_PIN P23 IOSTANDARD LVCMOS25} [get_ports iic_mux_rst_n]

# 16x2 character LCD (HD44780, 4-bit, level shifted on the board), bank 33 at 1.5 V
set_property -dict {PACKAGE_PIN AA13 IOSTANDARD LVCMOS15} [get_ports {lcd_db[0]}]   ;# LCD_DB4_LS
set_property -dict {PACKAGE_PIN AA10 IOSTANDARD LVCMOS15} [get_ports {lcd_db[1]}]   ;# LCD_DB5_LS
set_property -dict {PACKAGE_PIN AA11 IOSTANDARD LVCMOS15} [get_ports {lcd_db[2]}]   ;# LCD_DB6_LS
set_property -dict {PACKAGE_PIN Y10  IOSTANDARD LVCMOS15} [get_ports {lcd_db[3]}]   ;# LCD_DB7_LS
set_property -dict {PACKAGE_PIN AB10 IOSTANDARD LVCMOS15} [get_ports lcd_e]         ;# LCD_E_LS
set_property -dict {PACKAGE_PIN Y11  IOSTANDARD LVCMOS15} [get_ports lcd_rs]        ;# LCD_RS_LS
set_property -dict {PACKAGE_PIN AB13 IOSTANDARD LVCMOS15} [get_ports lcd_rw]        ;# LCD_RW_LS
set_false_path -to [get_ports {lcd_db[*] lcd_e lcd_rs lcd_rw}]

# User LEDs, DIP switches, push buttons
set_property -dict {PACKAGE_PIN AB8  IOSTANDARD LVCMOS15} [get_ports {led[0]}]
set_property -dict {PACKAGE_PIN AA8  IOSTANDARD LVCMOS15} [get_ports {led[1]}]
set_property -dict {PACKAGE_PIN AC9  IOSTANDARD LVCMOS15} [get_ports {led[2]}]
set_property -dict {PACKAGE_PIN AB9  IOSTANDARD LVCMOS15} [get_ports {led[3]}]
set_property -dict {PACKAGE_PIN AE26 IOSTANDARD LVCMOS25} [get_ports {led[4]}]
set_property -dict {PACKAGE_PIN G19  IOSTANDARD LVCMOS25} [get_ports {led[5]}]
set_property -dict {PACKAGE_PIN E18  IOSTANDARD LVCMOS25} [get_ports {led[6]}]
set_property -dict {PACKAGE_PIN F16  IOSTANDARD LVCMOS25} [get_ports {led[7]}]
set_property -dict {PACKAGE_PIN Y29  IOSTANDARD LVCMOS25} [get_ports {dip_sw[0]}]
set_property -dict {PACKAGE_PIN W29  IOSTANDARD LVCMOS25} [get_ports {dip_sw[1]}]
set_property -dict {PACKAGE_PIN AA28 IOSTANDARD LVCMOS25} [get_ports {dip_sw[2]}]
set_property -dict {PACKAGE_PIN Y28  IOSTANDARD LVCMOS25} [get_ports {dip_sw[3]}]
set_property -dict {PACKAGE_PIN G12  IOSTANDARD LVCMOS25} [get_ports {btn[0]}]   ;# center
set_property -dict {PACKAGE_PIN AA12 IOSTANDARD LVCMOS15} [get_ports {btn[1]}]   ;# north
set_property -dict {PACKAGE_PIN AB12 IOSTANDARD LVCMOS15} [get_ports {btn[2]}]   ;# south
set_property -dict {PACKAGE_PIN AC6  IOSTANDARD LVCMOS15} [get_ports {btn[3]}]   ;# west
set_property -dict {PACKAGE_PIN AG5  IOSTANDARD LVCMOS15} [get_ports {btn[4]}]   ;# east

# Si5324 jitter attenuator (10GbE reference for the SFP+ cage)
set_property -dict {PACKAGE_PIN AE20 IOSTANDARD LVCMOS25} [get_ports si5324_rst_n]
set_property -dict {PACKAGE_PIN AG24 IOSTANDARD LVCMOS25} [get_ports si5324_int]
set_property PACKAGE_PIN L8 [get_ports si5324_clk_p]   ;# GTX reference clock input pin
set_property PACKAGE_PIN L7 [get_ports si5324_clk_n]

# Si570 programmable USER_CLOCK (156.25 MHz at power-up)
set_property -dict {PACKAGE_PIN K28 IOSTANDARD LVDS_25} [get_ports si570_clk_p]
set_property -dict {PACKAGE_PIN K29 IOSTANDARD LVDS_25} [get_ports si570_clk_n]

# SMA_MGT_REFCLK and USER_SMA_CLOCK SMA inputs (optional, for checking an external generator)
set_property PACKAGE_PIN J8 [get_ports sma_mgt_refclk_p]
set_property PACKAGE_PIN J7 [get_ports sma_mgt_refclk_n]
set_property -dict {PACKAGE_PIN L25 IOSTANDARD LVDS_25 DIFF_TERM TRUE} [get_ports user_sma_clk_p]
set_property -dict {PACKAGE_PIN K25 IOSTANDARD LVDS_25 DIFF_TERM TRUE} [get_ports user_sma_clk_n]

# ---------------------------------------------------------------- timing
# Measured clocks: declare the fastest expected rate so the counters close timing at that rate.
create_clock -name fmc_gbtclk1   -period 3.255 [get_ports fmc_gbtclk1_p]    ;# up to 307.2 MHz
create_clock -name fmc_gbtclk0   -period 3.255 [get_ports fmc_gbtclk0_p]
create_clock -name fmc_sysref    -period 8.000 [get_ports sysref_p]         ;# SYSREF <= 125 MHz
create_clock -name si5324_clk    -period 3.200 [get_ports si5324_clk_p]
create_clock -name si570_clk     -period 3.200 [get_ports si570_clk_p]
create_clock -name sma_mgt_clk   -period 3.200 [get_ports sma_mgt_refclk_p]
create_clock -name user_sma_clk  -period 3.200 [get_ports user_sma_clk_p]

# The counters only cross into the CPU clock through xpm_cdc_gray (constrained by the XPM macro).
set_clock_groups -asynchronous \
  -group [get_clocks -include_generated_clocks sys_clk_200] \
  -group [get_clocks fmc_gbtclk1] -group [get_clocks fmc_gbtclk0] -group [get_clocks fmc_sysref] \
  -group [get_clocks si5324_clk] -group [get_clocks si570_clk] -group [get_clocks sma_mgt_clk] \
  -group [get_clocks user_sma_clk]

# USER_SMA_CLOCK may not sit on a clock-capable pair on every board revision.
set_property CLOCK_DEDICATED_ROUTE FALSE [get_nets -of [get_pins i_ibufds_user_sma/O]]

# Slow board I/O and static FMC control lines: no timing relationship.
set_false_path -to   [get_ports {led[*] uart_txd iic_mux_rst_n si5324_rst_n}]
set_false_path -from [get_ports {dip_sw[*] btn[*] uart_rxd sys_rst si5324_int}]
set_false_path -to   [get_ports {ad9378_* ad9528_* rx_sync_* rx_os_sync_* sysref_out_*}]
set_false_path -from [get_ports {ad9378_* tx_sync_* tx_sync_1_*}]
# SPI runs at 100 MHz / 32 = 3.125 MHz, generated by the AXI Quad SPI core from its own registers.
set_false_path -to   [get_ports {spi_clk spi_mosi spi_csn_*}]
set_false_path -from [get_ports spi_miso]
