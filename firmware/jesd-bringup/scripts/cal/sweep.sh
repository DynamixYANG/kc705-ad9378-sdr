#!/bin/bash
# sweep.sh <tag> [scale]: Tx image vs tone frequency (both sides). A flat image means gain/phase imbalance
# (QEC can fix it); an image rising 6 dB/octave means an I/Q timing skew (e.g. FPGA/JESD sample offset), which
# the Talise QEC can only fix at one frequency.
here=$(cd "$(dirname "$0")" && pwd)
for f in -100000 -50000 -20000 -10000 -5000 -2000 2000 5000 10000 20000 50000 100000; do
  "$here/meas2.sh" "$1_f$f" "$f" "${2:-1000}"
done
