open_project /home/yang/work/jesd/fpga/projects/kc705_ad9378/ad9378_kc705.xpr
open_bd_design [get_files system.bd]
set host_window_base 0x7C000000
set moves [list tx_ad9378_tpl_core 0x12000 0x2000 axi_ad9378_tx_jesd 0x14000 0x4000 \
                axi_ad9378_orx_jesd 0x18000 0x4000 rx_ad9378_orx_tpl_core 0x1C000 0x2000]
set spaces [list [get_bd_addr_spaces sys_mb/Data] [get_bd_addr_spaces axi_xdma/M_AXI_LITE] [get_bd_addr_spaces dp_core/m_axil]]
proc host_slave_segs {cell} {
  set segs {}
  foreach s [get_bd_addr_segs -quiet] {
    if {[string match "/${cell}/*" $s] && ![string match "*/SEG_*" $s]} { lappend segs $s }
  }
  return $segs
}
foreach {cell off rng} $moves {
  foreach space $spaces {
    foreach a [get_bd_addr_segs -quiet -of_objects $space] {
      if {[string match "/${cell}/*" [get_bd_addr_segs -quiet -of_objects $a]]} { puts "DEL $a"; delete_bd_objs $a }
    }
  }
}
foreach {cell off rng} $moves {
  foreach space $spaces {
    foreach seg [host_slave_segs $cell] {
      assign_bd_address -target_address_space $space -offset [expr $host_window_base + $off] -range $rng $seg
    }
  }
}
foreach space $spaces {
  foreach a [get_bd_addr_segs -quiet -of_objects $space] {
    puts "MAP $a [format 0x%08X [get_property offset $a]] [get_property range $a]"
  }
}
validate_bd_design
save_bd_design
generate_target all [get_files system.bd]
reset_run synth_1
launch_runs impl_1 -to_step write_bitstream -jobs 8
wait_on_run impl_1
puts "IMPL STATUS: [get_property STATUS [get_runs impl_1]]"
open_run impl_1
report_timing_summary -file /home/yang/work/jesd/fpga/projects/kc705_ad9378/timing_impl_remap.log
write_hw_platform -fixed -force -include_bit -file /home/yang/work/jesd/fpga/projects/kc705_ad9378/ad9378_kc705.sdk/system_top_remap.xsa
file copy -force /home/yang/work/jesd/fpga/projects/kc705_ad9378/ad9378_kc705.runs/impl_1/system_top.bit /home/yang/work/jesd/fpga/projects/kc705_ad9378/ad9378_kc705.sdk/system_top_remap.bit
puts REMAP_DONE
