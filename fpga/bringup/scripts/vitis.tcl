###############################################################################
## Build the MicroBlaze bring-up firmware with XSCT and HSI (Vitis 2023.2).
##
##   cd fpga/bringup && xsct scripts/vitis.tcl
##
## The Vitis 2023.2 "embedded" install has no classic workspace flow (setws/platform/app
## fail with "--classic option is not supported"), so this script uses HSI directly:
##   1. hsi::generate_app makes the standalone BSP and an empty application.
##      Its own compile fails at link time (no main()); that is expected.
##   2. sw/src is copied into the app, the stack is set to 8 KB in lscript.ld.
##   3. make builds the elf with the Vitis mb-gcc.
##
## Input:  build/kc705_bringup.xsa (from build.tcl)
## Output: build/bringup.elf
###############################################################################

set script_dir [file dirname [file normalize [info script]]]
set root  [file normalize "$script_dir/.."]
set build "$root/build"
set xsa   "$build/kc705_bringup.xsa"
set app   "$build/fw/app"

if {![file exists $xsa]} { error "$xsa not found, run scripts/build.tcl first" }
if {![info exists ::env(XILINX_VITIS)]} { error "XILINX_VITIS not set: source <Vitis>/settings64.sh first" }
set gcc "$::env(XILINX_VITIS)/gnu/microblaze/lin/bin/mb-gcc"
if {![file executable $gcc]} { error "$gcc not found" }

file delete -force "$build/fw"
file mkdir "$build/fw"

# 1. BSP + empty application
hsi::open_hw_design $xsa
set proc [lindex [hsi::get_cells -hierarchical -filter {IP_TYPE==PROCESSOR}] 0]
puts "processor: $proc"
if {[catch {hsi::generate_app -os standalone -proc $proc -app empty_application -dir $app -compile} msg]} {
    puts "generate_app: compile step failed as expected (no main yet): [lindex [split $msg \n] 0]"
}
hsi::close_hw_design [hsi::current_hw_design]
if {![file exists "$app/Makefile"]} { error "generate_app did not create $app/Makefile" }

# 2. firmware sources and 8 KB stack (default 1 KB)
foreach f [glob "$root/sw/src/*.c" "$root/sw/src/*.h"] { file copy -force $f $app }
set ld "$app/lscript.ld"
set fh [open $ld r]; set txt [read $fh]; close $fh
set n [regsub {(_STACK_SIZE\s*=\s*DEFINED\(_STACK_SIZE\)\s*\?\s*_STACK_SIZE\s*:\s*)0x[0-9A-Fa-f]+} $txt {\10x2000} txt]
if {$n != 1} { error "could not set _STACK_SIZE in $ld" }
set fh [open $ld w]; puts -nonewline $fh $txt; close $fh

# 3. compile and link
# xparameters.h may warn that the DLMB/ILMB macros are redefined; that is harmless.
if {[catch {exec make -C $app CC=$gcc 2>@1} out]} {
    puts $out
    error "firmware build failed"
}
puts $out
set elf [lindex [glob "$app/*.elf"] 0]
file copy -force $elf "$build/bringup.elf"
puts "DONE: $build/bringup.elf"
