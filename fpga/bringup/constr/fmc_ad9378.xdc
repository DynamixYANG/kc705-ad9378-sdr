###############################################################################
## KC705 FMC HPC (J22) <-> AD9378 card, bring-up image.
##
## Pinout: AD9378-2CE01B customer card (connector P801), same as the main design's
## fpga/projects/kc705_ad9378/fmc_constr.xdc. It follows the ADI ADRV9009-W/PCBZ FMC pinout
## (AD9528 clock chip, SPI CS0 = transceiver, CS1 = AD9528) except six signals:
## TEST (D11), GPIO_18 (D12), GPIO_14 (G30), GPIO_13 (G31), GPIO_17 (G2), GPIO_16 (G3).
## FMC pin -> KC705 package pin via ADI projects/common/kc705/kc705_fmc_hpc.txt.
## If your card differs, edit only this file.
##
## KC705 VADJ must be 2.5 V (factory default), LA banks 16/17 run at VADJ.
###############################################################################

# GTX reference clocks (Quad 118). Only the clock buffers are used, no transceivers.
set_property PACKAGE_PIN E8 [get_ports fmc_gbtclk1_p]   ;## B20 GBTCLK1_M2C_P  AD9528 OUT1 "FPGA_REF_CLK"
set_property PACKAGE_PIN E7 [get_ports fmc_gbtclk1_n]   ;## B21 GBTCLK1_M2C_N
set_property PACKAGE_PIN C8 [get_ports fmc_gbtclk0_p]   ;## D4  GBTCLK0_M2C_P  (DNI on ADRV9009-W)
set_property PACKAGE_PIN C7 [get_ports fmc_gbtclk0_n]   ;## D5  GBTCLK0_M2C_N

# JESD204 SYNC / SYSREF (LVDS)
set_property -dict {PACKAGE_PIN H26 IOSTANDARD LVDS_25} [get_ports rx_sync_p]                     ;## G9  LA03_P  SYNCINB0
set_property -dict {PACKAGE_PIN H27 IOSTANDARD LVDS_25} [get_ports rx_sync_n]                     ;## G10 LA03_N
set_property -dict {PACKAGE_PIN G17 IOSTANDARD LVDS_25} [get_ports rx_os_sync_p]                  ;## G27 LA25_P  SYNCINB1 (ORx)
set_property -dict {PACKAGE_PIN F17 IOSTANDARD LVDS_25} [get_ports rx_os_sync_n]                  ;## G28 LA25_N
set_property -dict {PACKAGE_PIN H24 IOSTANDARD LVDS_25 DIFF_TERM TRUE} [get_ports tx_sync_p]      ;## H7  LA02_P  SYNCOUTB0
set_property -dict {PACKAGE_PIN H25 IOSTANDARD LVDS_25 DIFF_TERM TRUE} [get_ports tx_sync_n]      ;## H8  LA02_N
set_property -dict {PACKAGE_PIN A16 IOSTANDARD LVDS_25 DIFF_TERM TRUE} [get_ports tx_sync_1_p]    ;## H28 LA24_P  SYNCOUTB1
set_property -dict {PACKAGE_PIN A17 IOSTANDARD LVDS_25 DIFF_TERM TRUE} [get_ports tx_sync_1_n]    ;## H29 LA24_N
set_property -dict {PACKAGE_PIN C25 IOSTANDARD LVDS_25 DIFF_TERM TRUE} [get_ports sysref_p]       ;## G6  LA00_CC_P  AD9528 OUT3 "FPGA_SYSREF"
set_property -dict {PACKAGE_PIN B25 IOSTANDARD LVDS_25 DIFF_TERM TRUE} [get_ports sysref_n]       ;## G7  LA00_CC_N
set_property -dict {PACKAGE_PIN D26 IOSTANDARD LVDS_25} [get_ports sysref_out_p]                  ;## D8  LA01_CC_P  (unused, driven low)
set_property -dict {PACKAGE_PIN C26 IOSTANDARD LVDS_25} [get_ports sysref_out_n]                  ;## D9  LA01_CC_N

# SPI (shared by AD9378 and AD9528, 4-wire)
set_property -dict {PACKAGE_PIN B30 IOSTANDARD LVCMOS25} [get_ports spi_csn_ad9378]   ;## D14 LA09_P  SPI_CS0
set_property -dict {PACKAGE_PIN A30 IOSTANDARD LVCMOS25} [get_ports spi_csn_ad9528]   ;## D15 LA09_N  SPI_CS1
set_property -dict {PACKAGE_PIN E28 IOSTANDARD LVCMOS25} [get_ports spi_clk]          ;## H13 LA07_P
set_property -dict {PACKAGE_PIN D28 IOSTANDARD LVCMOS25} [get_ports spi_mosi]         ;## H14 LA07_N  SPI_DIN
set_property -dict {PACKAGE_PIN E29 IOSTANDARD LVCMOS25} [get_ports spi_miso]         ;## G12 LA08_P  SPI_DOUT

# Control lines (fmc_ctrl[*], see rtl/system_top.v for the bit order)
set_property -dict {PACKAGE_PIN C24 IOSTANDARD LVCMOS25} [get_ports {ad9378_gpio[0]}]  ;## H19 LA15_P
set_property -dict {PACKAGE_PIN B24 IOSTANDARD LVCMOS25} [get_ports {ad9378_gpio[1]}]  ;## H20 LA15_N
set_property -dict {PACKAGE_PIN B27 IOSTANDARD LVCMOS25} [get_ports {ad9378_gpio[2]}]  ;## G18 LA16_P
set_property -dict {PACKAGE_PIN A27 IOSTANDARD LVCMOS25} [get_ports {ad9378_gpio[3]}]  ;## G19 LA16_N
set_property -dict {PACKAGE_PIN A20 IOSTANDARD LVCMOS25} [get_ports {ad9378_gpio[4]}]  ;## H25 LA21_P
set_property -dict {PACKAGE_PIN A21 IOSTANDARD LVCMOS25} [get_ports {ad9378_gpio[5]}]  ;## H26 LA21_N
set_property -dict {PACKAGE_PIN F21 IOSTANDARD LVCMOS25} [get_ports {ad9378_gpio[6]}]  ;## C22 LA18_CC_P
set_property -dict {PACKAGE_PIN E21 IOSTANDARD LVCMOS25} [get_ports {ad9378_gpio[7]}]  ;## C23 LA18_CC_N
set_property -dict {PACKAGE_PIN B20 IOSTANDARD LVCMOS25} [get_ports {ad9378_gpio[8]}]  ;## G25 LA22_N
set_property -dict {PACKAGE_PIN G18 IOSTANDARD LVCMOS25} [get_ports {ad9378_gpio[9]}]  ;## H22 LA19_P
set_property -dict {PACKAGE_PIN F18 IOSTANDARD LVCMOS25} [get_ports {ad9378_gpio[10]}] ;## H23 LA19_N
set_property -dict {PACKAGE_PIN E19 IOSTANDARD LVCMOS25} [get_ports {ad9378_gpio[11]}] ;## G21 LA20_P
set_property -dict {PACKAGE_PIN D19 IOSTANDARD LVCMOS25} [get_ports {ad9378_gpio[12]}] ;## G22 LA20_N
set_property -dict {PACKAGE_PIN B17 IOSTANDARD LVCMOS25} [get_ports {ad9378_gpio[13]}] ;## G31 LA29_N      (ADRV9009-W: G16 LA12_N)
set_property -dict {PACKAGE_PIN C17 IOSTANDARD LVCMOS25} [get_ports {ad9378_gpio[14]}] ;## G30 LA29_P      (ADRV9009-W: G15 LA12_P)
set_property -dict {PACKAGE_PIN C20 IOSTANDARD LVCMOS25} [get_ports {ad9378_gpio[15]}] ;## G24 LA22_P
set_property -dict {PACKAGE_PIN D18 IOSTANDARD LVCMOS25} [get_ports {ad9378_gpio[16]}] ;## G3  CLK1_M2C_N  (ADRV9009-W: C11 LA06_N)
set_property -dict {PACKAGE_PIN D17 IOSTANDARD LVCMOS25} [get_ports {ad9378_gpio[17]}] ;## G2  CLK1_M2C_P  (ADRV9009-W: C10 LA06_P)
set_property -dict {PACKAGE_PIN F30 IOSTANDARD LVCMOS25} [get_ports {ad9378_gpio[18]}] ;## D12 LA05_N      (ADRV9009-W: H17 LA11_N)
set_property -dict {PACKAGE_PIN F28 IOSTANDARD LVCMOS25} [get_ports ad9378_gpint]       ;## H11 LA04_N  GP_INTERRUPT
set_property -dict {PACKAGE_PIN G28 IOSTANDARD LVCMOS25} [get_ports ad9378_reset_b]     ;## H10 LA04_P  RESETB
set_property -dict {PACKAGE_PIN G29 IOSTANDARD LVCMOS25} [get_ports ad9378_test]        ;## D11 LA05_P  TEST (1k pull-down on card; ADRV9009-W: H16 LA11_P)
set_property -dict {PACKAGE_PIN A28 IOSTANDARD LVCMOS25} [get_ports ad9378_rx2_enable]  ;## C19 LA14_N
set_property -dict {PACKAGE_PIN A26 IOSTANDARD LVCMOS25} [get_ports ad9378_rx1_enable]  ;## D18 LA13_N
set_property -dict {PACKAGE_PIN B28 IOSTANDARD LVCMOS25} [get_ports ad9378_tx2_enable]  ;## C18 LA14_P
set_property -dict {PACKAGE_PIN A25 IOSTANDARD LVCMOS25} [get_ports ad9378_tx1_enable]  ;## D17 LA13_P
set_property -dict {PACKAGE_PIN A18 IOSTANDARD LVCMOS25} [get_ports ad9528_sysref_req]  ;## D27 LA26_N
set_property -dict {PACKAGE_PIN B18 IOSTANDARD LVCMOS25} [get_ports ad9528_reset_b]     ;## D26 LA26_P
