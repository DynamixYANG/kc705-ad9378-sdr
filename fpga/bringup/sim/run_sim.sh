#!/usr/bin/env bash
# Simulate the bring-up frequency counter with Icarus Verilog (apt install iverilog).
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
OUT="${TMPDIR:-/tmp}/bringup_fc_sim"
iverilog -g2012 -Wall -o "$OUT" "$HERE/tb_freq_counter.v" "$HERE/xpm_cdc_gray_stub.v" "$HERE/../rtl/bringup_freq_counter.v"
vvp -n "$OUT" | tee "$OUT.log"
grep -q '^PASS$' "$OUT.log"
