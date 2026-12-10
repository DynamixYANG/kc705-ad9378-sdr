###############################################################################
## Build the KC705 bring-up bitstream and hardware platform (.xsa).
##
##   cd fpga/bringup && vivado -mode batch -source scripts/build.tcl [-tclargs -jobs N]   (default 8)
##
## Output: build/kc705_bringup.bit, build/kc705_bringup.xsa, build/kc705_bringup.mmi
## Tested target: Vivado 2023.2 (same version as ADI hdl_2023_r2). Other versions may work.
###############################################################################

set script_dir [file dirname [file normalize [info script]]]
set root  [file normalize "$script_dir/.."]
set build "$root/build"
set part  xc7k325tffg900-2
set jobs  8
foreach {k v} $argv { if {$k eq "-jobs"} { set jobs $v } }
# threads inside each run (Vivado caps this at 8 on Linux)
set_param general.maxThreads [expr {$jobs < 8 ? $jobs : 8}]

if {[version -short] ne "2023.2"} {
  puts "WARNING: written for Vivado 2023.2, running [version -short]"
}

file mkdir $build
create_project -force kc705_bringup "$build/vivado" -part $part
set_property target_language Verilog [current_project]

source "$script_dir/bd.tcl"

set bd_file [get_files system.bd]
generate_target all $bd_file
add_files -norecurse [make_wrapper -files $bd_file -top]

add_files -norecurse [glob "$root/rtl/*.v"]
add_files -norecurse [file normalize "$root/../rtl/common/lcd1602.v"]   ;# shared LCD core
add_files -fileset constrs_1 -norecurse [glob "$root/constr/*.xdc"]
set_property top system_top [current_fileset]
update_compile_order -fileset sources_1

launch_runs synth_1 -jobs $jobs
wait_on_run synth_1
if {[get_property PROGRESS [get_runs synth_1]] ne "100%"} { error "synthesis failed" }

launch_runs impl_1 -to_step write_bitstream -jobs $jobs
wait_on_run impl_1
if {[get_property PROGRESS [get_runs impl_1]] ne "100%"} { error "implementation failed" }

open_run impl_1
set wns [get_property SLACK [get_timing_paths -max_paths 1 -nworst 1 -setup]]
puts "Worst setup slack: $wns ns"
if {$wns < 0} { puts "WARNING: timing not met, see $build/timing.rpt" }
report_timing_summary -file "$build/timing.rpt"
report_utilization -file "$build/utilization.rpt"
# BRAM layout of the MicroBlaze local memory, for scripts/merge_elf.sh (ELF -> bitstream)
write_mem_info -force "$build/kc705_bringup.mmi"

set bit [glob "$build/vivado/kc705_bringup.runs/impl_1/*.bit"]
file copy -force $bit "$build/kc705_bringup.bit"
write_hw_platform -fixed -include_bit -force -file "$build/kc705_bringup.xsa"
puts "DONE: $build/kc705_bringup.bit and $build/kc705_bringup.xsa"
