#!/bin/bash
# load.sh: JTAG-load my ELF (no FPGA reload), retry init until both links are DATA
source /tools/Xilinx/Vitis/2023.2/settings64.sh >/dev/null 2>&1
L=~/work/txcal/run/uart.log; n=$(stat -c %s $L)
ELF=${ELF:-~/work/txcal/firmware/jesd-bringup/build/jesd_bringup.elf} timeout 120 xsct ~/work/jesd/firmware/jesd-bringup/run/load_fw_only.tcl 2>&1 | tail -1
timeout 90 bash -c "until tail -c +$((n+1)) $L | grep -aq 'jesd> '; do sleep 1; done"
r=$(tail -c +$((n+1)) $L | grep -a "=====" | tail -1); echo "$r"
for i in 1 2 3 4; do echo "$r" | grep -q "Tx link DATA" && break; r=$(~/work/txcal/run/con.sh init 90 | grep -a "=====" | tail -1); echo "$r"; done
