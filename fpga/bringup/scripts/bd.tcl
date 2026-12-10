###############################################################################
## Block design "system" for the KC705 bring-up image (Vivado 2023.2).
## Sourced by build.tcl with the project open. Only standard Xilinx IP, no ADI IP.
##
## Address map (MicroBlaze data side), mirrored in sw/src/hw.h:
##   0x0000_0000  128 KB  LMB BRAM (code + data)
##   0x4000_0000  gpio_fmc   AXI GPIO, 28 bit, AD9378/AD9528 control lines
##   0x4001_0000  gpio_misc  AXI GPIO, ch1 8 out (JESD SYNC, Si5324/I2C-mux resets), ch2 8 in
##   0x4002_0000  gpio_bd    AXI GPIO, ch1 6 LEDs, ch2 4 DIP + 5 buttons
##   0x4060_0000  uart       AXI UART Lite 115200 8N1
##   0x4080_0000  iic        AXI IIC (KC705 main I2C bus)
##   0x44A0_0000  spi        AXI Quad SPI, standard mode, 2 chip selects, 6.25 MHz SCK (C_SCK_RATIO 16; 32 is rejected by 2023.2)
##   0x44A1_0000  M_AXI_FC   bring-up frequency counter (rtl/bringup_freq_counter.v)
##   0x44A2_0000  M_AXI_LCD  16x2 LCD (rtl/axi_lcd1602.v, core ../rtl/common/lcd1602.v)
###############################################################################

# Latest installed version of an IP, so the script does not break on IP minor-version bumps.
proc ip {name} {
  set defs [lsort -dictionary [get_ipdefs -all "xilinx.com:ip:${name}:*"]]
  if {[llength $defs] == 0} { error "IP xilinx.com:ip:${name} not found in this Vivado install" }
  return [lindex $defs end]
}

create_bd_design system

# ---------------------------------------------------------------- external ports
create_bd_port -dir I -type clk -freq_hz 200000000 sys_clk_200
create_bd_port -dir I -type rst sys_rst
set_property CONFIG.POLARITY ACTIVE_HIGH [get_bd_ports sys_rst]
create_bd_port -dir O -type clk cpu_clk
create_bd_port -dir O -type rst cpu_resetn

create_bd_port -dir I uart_rxd
create_bd_port -dir O uart_txd
create_bd_intf_port -mode Master -vlnv xilinx.com:interface:iic_rtl:1.0 iic

create_bd_port -dir O spi_sck
create_bd_port -dir O spi_mosi
create_bd_port -dir I spi_miso
create_bd_port -dir O -from 1 -to 0 spi_csn

create_bd_port -dir I -from 27 -to 0 gpio_fmc_i
create_bd_port -dir O -from 27 -to 0 gpio_fmc_o
create_bd_port -dir O -from 27 -to 0 gpio_fmc_t
create_bd_port -dir O -from 7 -to 0 gpio_misc_o
create_bd_port -dir I -from 7 -to 0 gpio_misc_i
create_bd_port -dir O -from 5 -to 0 gpio_led
create_bd_port -dir I -from 8 -to 0 gpio_sw

create_bd_intf_port -mode Master -vlnv xilinx.com:interface:aximm_rtl:1.0 M_AXI_FC
set_property -dict [list \
  CONFIG.PROTOCOL AXI4LITE \
  CONFIG.ADDR_WIDTH 32 \
  CONFIG.DATA_WIDTH 32 \
  CONFIG.HAS_BURST 0 \
  CONFIG.HAS_CACHE 0 \
  CONFIG.HAS_LOCK 0 \
  CONFIG.HAS_QOS 0 \
  CONFIG.HAS_REGION 0 \
  CONFIG.FREQ_HZ 100000000] [get_bd_intf_ports M_AXI_FC]
create_bd_intf_port -mode Master -vlnv xilinx.com:interface:aximm_rtl:1.0 M_AXI_LCD
set_property -dict [list \
  CONFIG.PROTOCOL AXI4LITE \
  CONFIG.ADDR_WIDTH 32 \
  CONFIG.DATA_WIDTH 32 \
  CONFIG.HAS_BURST 0 \
  CONFIG.HAS_CACHE 0 \
  CONFIG.HAS_LOCK 0 \
  CONFIG.HAS_QOS 0 \
  CONFIG.HAS_REGION 0 \
  CONFIG.FREQ_HZ 100000000] [get_bd_intf_ports M_AXI_LCD]
set_property -dict [list CONFIG.ASSOCIATED_BUSIF M_AXI_FC:M_AXI_LCD CONFIG.ASSOCIATED_RESET cpu_resetn \
  CONFIG.FREQ_HZ 100000000] [get_bd_ports cpu_clk]

# ---------------------------------------------------------------- clock and reset
set clk_wiz [create_bd_cell -type ip -vlnv [ip clk_wiz] clk_wiz]
set_property -dict [list \
  CONFIG.PRIM_IN_FREQ 200.000 \
  CONFIG.PRIM_SOURCE No_buffer \
  CONFIG.CLKOUT1_REQUESTED_OUT_FREQ 100.000 \
  CONFIG.USE_LOCKED true \
  CONFIG.USE_RESET true \
  CONFIG.RESET_TYPE ACTIVE_HIGH] $clk_wiz

set rstgen [create_bd_cell -type ip -vlnv [ip proc_sys_reset] rstgen]
set_property CONFIG.C_EXT_RST_WIDTH 1 $rstgen

connect_bd_net [get_bd_ports sys_clk_200] [get_bd_pins clk_wiz/clk_in1]
connect_bd_net [get_bd_ports sys_rst] [get_bd_pins clk_wiz/reset] [get_bd_pins rstgen/ext_reset_in]
connect_bd_net [get_bd_pins clk_wiz/locked] [get_bd_pins rstgen/dcm_locked]

set cpu_clk  [get_bd_pins clk_wiz/clk_out1]
connect_bd_net $cpu_clk [get_bd_pins rstgen/slowest_sync_clk] [get_bd_ports cpu_clk]
connect_bd_net [get_bd_pins rstgen/peripheral_aresetn] [get_bd_ports cpu_resetn]

# ---------------------------------------------------------------- MicroBlaze + 128 KB local memory
set mb [create_bd_cell -type ip -vlnv [ip microblaze] mb]
set_property -dict [list \
  CONFIG.C_DEBUG_ENABLED 1 \
  CONFIG.C_D_AXI 1 \
  CONFIG.C_D_LMB 1 \
  CONFIG.C_I_LMB 1 \
  CONFIG.C_USE_BARREL 1 \
  CONFIG.C_USE_HW_MUL 1 \
  CONFIG.C_USE_DIV 1] $mb

create_bd_cell -type ip -vlnv [ip lmb_v10] dlmb
create_bd_cell -type ip -vlnv [ip lmb_v10] ilmb
create_bd_cell -type ip -vlnv [ip lmb_bram_if_cntlr] dlmb_cntlr
create_bd_cell -type ip -vlnv [ip lmb_bram_if_cntlr] ilmb_cntlr
set_property CONFIG.C_ECC 0 [get_bd_cells dlmb_cntlr]
set_property CONFIG.C_ECC 0 [get_bd_cells ilmb_cntlr]
set lmb_bram [create_bd_cell -type ip -vlnv [ip blk_mem_gen] lmb_bram]
set_property -dict [list CONFIG.Memory_Type True_Dual_Port_RAM CONFIG.use_bram_block BRAM_Controller] $lmb_bram

set mdm [create_bd_cell -type ip -vlnv [ip mdm] mdm]
set_property CONFIG.C_USE_UART 0 $mdm

connect_bd_intf_net [get_bd_intf_pins mb/DLMB] [get_bd_intf_pins dlmb/LMB_M]
connect_bd_intf_net [get_bd_intf_pins mb/ILMB] [get_bd_intf_pins ilmb/LMB_M]
connect_bd_intf_net [get_bd_intf_pins dlmb/LMB_Sl_0] [get_bd_intf_pins dlmb_cntlr/SLMB]
connect_bd_intf_net [get_bd_intf_pins ilmb/LMB_Sl_0] [get_bd_intf_pins ilmb_cntlr/SLMB]
connect_bd_intf_net [get_bd_intf_pins dlmb_cntlr/BRAM_PORT] [get_bd_intf_pins lmb_bram/BRAM_PORTA]
connect_bd_intf_net [get_bd_intf_pins ilmb_cntlr/BRAM_PORT] [get_bd_intf_pins lmb_bram/BRAM_PORTB]
connect_bd_intf_net [get_bd_intf_pins mdm/MBDEBUG_0] [get_bd_intf_pins mb/DEBUG]

connect_bd_net $cpu_clk [get_bd_pins mb/Clk] [get_bd_pins dlmb/LMB_Clk] [get_bd_pins ilmb/LMB_Clk] \
  [get_bd_pins dlmb_cntlr/LMB_Clk] [get_bd_pins ilmb_cntlr/LMB_Clk]
connect_bd_net [get_bd_pins mdm/Debug_SYS_Rst] [get_bd_pins rstgen/mb_debug_sys_rst]
connect_bd_net [get_bd_pins rstgen/mb_reset] [get_bd_pins mb/Reset]
connect_bd_net [get_bd_pins rstgen/bus_struct_reset] [get_bd_pins dlmb/SYS_Rst] [get_bd_pins ilmb/SYS_Rst] \
  [get_bd_pins dlmb_cntlr/LMB_Rst] [get_bd_pins ilmb_cntlr/LMB_Rst]

# ---------------------------------------------------------------- peripherals
set uart [create_bd_cell -type ip -vlnv [ip axi_uartlite] uart]
set_property CONFIG.C_BAUDRATE 115200 $uart

set iic [create_bd_cell -type ip -vlnv [ip axi_iic] iic]

set spi [create_bd_cell -type ip -vlnv [ip axi_quad_spi] spi]
set_property -dict [list \
  CONFIG.C_SPI_MODE 0 \
  CONFIG.C_USE_STARTUP 0 \
  CONFIG.C_NUM_SS_BITS 2 \
  CONFIG.C_SCK_RATIO 16 \
  CONFIG.C_NUM_TRANSFER_BITS 8 \
  CONFIG.C_FIFO_DEPTH 16] $spi

set gpio_fmc [create_bd_cell -type ip -vlnv [ip axi_gpio] gpio_fmc]
set_property -dict [list \
  CONFIG.C_GPIO_WIDTH 28 \
  CONFIG.C_ALL_INPUTS 0 \
  CONFIG.C_ALL_OUTPUTS 0 \
  CONFIG.C_DOUT_DEFAULT 0x00000000 \
  CONFIG.C_TRI_DEFAULT 0x000FFFFF] $gpio_fmc

set gpio_misc [create_bd_cell -type ip -vlnv [ip axi_gpio] gpio_misc]
set_property -dict [list \
  CONFIG.C_IS_DUAL 1 \
  CONFIG.C_GPIO_WIDTH 8 \
  CONFIG.C_ALL_OUTPUTS 1 \
  CONFIG.C_DOUT_DEFAULT 0x00000018 \
  CONFIG.C_GPIO2_WIDTH 8 \
  CONFIG.C_ALL_INPUTS_2 1] $gpio_misc

set gpio_bd [create_bd_cell -type ip -vlnv [ip axi_gpio] gpio_bd]
set_property -dict [list \
  CONFIG.C_IS_DUAL 1 \
  CONFIG.C_GPIO_WIDTH 6 \
  CONFIG.C_ALL_OUTPUTS 1 \
  CONFIG.C_GPIO2_WIDTH 9 \
  CONFIG.C_ALL_INPUTS_2 1] $gpio_bd

connect_bd_net [get_bd_ports uart_rxd] [get_bd_pins uart/rx]
connect_bd_net [get_bd_pins uart/tx] [get_bd_ports uart_txd]
connect_bd_intf_net [get_bd_intf_pins iic/IIC] [get_bd_intf_ports iic]

connect_bd_net [get_bd_pins spi/sck_o] [get_bd_ports spi_sck]
connect_bd_net [get_bd_pins spi/io0_o] [get_bd_ports spi_mosi]
connect_bd_net [get_bd_ports spi_miso] [get_bd_pins spi/io1_i]
connect_bd_net [get_bd_pins spi/ss_o] [get_bd_ports spi_csn]
connect_bd_net $cpu_clk [get_bd_pins spi/ext_spi_clk]
# Single master: keep the slave-select and mode-fault inputs inactive (high).
set vcc2 [create_bd_cell -type ip -vlnv [ip xlconstant] vcc2]
set_property -dict [list CONFIG.CONST_WIDTH 2 CONFIG.CONST_VAL 3] $vcc2
connect_bd_net [get_bd_pins vcc2/dout] [get_bd_pins spi/ss_i]
if {[llength [get_bd_pins -quiet spi/spisel]]} {
  set vcc1 [create_bd_cell -type ip -vlnv [ip xlconstant] vcc1]
  connect_bd_net [get_bd_pins vcc1/dout] [get_bd_pins spi/spisel]
}

connect_bd_net [get_bd_ports gpio_fmc_i] [get_bd_pins gpio_fmc/gpio_io_i]
connect_bd_net [get_bd_pins gpio_fmc/gpio_io_o] [get_bd_ports gpio_fmc_o]
connect_bd_net [get_bd_pins gpio_fmc/gpio_io_t] [get_bd_ports gpio_fmc_t]
connect_bd_net [get_bd_pins gpio_misc/gpio_io_o] [get_bd_ports gpio_misc_o]
connect_bd_net [get_bd_ports gpio_misc_i] [get_bd_pins gpio_misc/gpio2_io_i]
connect_bd_net [get_bd_pins gpio_bd/gpio_io_o] [get_bd_ports gpio_led]
connect_bd_net [get_bd_ports gpio_sw] [get_bd_pins gpio_bd/gpio2_io_i]

# ---------------------------------------------------------------- AXI interconnect
set xbar [create_bd_cell -type ip -vlnv [ip axi_interconnect] xbar]
set_property -dict [list CONFIG.NUM_SI 1 CONFIG.NUM_MI 8] $xbar

connect_bd_intf_net [get_bd_intf_pins mb/M_AXI_DP] [get_bd_intf_pins xbar/S00_AXI]
connect_bd_intf_net [get_bd_intf_pins xbar/M00_AXI] [get_bd_intf_pins gpio_fmc/S_AXI]
connect_bd_intf_net [get_bd_intf_pins xbar/M01_AXI] [get_bd_intf_pins gpio_misc/S_AXI]
connect_bd_intf_net [get_bd_intf_pins xbar/M02_AXI] [get_bd_intf_pins gpio_bd/S_AXI]
connect_bd_intf_net [get_bd_intf_pins xbar/M03_AXI] [get_bd_intf_pins uart/S_AXI]
connect_bd_intf_net [get_bd_intf_pins xbar/M04_AXI] [get_bd_intf_pins iic/S_AXI]
connect_bd_intf_net [get_bd_intf_pins xbar/M05_AXI] [get_bd_intf_pins spi/AXI_LITE]
connect_bd_intf_net [get_bd_intf_pins xbar/M06_AXI] [get_bd_intf_ports M_AXI_FC]
connect_bd_intf_net [get_bd_intf_pins xbar/M07_AXI] [get_bd_intf_ports M_AXI_LCD]

set aclk_pins [list xbar/ACLK xbar/S00_ACLK]
set arst_pins [list xbar/ARESETN xbar/S00_ARESETN]
for {set i 0} {$i < 8} {incr i} {
  lappend aclk_pins [format "xbar/M%02d_ACLK" $i]
  lappend arst_pins [format "xbar/M%02d_ARESETN" $i]
}
foreach c {gpio_fmc gpio_misc gpio_bd uart iic spi} {
  lappend aclk_pins $c/s_axi_aclk
  lappend arst_pins $c/s_axi_aresetn
}
foreach p $aclk_pins { connect_bd_net $cpu_clk [get_bd_pins $p] }
foreach p $arst_pins { connect_bd_net [get_bd_pins rstgen/peripheral_aresetn] [get_bd_pins $p] }

# ---------------------------------------------------------------- address map
set dspace [get_bd_addr_spaces mb/Data]
set ispace [get_bd_addr_spaces mb/Instruction]
assign_bd_address -offset 0x00000000 -range 0x20000 -target_address_space $dspace [get_bd_addr_segs dlmb_cntlr/SLMB/Mem]
assign_bd_address -offset 0x00000000 -range 0x20000 -target_address_space $ispace [get_bd_addr_segs ilmb_cntlr/SLMB/Mem]
assign_bd_address -offset 0x40000000 -range 0x10000 -target_address_space $dspace [get_bd_addr_segs gpio_fmc/S_AXI/Reg]
assign_bd_address -offset 0x40010000 -range 0x10000 -target_address_space $dspace [get_bd_addr_segs gpio_misc/S_AXI/Reg]
assign_bd_address -offset 0x40020000 -range 0x10000 -target_address_space $dspace [get_bd_addr_segs gpio_bd/S_AXI/Reg]
assign_bd_address -offset 0x40600000 -range 0x10000 -target_address_space $dspace [get_bd_addr_segs uart/S_AXI/Reg]
assign_bd_address -offset 0x40800000 -range 0x10000 -target_address_space $dspace [get_bd_addr_segs iic/S_AXI/Reg]
assign_bd_address -offset 0x44A00000 -range 0x10000 -target_address_space $dspace [get_bd_addr_segs spi/AXI_LITE/Reg]
assign_bd_address -offset 0x44A10000 -range 0x10000 -target_address_space $dspace [get_bd_addr_segs M_AXI_FC/Reg]
assign_bd_address -offset 0x44A20000 -range 0x10000 -target_address_space $dspace [get_bd_addr_segs M_AXI_LCD/Reg]

validate_bd_design
save_bd_design
