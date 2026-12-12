###############################################################################
## Write the flash-boot set into the KC705 BPI flash and boot the FPGA from it.
##   vivado -mode batch -source scripts/program_flash.tcl -tclargs build/boot [cfgmem_part]
## Bitstream (with bootloader) at 0x0 (SW13 A25/A24 = 00), kc705-cfgd image at 0x01000000.
## Default part: 28f00ap30t-bpi-x16 (KC705 Micron PC28F00AP30TF); check with get_cfgmem_parts *28f00*.
## Afterwards: the FPGA reloads from flash (boot_hw_device); reboot the PCIe host so it enumerates again.
###############################################################################
set dir  [file normalize [lindex $argv 0]]
set part [expr {[llength $argv] > 1 ? [lindex $argv 1] : "28f00ap30t-bpi-x16"}]
set bit  "$dir/system_top_boot.bit"
set img  "$dir/kc705_cfgd_flash.bin"
set mcs  "$dir/kc705_flash.mcs"
foreach f [list $bit $img] { if {![file exists $f]} { error "$f missing (run scripts/build_boot.tcl)" } }
if {[catch {write_cfgmem -force -format mcs -size 128 -interface BPIx16 -loadbit "up 0x00000000 $bit" \
             -loaddata "up 0x01000000 $img" -file $mcs} msg]} {
    puts "write_cfgmem with .bin data failed ($msg); trying the .srec copy"
    write_cfgmem -force -format mcs -size 128 -interface BPIx16 -loadbit "up 0x00000000 $bit" \
        -loaddata "up 0x01000000 [file rootname $img].srec" -file $mcs
}
open_hw_manager
connect_hw_server
open_hw_target
set dev [lindex [get_hw_devices xc7k325t*] 0]
current_hw_device $dev
refresh_hw_device -update_hw_probes false $dev
create_hw_cfgmem -hw_device $dev [lindex [get_cfgmem_parts $part] 0]
set m [get_property PROGRAM.HW_CFGMEM $dev]
set_property PROGRAM.ADDRESS_RANGE {use_file} $m
set_property PROGRAM.FILES [list $mcs] $m
set_property PROGRAM.BPI_RS_PINS {none} $m
set_property PROGRAM.UNUSED_PIN_TERMINATION {pull-none} $m
set_property PROGRAM.BLANK_CHECK 0 $m
set_property PROGRAM.ERASE 1 $m
set_property PROGRAM.CFG_PROGRAM 1 $m
set_property PROGRAM.VERIFY 1 $m
set_property PROGRAM.CHECKSUM 0 $m
create_hw_bitstream -hw_device $dev [get_property PROGRAM.HW_CFGMEM_BITFILE $dev]
program_hw_devices $dev
refresh_hw_device $dev
program_hw_cfgmem -hw_cfgmem $m
puts "flash programmed and verified; booting the FPGA from flash"
boot_hw_device $dev
puts "DONE: now reboot the PCIe host (warm reboot) so it enumerates the board again"
