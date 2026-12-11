#!/bin/bash
# meas.sh <tag> : radio on and CW configured by caller; Tx atten 0 dB for the measurement
cd /home/yang/work/jesd/firmware/jesd-bringup/run
source /tools/Xilinx/Vitis/2023.2/settings64.sh >/dev/null 2>&1
t=$1
c() { printf '%s\r' "$1" > /dev/ttyUSB0; sleep ${2:-1}; }
grab() { c 'cap 65536 0' 2; timeout 120 xsct dump.tcl 65536 cap/$1.bin >/dev/null 2>&1; }
c 'txatt 0'; c 'cw 10000 1000'; grab ${t}_cw
python3 spectrum.py cap/${t}_cw.bin cap/${t}_cw 491.52e6 "$t: Tx1 CW -10 MHz, Tx atten 0 dB" >/dev/null
c 'cw 10000 0'; grab ${t}_dcon
c 'txatt 41950'; grab ${t}_dcoff
c 'txatt 0'; c 'cw 10000 1000'
echo "$t: $(python3 meas.py cap/${t}_cw.bin cap/${t}_dcon.bin cap/${t}_dcoff.bin)"
