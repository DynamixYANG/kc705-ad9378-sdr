#!/bin/bash
# meas2.sh <tag> [tone_kHz=-10000] [scale=1000] [tty]: one Tx1 -> attenuator -> ORx1 measurement with whatever ORx LO
# is set (`orxlo aux <kHz>` separates Tx image / ORx image / Tx LOL). Set ORXOFF_KHZ to the offset used.
# Captures cap/<tag>_cw.bin (tone, Tx atten 0 dB) and cap/<tag>_off.bin (DDS off, Tx atten 0 dB).
# Ends with the DDS off and Tx atten 30 dB.
here=$(cd "$(dirname "$0")" && pwd)
t=$1; ft=${2:--10000}; sc=${3:-1000}
tty=${4:-/dev/serial/by-id/usb-Silicon_Labs_CP2103_USB_to_UART_Bridge_Controller_0001-if00-port0}
d=${ORXOFF_KHZ:-0}; nb=${CAPBYTES:-1048576}
mkdir -p cap
c() { printf '%s\r' "$1" > "$tty"; sleep "${2:-1}"; }
grab() { c "cap $nb 0" 2; timeout 300 xsct "$here/dump.tcl" $nb "cap/$1.bin" >/dev/null 2>&1; }
c 'txatt 0'; c "cw $ft $sc"; grab "${t}_cw"
c "cw $ft 0"; grab "${t}_off"
c 'txatt 30000'
lvl=$(python3 -c "import math;print(20*math.log10(int('$sc',16)/0x4000))")
echo "$t f=${ft}kHz d=${d}kHz: $(python3 "$here/meas2.py" "cap/${t}_cw.bin" "cap/${t}_off.bin" "$ft" "$d" "$lvl")"
