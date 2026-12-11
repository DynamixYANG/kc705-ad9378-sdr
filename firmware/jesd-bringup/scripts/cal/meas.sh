#!/bin/bash
# meas.sh <tag> [tty] : Tx1 -> attenuator -> ORx1 loopback measurement with the jesd-bringup console.
# Needs: radio on (`radio`), Vitis settings for xsct, hw_server on 127.0.0.1:3121.
# Captures (cap/<tag>_*.bin): CW -10 MHz at Tx atten 0 dB; DDS off at Tx atten 0 dB; DDS off at 41.95 dB.
# Prints tone / image (QMC) / ORx DC / Tx LO leakage (DC difference between the two DDS-off captures).
# Ends with Tx atten 0 dB and the CW on: set `txatt` back afterwards.
here=$(cd "$(dirname "$0")" && pwd)
tty=${2:-/dev/ttyUSB0}
t=$1
mkdir -p cap
c() { printf '%s\r' "$1" > "$tty"; sleep "${2:-1}"; }
grab() { c 'cap 65536 0' 2; timeout 120 xsct "$here/dump.tcl" 65536 "cap/$1.bin" >/dev/null 2>&1; }
c 'txatt 0'; c 'cw 10000 1000'; grab "${t}_cw"
c 'cw 10000 0'; grab "${t}_dcon"
c 'txatt 41950'; grab "${t}_dcoff"
c 'txatt 0'; c 'cw 10000 1000'
echo "$t: $(python3 "$here/meas.py" "cap/${t}_cw.bin" "cap/${t}_dcon.bin" "cap/${t}_dcoff.bin")"
