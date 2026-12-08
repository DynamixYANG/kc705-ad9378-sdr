#!/usr/bin/env bash
# Fetch the pinned open-source HDL the FPGA build and simulations need into fpga/ext/.
# Not committed (see LICENSES.md). Safe to re-run.
set -euo pipefail
EXT="$(cd "$(dirname "$0")/.." && pwd)/ext"
mkdir -p "$EXT"
fetch() { # name url commit [branch]
  local name=$1 url=$2 commit=$3 branch=${4:-}
  if [ -e "$EXT/$name/.git" ]; then
    echo "$name: present ($(git -C "$EXT/$name" rev-parse --short HEAD))"; return
  fi
  git init -q "$EXT/$name"
  git -C "$EXT/$name" remote add origin "$url"
  git -C "$EXT/$name" fetch -q --depth 1 origin "$commit"
  git -C "$EXT/$name" checkout -q FETCH_HEAD
  echo "$name: $commit${branch:+ ($branch)}"
}
# ADI HDL, release branch matching Vivado 2023.2 (JESD204, util_adxcvr, TPL, cpack/upack, sysid ...)
fetch adi-hdl          https://github.com/analogdevicesinc/hdl.git       d146370c10fdd55156de2bafdd9b24292c01b6e1 hdl_2023_r2
# Alex Forencich's MIT-licensed libraries: 10G MAC + UDP/IP stack, AXI-Stream FIFOs/muxes, AXI RAM model
fetch verilog-ethernet https://github.com/alexforencich/verilog-ethernet.git 77320a9471d19c7dd383914bc049e02d9f4f1ffb
fetch verilog-axis     https://github.com/alexforencich/verilog-axis.git     48ff7a7e2ef782cf778d47910cf85835c64b1bce
fetch verilog-axi      https://github.com/alexforencich/verilog-axi.git      516bd5dadc3365b7f9e225d2af8fe0b8d804fe53
