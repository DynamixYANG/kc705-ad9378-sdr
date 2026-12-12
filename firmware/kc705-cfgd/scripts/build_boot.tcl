###############################################################################
## Flash boot for kc705-cfgd: build the LMB bootloader, merge it into the bitstream, pack the firmware.
##   xsct scripts/build_boot.tcl <system_top.xsa>        (after scripts/build_fw.tcl)
## Outputs in build/boot/:
##   kc705_boot.elf           bootloader (LMB BRAM)
##   system_top_boot.bit      bitstream with the bootloader in the MicroBlaze BRAM (updatemem)
##   kc705_cfgd_flash.bin/.srec  firmware image for flash offset 0x01000000 (scripts/mkimage.py)
## Then program both into the BPI flash with scripts/program_flash.tcl (Vivado / Vivado Lab).
###############################################################################
set root  [file normalize "[file dirname [info script]]/.."]
set build "$root/build"
set out   "$build/boot"
set xsa   [file normalize [lindex $argv 0]]
set app   "$out/app"
set gcc   "$::env(XILINX_VITIS)/gnu/microblaze/lin/bin/mb-gcc"
if {![file exists $xsa]} { error "usage: xsct scripts/build_boot.tcl <system_top.xsa>" }
if {![file exists "$build/kc705_cfgd.elf"]} { error "build/kc705_cfgd.elf missing: run scripts/build_fw.tcl first" }
file delete -force $out
file mkdir $out

# 1. bootloader app in LMB
hsi::open_hw_design $xsa
set proc [lindex [hsi::get_cells -hierarchical -filter {IP_TYPE==PROCESSOR}] 0]
if {[catch {hsi::generate_app -os standalone -proc $proc -app empty_application -dir $app -compile} msg]} {
    puts "generate_app: compile step failed as expected (no main yet)"
}
hsi::close_hw_design [hsi::current_hw_design]
file copy -force "$root/boot/bootloader.c" $app
set ld "$app/lscript.ld"
set fh [open $ld r]; set txt [read $fh]; close $fh
# the local-memory region (name contains "lmb"); place every section there
set lmb ""
foreach line [split $txt "\n"] {
    if {[regexp {^\s*(\S*[lL][mM][bB]\S*)\s*:\s*ORIGIN} $line -> name]} { set lmb $name; break }
}
if {$lmb eq ""} { error "no LMB memory region in $ld" }
regsub -all {>\s*[A-Za-z0-9_]+} $txt "> $lmb" txt
regsub {(_STACK_SIZE\s*=\s*DEFINED\(_STACK_SIZE\)\s*\?\s*_STACK_SIZE\s*:\s*)0x[0-9A-Fa-f]+} $txt {\10x800} txt
regsub {(_HEAP_SIZE\s*=\s*DEFINED\(_HEAP_SIZE\)\s*\?\s*_HEAP_SIZE\s*:\s*)0x[0-9A-Fa-f]+} $txt {\10x0} txt
set fh [open $ld w]; puts -nonewline $fh $txt; close $fh
if {[catch {exec make -C $app CC=$gcc 2>@1} res]} { puts $res; error "bootloader build failed" }
set belf "$out/kc705_boot.elf"
file copy -force [lindex [glob "$app/*.elf"] 0] $belf
puts "bootloader: $belf (all sections in $lmb)"

# 2. merge into the bitstream (bit + mmi come from the XSA, which is a zip)
set xdir "$out/xsa"
file mkdir $xdir
exec unzip -o -q $xsa -d $xdir
set bit [lindex [glob -nocomplain "$xdir/*.bit"] 0]
set mmi [lindex [glob -nocomplain "$xdir/*.mmi"] 0]
if {$bit eq "" || $mmi eq ""} { error "XSA has no .bit / .mmi (export it with write_hw_platform -include_bit)" }
set fh [open $mmi r]; set m [read $fh]; close $fh
if {![regexp {<Processor[^>]*InstPath="([^"]+)"} $m -> inst]} { error "no processor in $mmi" }
set upd [expr {[info exists ::env(XILINX_VIVADO)] ? "$::env(XILINX_VIVADO)/bin/updatemem" : "updatemem"}]
if {[catch {exec $upd -force -meminfo $mmi -bit $bit -data $belf -proc $inst -out "$out/system_top_boot.bit" 2>@1} res]} {
    puts $res; error "updatemem failed"
}
puts "bitstream: $out/system_top_boot.bit (bootloader in $inst)"

# 3. firmware image
puts [exec python3 "$root/scripts/mkimage.py" "$build/kc705_cfgd.elf" "$out/kc705_cfgd_flash.bin"]
puts "DONE: program with  vivado -mode batch -source scripts/program_flash.tcl -tclargs $out"
