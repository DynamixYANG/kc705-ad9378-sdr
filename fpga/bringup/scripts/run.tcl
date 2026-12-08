###############################################################################
## Program the KC705 over JTAG and start the bring-up firmware (XSCT).
##
##   cd fpga/bringup && xsct scripts/run.tcl
##
## Open the KC705 USB-UART (CP2103, 115200 8N1) in a terminal before running this.
###############################################################################

set script_dir [file dirname [file normalize [info script]]]
set build [file normalize "$script_dir/../build"]

connect
targets -set -nocase -filter {name =~ "xc7k325t*"}
fpga -file "$build/kc705_bringup.bit"
after 500
targets -set -nocase -filter {name =~ "*MicroBlaze*#0*"}
rst -processor
dow "$build/bringup.elf"
con
puts "firmware running, see the UART console"
disconnect
