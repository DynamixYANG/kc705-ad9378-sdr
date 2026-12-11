# RTL of the data-path core for the Vivado project (same files as fpga/tb/test_dp_core.py).
proc dp_core_files {fpga} {
  set e $fpga/ext/verilog-ethernet/rtl
  set a $fpga/ext/verilog-axis/rtl
  set r $fpga/rtl
  set files [list \
    $r/bd/kc705_dp_bd.v $r/kc705_dp_core.v $r/regs/kc705_regs.v $r/common/cdc.v $r/common/kc705_regmap.vh \
    $r/dp/orx_packetizer.v $r/dp/tx_engine.v $r/dp/sc12_pack.v $r/dp/sc12_unpack.v $r/dp/timekeeper.v \
    $r/dp/tdd_ctrl.v $r/dp/credit_gen.v $r/dp/transport_mux.v $r/dp/iq_chan.v \
    $r/dsp/hb_coef.vh $r/dsp/hb_mac.v $r/dsp/hb_dec.v $r/dsp/hb_int.v $r/dsp/orx_decim.v $r/dsp/tx_interp.v \
    $r/burst/burst_engine.v $r/burst/burst_dma.v $r/xport/udp_xport.v $r/xport/udp_ctrl.v \
    $r/panel/status_panel.v $r/panel/lcd_hd44780.v]
  foreach n {eth_mac_10g_fifo eth_mac_10g axis_xgmii_rx_64 axis_xgmii_tx_64 lfsr eth_axis_rx eth_axis_tx
             udp_complete_64 udp_64 udp_ip_rx_64 udp_ip_tx_64 ip_complete_64 ip_64 ip_eth_rx_64 ip_eth_tx_64
             ip_arb_mux arp arp_cache arp_eth_rx arp_eth_tx eth_arb_mux udp_checksum_gen_64} {
    lappend files $e/$n.v
  }
  foreach n {axis_async_fifo axis_async_fifo_adapter axis_adapter axis_fifo axis_register arbiter priority_encoder
             axis_arb_mux sync_reset} {
    lappend files $a/$n.v
  }
  return $files
}
