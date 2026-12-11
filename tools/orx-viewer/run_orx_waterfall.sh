#!/bin/bash
# ORx 245.76 MSPS 实时瀑布图 (decim /2). 用法: run_orx_waterfall.sh [LO_MHz]
cd "$(dirname "$0")"
[ -x orx_drain ] || gcc -O2 -Wall -o orx_drain orx_drain.c
python3 orx_waterfall.py --decim 1 --lo "${1:-2400}" --fft 16384 --fps 25 "${@:2}"
