###############################################################################
## AD9378 (Talise, no Rx) JESD204B transport: 1 Tx link + 1 ORx link, no DMA.
## Derived from ADI hdl_2023_r2 projects/adrv9009/common/adrv9009_bd.tcl.
##
##   Tx  : L=4 M=4 S=1 NP=16 (F=2, K=32), 9.8304 Gb/s, QPLL
##   ORx : L=4 M=4 S=1 NP=16 (F=2, K=32), 9.8304 Gb/s, QPLL (CPLL tops out at 6.6 Gb/s on GTX)
##   Device clock = link clock = lane rate / 40 = 245.76 MHz, 2 samples per converter per clock.
##
## The TPL data ports go to the data-path core (dp_core) instead of upack/cpack + DMAs.
###############################################################################

set DATAPATH_WIDTH 4
source $ad_hdl_dir/library/jesd204/scripts/jesd204.tcl

set NUM_LANES      4
set NUM_CONVERTERS 4
set SAMPLES_PER_FRAME 1
set SAMPLE_WIDTH  16

create_bd_port -dir I ref_clk       ;# FMC GBTCLK1 through a BUFG: source of the device clock
create_bd_port -dir I tx_ref_clk_0  ;# FMC GBTCLK1 (IBUFDS_GTE2): QPLL reference
create_bd_port -dir I rx_ref_clk_0  ;# same clock, CPLL reference pins (unused, both links on QPLL)

# ---------------------------------------------------------------- device clock
ad_ip_instance axi_clkgen axi_ad9378_clkgen
ad_ip_parameter axi_ad9378_clkgen CONFIG.ID 2
ad_ip_parameter axi_ad9378_clkgen CONFIG.CLKIN_PERIOD 4.069
ad_ip_parameter axi_ad9378_clkgen CONFIG.VCO_DIV 1
ad_ip_parameter axi_ad9378_clkgen CONFIG.VCO_MUL 4
ad_ip_parameter axi_ad9378_clkgen CONFIG.CLK0_DIV 4
ad_connect ref_clk axi_ad9378_clkgen/clk
ad_connect ad9378_device_clk axi_ad9378_clkgen/clk_0

# ---------------------------------------------------------------- Tx link
ad_ip_instance axi_adxcvr axi_ad9378_tx_xcvr
ad_ip_parameter axi_ad9378_tx_xcvr CONFIG.NUM_OF_LANES $NUM_LANES
ad_ip_parameter axi_ad9378_tx_xcvr CONFIG.QPLL_ENABLE 1
ad_ip_parameter axi_ad9378_tx_xcvr CONFIG.TX_OR_RX_N 1
ad_ip_parameter axi_ad9378_tx_xcvr CONFIG.SYS_CLK_SEL 3
ad_ip_parameter axi_ad9378_tx_xcvr CONFIG.OUT_CLK_SEL 3

adi_axi_jesd204_tx_create axi_ad9378_tx_jesd $NUM_LANES
adi_tpl_jesd204_tx_create tx_ad9378_tpl_core $NUM_LANES $NUM_CONVERTERS $SAMPLES_PER_FRAME $SAMPLE_WIDTH

# ---------------------------------------------------------------- ORx link
ad_ip_instance axi_adxcvr axi_ad9378_orx_xcvr
ad_ip_parameter axi_ad9378_orx_xcvr CONFIG.NUM_OF_LANES $NUM_LANES
ad_ip_parameter axi_ad9378_orx_xcvr CONFIG.QPLL_ENABLE 0
ad_ip_parameter axi_ad9378_orx_xcvr CONFIG.TX_OR_RX_N 0
ad_ip_parameter axi_ad9378_orx_xcvr CONFIG.SYS_CLK_SEL 3
ad_ip_parameter axi_ad9378_orx_xcvr CONFIG.OUT_CLK_SEL 3

adi_axi_jesd204_rx_create axi_ad9378_orx_jesd $NUM_LANES
ad_ip_parameter axi_ad9378_orx_jesd/rx CONFIG.SYSREF_IOB false
adi_tpl_jesd204_rx_create rx_ad9378_orx_tpl_core $NUM_LANES $NUM_CONVERTERS $SAMPLES_PER_FRAME $SAMPLE_WIDTH

# ---------------------------------------------------------------- transceivers (Quad 118)
ad_ip_instance util_adxcvr util_ad9378_xcvr
ad_ip_parameter util_ad9378_xcvr CONFIG.RX_NUM_OF_LANES $NUM_LANES
ad_ip_parameter util_ad9378_xcvr CONFIG.TX_NUM_OF_LANES $NUM_LANES
ad_ip_parameter util_ad9378_xcvr CONFIG.TX_LANE_RATE 9.8304
ad_ip_parameter util_ad9378_xcvr CONFIG.RX_LANE_RATE 9.8304
ad_ip_parameter util_ad9378_xcvr CONFIG.TX_OUT_DIV 1
ad_ip_parameter util_ad9378_xcvr CONFIG.RX_OUT_DIV 1
ad_ip_parameter util_ad9378_xcvr CONFIG.CPLL_FBDIV 4
ad_ip_parameter util_ad9378_xcvr CONFIG.CPLL_FBDIV_4_5 5
ad_ip_parameter util_ad9378_xcvr CONFIG.RX_CLK25_DIV 10
ad_ip_parameter util_ad9378_xcvr CONFIG.TX_CLK25_DIV 10
ad_ip_parameter util_ad9378_xcvr CONFIG.RX_PMA_CFG 0x001E7080
# GTX RX_CDR_CFG for line rates above 6.6 Gb/s with RXOUT_DIV = 1 (UG476 table 4-15); same as ADI ZC706.
ad_ip_parameter util_ad9378_xcvr CONFIG.RX_CDR_CFG 0x0b000023ff10400020
# QPLL N = 40: 245.76 MHz x 40 = 9.8304 GHz (upper QPLL band)
ad_ip_parameter util_ad9378_xcvr CONFIG.QPLL_FBDIV 0x080
ad_ip_parameter util_ad9378_xcvr CONFIG.QPLL_REFCLK_DIV 1

ad_connect $sys_cpu_resetn util_ad9378_xcvr/up_rstn
ad_connect $sys_cpu_clk util_ad9378_xcvr/up_clk

# Tx: logical lane n -> SERDINn (physical tx_data[] order is DP1, DP2, DP0, DP3, as on the ZC706 card)
ad_xcvrcon util_ad9378_xcvr axi_ad9378_tx_xcvr axi_ad9378_tx_jesd {0 3 2 1} ad9378_device_clk {} $NUM_LANES
ad_xcvrpll tx_ref_clk_0 util_ad9378_xcvr/qpll_ref_clk_0
ad_xcvrpll axi_ad9378_tx_xcvr/up_pll_rst util_ad9378_xcvr/up_qpll_rst_0

# ORx: physical rx_data[n] = SERDOUTn. The AD9378 framer-B lane crossbar must put ORx lane n on SERDOUTn.
ad_xcvrcon util_ad9378_xcvr axi_ad9378_orx_xcvr axi_ad9378_orx_jesd {0 1 2 3} ad9378_device_clk {} $NUM_LANES
for {set i 0} {$i < $NUM_LANES} {incr i} {
  ad_xcvrpll rx_ref_clk_0 util_ad9378_xcvr/cpll_ref_clk_$i
  ad_xcvrpll axi_ad9378_orx_xcvr/up_pll_rst util_ad9378_xcvr/up_cpll_rst_$i
}

# ---------------------------------------------------------------- transport layers <-> data-path core
ad_connect ad9378_device_clk tx_ad9378_tpl_core/link_clk
ad_connect axi_ad9378_tx_jesd/tx_data tx_ad9378_tpl_core/link
ad_connect tx_ad9378_tpl_core/dac_dunf GND

ad_connect ad9378_device_clk rx_ad9378_orx_tpl_core/link_clk
ad_connect axi_ad9378_orx_jesd/rx_sof rx_ad9378_orx_tpl_core/link_sof
ad_connect axi_ad9378_orx_jesd/rx_data_tdata rx_ad9378_orx_tpl_core/link_data
ad_connect axi_ad9378_orx_jesd/rx_data_tvalid rx_ad9378_orx_tpl_core/link_valid
ad_connect rx_ad9378_orx_tpl_core/adc_dovf GND

for {set i 0} {$i < $NUM_CONVERTERS} {incr i} {
  ad_connect dp_core/dac_data_$i tx_ad9378_tpl_core/dac_data_$i
  ad_connect rx_ad9378_orx_tpl_core/adc_data_$i dp_core/adc_data_$i
}
ad_connect ad9378_device_clk dp_core/dev_clk
ad_connect ad9378_device_clk_rstgen/peripheral_reset dp_core/dev_rst

# ---------------------------------------------------------------- MicroBlaze-only registers
ad_cpu_interconnect 0x43C00000 axi_ad9378_clkgen

# interrupts
ad_cpu_interrupt ps-13 mb-13 axi_ad9378_tx_jesd/irq
ad_cpu_interrupt ps-14 mb-14 axi_ad9378_orx_jesd/irq
