###############################################################################
## Build kc705-cfgd (MicroBlaze, standalone BSP, Talise backend) with HSI + mb-gcc.
##   cd firmware/jesd-bringup && scripts/fetch_talise.sh && python3 scripts/gen_sources.py
##   cd ../kc705-cfgd && xsct scripts/build_fw.tcl [path/to/system_top.xsa]
## Shares the platform layer (SPI, AD9528, JESD cores, ADI HAL), the Talise API in ext/ and the generated
## profile / ARM / stream sources with firmware/jesd-bringup.
## Output: build/kc705_cfgd.elf; load with  xsct: connect; targets -set -filter {name =~ "MicroBlaze*"};
##         stop; dow build/kc705_cfgd.elf; con
###############################################################################
set root  [file normalize "[file dirname [info script]]/.."]
set jb    [file normalize "$root/../jesd-bringup"]
set inc   [file normalize "$root/../../common/include/kc705"]
set build "$root/build"
set xsa   [expr {[llength $argv] ? [lindex $argv 0] : "$root/../../fpga/projects/kc705_ad9378/ad9378_kc705.sdk/system_top.xsa"}]
set app   "$build/fw/app"
set gcc   "$::env(XILINX_VITIS)/gnu/microblaze/lin/bin/mb-gcc"
set api   "$jb/ext/no-OS/drivers/rf-transceiver/talise/api"
set hal   "$jb/ext/no-OS/projects/adrv9009/src/devices/adi_hal/adi_hal.h"
foreach f [list $xsa $api $hal "$jb/build/gen/talise_config.c"] {
    if {![file exists $f]} { error "$f missing (run jesd-bringup fetch_talise.sh, gen_sources.py, and build the FPGA)" }
}
file delete -force "$build/fw"
file mkdir "$build/fw"
hsi::open_hw_design $xsa
set proc [lindex [hsi::get_cells -hierarchical -filter {IP_TYPE==PROCESSOR}] 0]
if {[catch {hsi::generate_app -os standalone -proc $proc -app empty_application -dir $app -compile} msg]} {
    puts "generate_app: compile step failed as expected (no main yet)"
}
hsi::close_hw_design [hsi::current_hw_design]
set srcs [list]
foreach f {main.c rpc_server.c rpc_server.h use_case.c radio.h radio_talise.c radio_talise.h} { lappend srcs "$root/src/$f" }
foreach f {board.c board.h hw.h spi.c spi.h ad9528.c ad9528.h jesd.c jesd.h talise_hal_kc705.c no_os_util.h} { lappend srcs "$jb/src/$f" }
foreach f [concat $srcs [glob $jb/build/gen/*.c $jb/build/gen/*.h $api/*.c $api/*.h] [list $hal]] {
    file copy -force $f $app
}
file mkdir "$app/kc705"
foreach f [glob $inc/*.h] { file copy -force $f "$app/kc705" }
set ld "$app/lscript.ld"
set fh [open $ld r]; set txt [read $fh]; close $fh
regsub {(_STACK_SIZE\s*=\s*DEFINED\(_STACK_SIZE\)\s*\?\s*_STACK_SIZE\s*:\s*)0x[0-9A-Fa-f]+} $txt {\10x4000} txt
regsub {(_HEAP_SIZE\s*=\s*DEFINED\(_HEAP_SIZE\)\s*\?\s*_HEAP_SIZE\s*:\s*)0x[0-9A-Fa-f]+} $txt {\10x10000} txt
set fh [open $ld w]; puts -nonewline $fh $txt; close $fh
if {[catch {exec make -C $app CC=$gcc 2>@1} out]} { puts $out; error "firmware build failed" }
set elf [lindex [glob "$app/*.elf"] 0]
file copy -force $elf "$build/kc705_cfgd.elf"
puts "DONE: $build/kc705_cfgd.elf"
