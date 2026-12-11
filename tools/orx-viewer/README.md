# ORx live spectrum + waterfall (direct XDMA)

Full-band ORx display for the KC705 + AD9378 over PCIe, without SoapySDR or kc705-cfgd: works with the
`jesd-bringup` firmware. At ORX.DECIM /2 it shows 245.76 MHz around the LO (983 MB/s sc16).

* `orx_drain.c`: drains `/dev/xdma0_c2h_0` at full rate with SCHED_FIFO, frames packets, and passes one
  packet in N to stdout with counters (packets, seq errors, DISCONT, skipped bytes, FPGA overflows, MB/s).
* `orx_waterfall.py`: starts `orx_drain`, FFT (16384 points, Blackman, 4 averaged) and pyqtgraph spectrum +
  waterfall. `--sim` runs without hardware. Closing the window stops the FPGA stream (ORX.CTRL = 0).
* `run_orx_waterfall.sh [LO_MHz] [extra args]`: builds `orx_drain` if needed and starts the viewer at /2.
* `xdma_persist.sh [xdma.ko]`: load the XDMA driver at boot (poll_mode=1, depmod override of the in-tree
  `xdma`, udev `driver_override` for 10ee:7038, `/dev/xdma*` mode 0666). Re-run after kernel updates.

```sh
sudo apt install python3-pyqtgraph python3-numpy gcc
tools/orx-viewer/run_orx_waterfall.sh 2400
```

The LO value only labels the axis; set the LO and turn the radio on in the firmware console
(`lo <MHz>`, `init`, `radio`). An empty spectrum means the radio is off (ORx samples are zero).

## XDMA C2H notes (measured on Ubuntu 22.04, i7-6700, Gen2 x4, poll_mode=1)

* Use plain `read()`. `readv()` goes through the driver's `read_iter` AIO path, never completes, and keeps the
  channel open after the process exits (EBUSY until reboot).
* Do not `rmmod`/unbind `xdma` while a C2H request is stuck or ORx is streaming: that froze the host.
* C2H data is a byte stream. Reading exactly the bytes that complete the current packet keeps reads on
  TLAST; reads that run past TLAST lose data. Headless, `orx_drain` sustains 983.5 MB/s with seq err 0.
  With the GUI on the same 4-core CPU, about 10-20 packets per second are lost to CPU contention.
* A gqrx-like chain (DC removal, rotator + decimating FIR) reaches about 165 MSPS on this CPU, so gqrx cannot
  run 245.76 MSPS; this viewer only FFTs a sample of the packets.
