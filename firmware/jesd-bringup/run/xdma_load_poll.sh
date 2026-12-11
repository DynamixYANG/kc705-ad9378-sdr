#!/bin/bash
# Load the Xilinx XDMA driver for the KC705 (02:00.0) and make its device nodes user-accessible.
set -e
KO=/home/yang/work/jesd/third_party/dma_ip_drivers/XDMA/linux-kernel/xdma/xdma.ko
DEV=0000:02:00.0
echo "KC705 XDMA (poll_mode=1): needs sudo to unbind the serial driver and insmod xdma.ko"
if [ -e /sys/bus/pci/devices/$DEV/driver ]; then
  echo "unbinding $(basename $(readlink /sys/bus/pci/devices/$DEV/driver)) from $DEV"
  echo $DEV | sudo tee /sys/bus/pci/devices/$DEV/driver/unbind >/dev/null
fi
lsmod | grep -q '^xdma ' && sudo rmmod xdma
sudo insmod $KO poll_mode=1
sleep 1
sudo chmod 666 /dev/xdma0_* 
ls -l /dev/xdma0_* | head
echo "XDMA_LOAD_OK" | tee /tmp/kc705_xdma_ok
read -p "done, press Enter to close" _
