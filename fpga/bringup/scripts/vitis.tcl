###############################################################################
## Build the MicroBlaze bring-up firmware with XSCT (Vitis 2023.2 classic flow).
##
##   cd fpga/bringup && xsct scripts/vitis.tcl
##
## Input:  build/kc705_bringup.xsa (from build.tcl)
## Output: build/vitis/bringup/Debug/bringup.elf, copied to build/bringup.elf
###############################################################################

set script_dir [file dirname [file normalize [info script]]]
set root  [file normalize "$script_dir/.."]
set build "$root/build"
set xsa   "$build/kc705_bringup.xsa"
set ws    "$build/vitis"

if {![file exists $xsa]} { error "$xsa not found, run scripts/build.tcl first" }
file delete -force $ws
setws $ws

# Find the MicroBlaze instance name in the hardware design
hsi::open_hw_design $xsa
set proc [lindex [hsi::get_cells -hierarchical -filter {IP_TYPE==PROCESSOR}] 0]
hsi::close_hw_design [hsi::current_hw_design]
puts "processor: $proc"

platform create -name kc705_bringup_pf -hw $xsa
domain create -name bringup_dom -os standalone -proc $proc
# console on the AXI UART Lite (the MDM has no UART in this design)
catch {bsp config stdin uart}
catch {bsp config stdout uart}
platform generate

app create -name bringup -platform kc705_bringup_pf -domain bringup_dom -template {Empty Application(C)}
importsources -name bringup -path "$root/sw/src"
# 8 KB stack (default lscript is 1 KB)
app config -name bringup -add linker-misc {-Wl,--defsym=_STACK_SIZE=0x2000}
app config -name bringup -add compiler-misc {-Wall}
app build -name bringup

set elf [lindex [glob "$ws/bringup/*/bringup.elf"] 0]
file copy -force $elf "$build/bringup.elf"
puts "DONE: $build/bringup.elf"
