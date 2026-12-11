###############################################################################
## KC705 + AD9378 SDR block design.
##
##   ADI KC705 base (MicroBlaze, MIG DDR3, UART, IIC, SPI, GPIO)
## + AD9378 JESD204B Tx/ORx links (ad9378_bd.tcl)
## + data-path core (dp_core = rtl/bd/kc705_dp_bd.v): stream engines, DDR3 burst, registers
## + XDMA PCIe Gen2 x8 AXI-Stream (1 H2C + 1 C2H) with an AXI-Lite BAR
## + 10G Ethernet PCS/PMA (10GBASE-R) on the SFP+ cage, UDP stack inside dp_core
##
## Host register window (docs/regmap/regmap.yaml): 128 KB at 0x7C00_0000, seen identically by the
## MicroBlaze, the PCIe BAR (XDMA AXI-Lite master, BAR offset 0 -> 0x7C00_0000) and the UDP
## control port (dp_core m_axil, AXI_WINDOW = 0x7C00_0000).
###############################################################################

set FPGA_DIR [file normalize [file join [file dirname [info script]] ../..]]

# ---------------------------------------------------------------- sources of the data-path core
# (module references need their RTL in the project before the cell is created)
source $FPGA_DIR/projects/kc705_ad9378/dp_core_files.tcl
add_files -norecurse -fileset sources_1 [dp_core_files $FPGA_DIR]
set_property include_dirs [list $FPGA_DIR/rtl/common] [current_fileset]
update_compile_order -fileset sources_1

# ---------------------------------------------------------------- KC705 base
source $ad_hdl_dir/projects/common/kc705/kc705_system_bd.tcl
source $ad_hdl_dir/projects/scripts/adi_pd.tcl

# ---------------------------------------------------------------- packet clock (250 MHz)
ad_ip_instance clk_wiz pkt_clkgen [list \
  PRIM_IN_FREQ 200.000 \
  CLKOUT1_REQUESTED_OUT_FREQ 250.000 \
  USE_LOCKED true \
  USE_RESET true \
  RESET_TYPE ACTIVE_HIGH \
]
ad_connect sys_200m_clk pkt_clkgen/clk_in1
ad_connect sys_200m_reset pkt_clkgen/reset
ad_connect pkt_clk pkt_clkgen/clk_out1
ad_ip_instance proc_sys_reset pkt_rstgen
ad_connect pkt_clk pkt_rstgen/slowest_sync_clk
ad_connect pkt_clkgen/locked pkt_rstgen/dcm_locked
ad_connect sys_cpu_resetn pkt_rstgen/ext_reset_in

# ---------------------------------------------------------------- data-path core
set git_hash 0
if {[info exists ::env(KC705_GIT_HASH)]} { set git_hash [expr 0x$::env(KC705_GIT_HASH)] }
create_bd_cell -type module -reference kc705_dp_bd dp_core
set_property -dict [list \
  CONFIG.GIT_HASH   [format 0x%08X $git_hash] \
  CONFIG.BUILD_TIME [format 0x%08X [clock seconds]] \
] [get_bd_cells dp_core]

ad_connect pkt_clk dp_core/pkt_clk
ad_connect pkt_rstgen/peripheral_reset dp_core/pkt_rst
ad_connect sys_200m_clk dp_core/ui_clk
ad_connect sys_200m_reset dp_core/ui_rst
ad_connect axi_ddr_cntrl/init_calib_complete dp_core/calib_done

create_bd_port -dir I pps_ext
create_bd_port -dir O -from 3 -to 0 tdd_pins
ad_connect pps_ext dp_core/pps_ext
ad_connect tdd_pins dp_core/tdd_pins

# KC705 front panel (dp_core status_panel): LEDs and LCD are driven by the FPGA logic; system_top hands
# them back to the MicroBlaze GPIOs when PANEL.CTRL says so. The LCD GPIO therefore leaves the block
# design as separate i/o/t ports instead of the base design's tri-state interface.
create_bd_port -dir I jesd_tx_sync
create_bd_port -dir I jesd_orx_sync
create_bd_port -dir I panel_btn
create_bd_port -dir O -from 7 -to 0 panel_led
create_bd_port -dir O -from 6 -to 0 panel_lcd
create_bd_port -dir O panel_led_fw
create_bd_port -dir O panel_lcd_fw
foreach p {jesd_tx_sync jesd_orx_sync panel_btn panel_led panel_lcd panel_led_fw panel_lcd_fw} {
  ad_connect $p dp_core/$p
}
delete_bd_objs [get_bd_intf_nets -of_objects [get_bd_intf_ports gpio_lcd]] [get_bd_intf_ports gpio_lcd]
create_bd_port -dir I -from 6 -to 0 gpio_lcd_i
create_bd_port -dir O -from 6 -to 0 gpio_lcd_o
create_bd_port -dir O -from 6 -to 0 gpio_lcd_t
ad_connect gpio_lcd_i axi_gpio_lcd/gpio_io_i
ad_connect gpio_lcd_o axi_gpio_lcd/gpio_io_o
ad_connect gpio_lcd_t axi_gpio_lcd/gpio_io_t

# DDR3 burst engine: one more master on the MIG interconnect (same DDR map as the MicroBlaze,
# 0x8000_0000; the core adds DDR_BASE = 0x8400_0000 so the first 64 MB stay with the firmware)
ad_mem_hp0_interconnect sys_200m_clk dp_core/m_axi

ad_cpu_interrupt ps-12 mb-12 dp_core/mbox_irq

# ---------------------------------------------------------------- AD9378 JESD links
source $FPGA_DIR/projects/kc705_ad9378/ad9378_bd.tcl

# ---------------------------------------------------------------- PCIe (XDMA, Gen2 x8, AXI-Stream)
create_bd_port -dir I pcie_ref_clk        ;# IBUFDS_GTE2 output in system_top
create_bd_port -dir I -type rst pcie_perst_n
set_property CONFIG.POLARITY ACTIVE_LOW [get_bd_ports pcie_perst_n]
create_bd_intf_port -mode Master -vlnv xilinx.com:interface:pcie_7x_mgt_rtl:1.0 pcie_mgt

ad_ip_instance xdma axi_xdma [list \
  mode_selection Advanced \
  xlnx_ref_board KC705 \
  pl_link_cap_max_link_width X8 \
  pl_link_cap_max_link_speed 5.0_GT/s \
  ref_clk_freq 100_MHz \
  axi_data_width 128_bit \
  axisten_freq 250 \
  xdma_axi_intf_mm AXI_Stream \
  xdma_rnum_chnl 1 \
  xdma_wnum_chnl 1 \
  axilite_master_en true \
  axilite_master_size 128 \
  axilite_master_scale Kilobytes \
  pciebar2axibar_axil_master 0x7C000000 \
  pf0_device_id 7038 \
]
ad_connect pcie_ref_clk axi_xdma/sys_clk
ad_connect pcie_perst_n axi_xdma/sys_rst_n
ad_connect pcie_mgt axi_xdma/pcie_mgt
ad_connect axi_xdma/usr_irq_req GND

ad_connect axi_xdma/axi_aclk dp_core/pcie_clk
ad_connect axi_xdma/axi_aresetn dp_core/pcie_rstn
ad_connect axi_xdma/user_lnk_up dp_core/pcie_up
ad_connect axi_xdma/M_AXIS_H2C_0 dp_core/s_h2c
ad_connect dp_core/m_c2h axi_xdma/S_AXIS_C2H_0

# ---------------------------------------------------------------- SFP+ 10GBASE-R
create_bd_port -dir I sfp_refclk_p        ;# 156.25 MHz (Si5324 on KC705, programmed by firmware)
create_bd_port -dir I sfp_refclk_n
create_bd_port -dir O sfp_txp
create_bd_port -dir O sfp_txn
create_bd_port -dir I sfp_rxp
create_bd_port -dir I sfp_rxn
create_bd_port -dir I sfp_los
create_bd_port -dir O sfp_tx_disable

ad_ip_instance ten_gig_eth_pcs_pma sfp_pcs [list \
  base_kr BASE-R \
  SupportLevel 1 \
  MDIO_Management false \
]
ad_connect sfp_refclk_p sfp_pcs/refclk_p
ad_connect sfp_refclk_n sfp_pcs/refclk_n
ad_connect sfp_txp sfp_pcs/txp
ad_connect sfp_txn sfp_pcs/txn
ad_connect sfp_rxp sfp_pcs/rxp
ad_connect sfp_rxn sfp_pcs/rxn
ad_connect sys_cpu_clk sfp_pcs/dclk
ad_connect sys_cpu_reset sfp_pcs/reset
ad_connect sfp_pcs/sim_speedup_control GND
ad_connect sfp_pcs/tx_fault GND
ad_connect sfp_pcs/tx_disable sfp_tx_disable
ad_ip_instance util_vector_logic sfp_sig_det [list C_OPERATION not C_SIZE 1]
ad_connect sfp_los sfp_sig_det/Op1
ad_connect sfp_sig_det/Res sfp_pcs/signal_detect
ad_ip_instance xlconstant sfp_cfg_vec [list CONST_WIDTH 536 CONST_VAL 0]
ad_connect sfp_cfg_vec/dout sfp_pcs/configuration_vector
ad_ip_instance xlconstant sfp_pmd_type [list CONST_WIDTH 3 CONST_VAL 5]   ;# 10GBASE-SR
ad_connect sfp_pmd_type/dout sfp_pcs/pma_pmd_type
connect_bd_intf_net [get_bd_intf_pins sfp_pcs/core_gt_drp_interface] [get_bd_intf_pins sfp_pcs/user_gt_drp_interface]
ad_connect sfp_pcs/drp_req sfp_pcs/drp_gnt

ad_connect eth_clk sfp_pcs/coreclk_out
ad_ip_instance proc_sys_reset eth_rstgen
ad_connect eth_clk eth_rstgen/slowest_sync_clk
ad_connect sfp_pcs/resetdone_out eth_rstgen/dcm_locked
ad_connect sys_cpu_resetn eth_rstgen/ext_reset_in
ad_connect eth_clk dp_core/eth_clk
ad_connect eth_rstgen/peripheral_reset dp_core/eth_rst
ad_connect sfp_pcs/xgmii_txd dp_core/xgmii_txd
ad_connect sfp_pcs/xgmii_txc dp_core/xgmii_txc
ad_connect sfp_pcs/xgmii_rxd dp_core/xgmii_rxd
ad_connect sfp_pcs/xgmii_rxc dp_core/xgmii_rxc
ad_connect sfp_pcs/core_status dp_core/pcs_core_status

# ---------------------------------------------------------------- host register window
# Three masters (MicroBlaze, PCIe BAR, UDP control) -> the data-path registers and the ADI JESD cores.
ad_ip_instance smartconnect axi_host_ic [list NUM_SI 3 NUM_MI 7 NUM_CLKS 4]
ad_connect sys_cpu_clk axi_host_ic/aclk
ad_connect pkt_clk axi_host_ic/aclk1
ad_connect axi_xdma/axi_aclk axi_host_ic/aclk2
ad_connect eth_clk axi_host_ic/aclk3
ad_connect sys_cpu_resetn axi_host_ic/aresetn

# S00: MicroBlaze, through one more port of the ADI CPU interconnect
global sys_cpu_interconnect_index use_smartconnect
set host_mi $sys_cpu_interconnect_index
set_property CONFIG.NUM_MI [expr $host_mi + 1] [get_bd_cells axi_cpu_interconnect]
if {$use_smartconnect == 0} {
  ad_connect sys_cpu_clk axi_cpu_interconnect/M[format %02d $host_mi]_ACLK
  ad_connect sys_cpu_resetn axi_cpu_interconnect/M[format %02d $host_mi]_ARESETN
}
ad_connect axi_cpu_interconnect/M[format %02d $host_mi]_AXI axi_host_ic/S00_AXI
incr sys_cpu_interconnect_index
# S01: PCIe BAR, S02: UDP control port
ad_connect axi_xdma/M_AXI_LITE axi_host_ic/S01_AXI
ad_connect dp_core/m_axil axi_host_ic/S02_AXI

# slaves: {cell offset range}, offsets from docs/regmap/regmap.yaml (ADI block at +0x10000).
# Each ADI core decodes its full AXI address width (axi_jesd204 14 bits, TPL 13 bits), so its window
# must be that size and aligned to it; a 4 KB window at 0x12000 made the JESD cores read back 0.
set host_window_base 0x7C000000
set host_slaves [list \
  dp_core                 0x00000 0x10000 \
  axi_ad9378_tx_xcvr      0x10000 0x1000 \
  axi_ad9378_orx_xcvr     0x11000 0x1000 \
  tx_ad9378_tpl_core      0x12000 0x2000 \
  axi_ad9378_tx_jesd      0x14000 0x4000 \
  axi_ad9378_orx_jesd     0x18000 0x4000 \
  rx_ad9378_orx_tpl_core  0x1C000 0x2000 \
]
set mi 0
foreach {cell off rng} $host_slaves {
  if {$cell eq "dp_core"} {
    ad_connect axi_host_ic/M[format %02d $mi]_AXI dp_core/s_axil
  } else {
    ad_connect axi_host_ic/M[format %02d $mi]_AXI $cell/s_axi
    ad_connect sys_cpu_clk $cell/s_axi_aclk
    ad_connect sys_cpu_resetn $cell/s_axi_aresetn
  }
  incr mi
}

proc host_slave_segs {cell} {
  set segs {}
  foreach s [get_bd_addr_segs -quiet] {
    if {[string match "/${cell}/*" $s] && ![string match "*/SEG_*" $s]} { lappend segs $s }
  }
  return $segs
}
foreach space [list [get_bd_addr_spaces sys_mb/Data] \
                    [get_bd_addr_spaces axi_xdma/M_AXI_LITE] \
                    [get_bd_addr_spaces dp_core/m_axil]] {
  foreach {cell off rng} $host_slaves {
    foreach seg [host_slave_segs $cell] {
      assign_bd_address -target_address_space $space -offset [expr $host_window_base + $off] -range $rng $seg
    }
  }
}

# ---------------------------------------------------------------- system id
ad_ip_parameter axi_sysid_0 CONFIG.ROM_ADDR_BITS 9
ad_ip_parameter rom_sys_0 CONFIG.PATH_TO_FILE "$mem_init_sys_file_path/mem_init_sys.txt"
ad_ip_parameter rom_sys_0 CONFIG.ROM_ADDR_BITS 9
sysid_gen_sys_init_file "TX:M=4 L=4 S=1 ORX:M=2 L=2 S=1 XDMA=GEN2X8 SFP=10GBASE-R"
