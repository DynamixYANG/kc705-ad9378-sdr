###############################################################################
## Build the JESD204B bring-up firmware (MicroBlaze, standalone BSP) with HSI + mb-gcc.
##   cd firmware/jesd-bringup && scripts/fetch_talise.sh && python3 scripts/gen_sources.py
##   xsct scripts/build_fw.tcl [path/to/system_top.xsa]
## Default XSA: fpga/projects/kc705_ad9378/ad9378_kc705.sdk/system_top.xsa
## Output: build/jesd_bringup.elf (code and data in DDR3, see lscript.ld)
###############################################################################
set root  [file normalize "[file dirname [info script]]/.."]
set build "$root/build"
set xsa   [expr {[llength $argv] ? [lindex $argv 0] : "$root/../../fpga/projects/kc705_ad9378/ad9378_kc705.sdk/system_top.xsa"}]
set app   "$build/fw/app"
set gcc   "$::env(XILINX_VITIS)/gnu/microblaze/lin/bin/mb-gcc"
set api   "$root/ext/no-OS/drivers/rf-transceiver/talise/api"
set hal   "$root/ext/no-OS/projects/adrv9009/src/devices/adi_hal/adi_hal.h"
foreach f [list $xsa $api $hal "$build/gen/talise_config.c"] {
    if {![file exists $f]} { error "$f missing (run fetch_talise.sh, gen_sources.py, and build the FPGA)" }
}
file delete -force "$build/fw"
file mkdir "$build/fw"
hsi::open_hw_design $xsa
set proc [lindex [hsi::get_cells -hierarchical -filter {IP_TYPE==PROCESSOR}] 0]
if {[catch {hsi::generate_app -os standalone -proc $proc -app empty_application -dir $app -compile} msg]} {
    puts "generate_app: compile step failed as expected (no main yet)"
}
hsi::close_hw_design [hsi::current_hw_design]
foreach f [concat [glob $root/src/*.c $root/src/*.h $build/gen/*.c $build/gen/*.h $api/*.c $api/*.h] [list $hal]] {
    file copy -force $f $app
}
set ld "$app/lscript.ld"
set fh [open $ld r]; set txt [read $fh]; close $fh
regsub {(_STACK_SIZE\s*=\s*DEFINED\(_STACK_SIZE\)\s*\?\s*_STACK_SIZE\s*:\s*)0x[0-9A-Fa-f]+} $txt {\10x4000} txt
regsub {(_HEAP_SIZE\s*=\s*DEFINED\(_HEAP_SIZE\)\s*\?\s*_HEAP_SIZE\s*:\s*)0x[0-9A-Fa-f]+} $txt {\10x10000} txt
set fh [open $ld w]; puts -nonewline $fh $txt; close $fh
if {[catch {exec make -C $app CC=$gcc 2>@1} out]} { puts $out; error "firmware build failed" }
set elf [lindex [glob "$app/*.elf"] 0]
file copy -force $elf "$build/jesd_bringup.elf"
puts "DONE: $build/jesd_bringup.elf"
