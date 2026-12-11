#!/bin/bash
# one-time: let lib_h2c use SCHED_FIFO, and give the XDMA poll threads RT priority (until driver reload)
B=/home/yang/work/jesd/firmware/jesd-bringup/run/pcie/lib/lib_h2c
sudo bash -c "setcap cap_sys_nice+ep $B && for p in \$(pgrep cmpl_status_th); do chrt -f -p 60 \$p; done" && touch /tmp/kc705_rt_ok
getcap $B; ps -eLo comm,cls,rtprio | grep cmpl
echo "Done, press Enter to close"; read
