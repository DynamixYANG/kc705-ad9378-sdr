#!/usr/bin/env bash
# Put the firmware into the bitstream's BRAM so the board boots the test without JTAG/XSCT
# (e.g. for writing to the KC705 BPI flash). Needs Vivado (updatemem) on PATH.
#   cd fpga/bringup && scripts/merge_elf.sh   -> build/kc705_bringup_with_fw.bit
set -euo pipefail
B="$(cd "$(dirname "$0")/.." && pwd)/build"
# The MicroBlaze instance path as Vivado wrote it into the .mmi
PROC=$(grep -o 'Processor Endianness="[A-Za-z]*" InstPath="[^"]*"' "$B/kc705_bringup.mmi" | head -1 | sed 's/.*InstPath="\([^"]*\)"/\1/')
echo "processor: $PROC"
updatemem -force -meminfo "$B/kc705_bringup.mmi" -data "$B/bringup.elf" \
  -bit "$B/kc705_bringup.bit" -proc "$PROC" -out "$B/kc705_bringup_with_fw.bit"
echo "DONE: $B/kc705_bringup_with_fw.bit"
