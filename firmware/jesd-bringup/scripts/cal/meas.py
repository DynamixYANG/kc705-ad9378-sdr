# meas.py <cw.bin> <dc_on.bin> <dc_off.bin>: tone, image, ORx DC and Tx LO leakage from ORx1 captures (491.52 MSPS, sc16)
import sys, numpy as np
def load(fn):
    r=np.fromfile(fn,dtype="<i2"); return r[0::2]+1j*r[1::2]
def tone(x, f0, fs=491.52e6):
    x=x-x.mean(); N=len(x); w=np.blackman(N)
    s=np.abs(np.fft.fft(x*w))/(w.sum()*32768); f=np.fft.fftfreq(N,1/fs)
    i=np.argmin(abs(f-f0)); return 20*np.log10(s[max(i-3,0):i+4].max())
cw, dc_on, dc_off = load(sys.argv[1]), load(sys.argv[2]), load(sys.argv[3])
T=tone(cw,-9.9975e6); I=tone(cw,9.9975e6)
d_on, d_off = dc_on.mean()/32768, dc_off.mean()/32768
lol=20*np.log10(abs(d_on-d_off)+1e-12)
print(f"tone {T:.1f} dBFS | image {I:.1f} dBFS = {I-T:.1f} dBc | ORx DC (Tx atten 42 dB) {20*np.log10(abs(d_off)):.1f} dBFS | Tx LO leakage {lol:.1f} dBFS = {lol-T:.1f} dBc")
