#!/bin/bash
# Make the Xilinx XDMA driver (dma_ip_drivers, poll_mode=1) load at boot for the KC705 (10ee:7038),
# with user access to /dev/xdma*. Does not unload a running driver. Re-run after a kernel update
# (rebuild xdma.ko for the new kernel first).
# usage: xdma_persist.sh [path/to/xdma.ko]
set -e
KO=${1:-$(dirname "$(readlink -f "$0")")/../../third_party/dma_ip_drivers/XDMA/linux-kernel/xdma/xdma.ko}
KV=$(uname -r)
sudo install -D -m 644 "$KO" /lib/modules/$KV/extra/xdma.ko
echo "override xdma * extra" | sudo tee /etc/depmod.d/kc705-xdma.conf      # wins over the in-tree dma/xilinx/xdma
sudo depmod -a
echo "options xdma poll_mode=1" | sudo tee /etc/modprobe.d/kc705-xdma.conf
echo "xdma" | sudo tee /etc/modules-load.d/kc705-xdma.conf
sudo tee /etc/udev/rules.d/60-kc705-xdma.rules >/dev/null <<'R'
ACTION=="add", SUBSYSTEM=="pci", ATTR{vendor}=="0x10ee", ATTR{device}=="0x7038", ATTR{driver_override}="xdma"
KERNEL=="xdma*", MODE="0666"
R
sudo udevadm control --reload
modinfo -n xdma
