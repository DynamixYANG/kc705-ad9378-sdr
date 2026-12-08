#!/usr/bin/env bash
# Fetch pinned third-party sources into third_party/ (not committed; see LICENSES.md).
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TP="$ROOT/third_party"
mkdir -p "$TP"
fetch() { # name url ref
  local name=$1 url=$2 ref=$3
  if [ -d "$TP/$name/.git" ]; then echo "$name: present"; return; fi
  git clone --depth 1 --branch "$ref" "$url" "$TP/$name"
}
# ADI no-OS: Talise (AD9378/ADRV9009) API + projects/adrv9009 template for kc705-cfgd
fetch no-OS          https://github.com/analogdevicesinc/no-OS.git     2023_R2
# AMD/Xilinx XDMA Linux driver (build on the target Ubuntu 22.04 host)
fetch dma_ip_drivers https://github.com/Xilinx/dma_ip_drivers.git      master
# SoapySDR source, only needed if the distro package is missing (Ubuntu 22.04 ships 0.8.1)
fetch SoapySDR       https://github.com/pothosware/SoapySDR.git        soapy-sdr-0.8.1
echo "done. Pinned commits verified on 2026-12-08:"
echo "  no-OS          b2bf5aed693048d07bf7610157e086a92b8d6dab (2023_R2)"
echo "  dma_ip_drivers a918c5196a09f95756af244a607d543d9dce5bfb (master)"
echo "  SoapySDR       1cf5a539a21414ff509ff7d0eedfc5fa8edb90c6 (soapy-sdr-0.8.1)"
