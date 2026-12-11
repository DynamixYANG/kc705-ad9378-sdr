#!/bin/bash
# usage: cwrun.sh <att_mdB> <tag>  (radio must be on, CW set)
cd /home/yang/work/jesd/firmware/jesd-bringup/run
source /tools/Xilinx/Vitis/2023.2/settings64.sh >/dev/null 2>&1
printf 'txatt %s\r' $1 > /dev/ttyUSB0; sleep 1
printf 'cap 65536 0\r' > /dev/ttyUSB0; sleep 2
timeout 120 xsct dump.tcl 65536 cap/$2.bin >/dev/null 2>&1
python3 spectrum.py cap/$2.bin cap/$2 491.52e6 "ORx1 loopback, Tx1 CW +10 MHz -12 dBFS, Tx atten $(($1/1000)) dB"
python3 - cap/$2.npy <<'P'
import sys,numpy as np
x=np.load(sys.argv[1]); x=x-x.mean(); N=len(x); w=np.blackman(N)
s=np.abs(np.fft.fftshift(np.fft.fft(x*w)))/(w.sum()*32768); f=np.fft.fftshift(np.fft.fftfreq(N,1/491.52e6))/1e6
d=20*np.log10(s+1e-15); k=np.argmax(d)
for f0 in (9.9975,-9.9975,19.995,-19.995,29.9925): 
  i=np.argmin(abs(f-f0)); print(f"  {f0:+.3f} MHz: {d[i-3:i+4].max():.1f} dBFS")
print(f"  strongest (DC removed): {d[k]:.1f} dBFS at {f[k]:.3f} MHz; ADC peak code {np.abs(np.load(sys.argv[1])).max():.0f}")
P
