#!/usr/bin/env bash
# Simulate the bring-up frequency counter with Icarus Verilog (apt install iverilog).
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
OUT="${TMPDIR:-/tmp}/bringup_fc_sim"
iverilog -g2012 -Wall -o "$OUT" "$HERE/tb_freq_counter.v" "$HERE/xpm_cdc_gray_stub.v" "$HERE/../rtl/bringup_freq_counter.v"
vvp -n "$OUT" | tee "$OUT.log"
grep -q '^PASS$' "$OUT.log"

# 16x2 LCD driver (fpga/rtl/common/lcd1602.v) + AXI front end, against an HD44780 model
OUT2="${TMPDIR:-/tmp}/bringup_lcd_sim"
iverilog -g2012 -Wall -o "$OUT2" "$HERE/tb_lcd.v" "$HERE/../rtl/axi_lcd1602.v" "$HERE/../../rtl/common/lcd1602.v"
vvp -n "$OUT2" | tee "$OUT2.log"
grep -q '^PASS$' "$OUT2.log"
