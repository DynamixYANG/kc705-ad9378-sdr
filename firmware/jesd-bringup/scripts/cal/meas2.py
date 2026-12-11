# meas2.py <cw.bin> <off.bin> <tone_kHz> <orx_lo_offset_kHz> [tone_dBFS_at_Tx]
# ORx1 captures (491.52 MSPS, sc16) with the ORx LO = Tx LO + offset (orxlo aux). Bins, relative to the ORx LO:
#   tone f-d, Tx image -f-d, ORx image of the tone d-f, Tx LO leakage -d, ORx DC 0.
# With offset 0 the Tx and ORx images share a bin (the old meas.py case) and LOL is not separable here.
# The DDS sign is detected from the tone. LOL is also given in dBFS at the Tx (datasheet units),
# using the tone's digital level (default -12.04 dBFS = DDS scale 0x1000).
import sys, numpy as np
FS = 491.52e6
def load(fn):
    r = np.fromfile(fn, dtype="<i2").astype(float); return (r[0::2] + 1j * r[1::2]) / 32768
def spec(x):
    N = len(x); w = np.blackman(N)
    return np.abs(np.fft.fft(x * w)) / w.sum(), np.fft.fftfreq(N, 1 / FS)
def lvl(s, f, f0, hw=4):
    i = np.argmin(abs(f - f0)); return 20 * np.log10(s[max(i - hw, 0):i + hw + 1].max() + 1e-15)
cw, off = load(sys.argv[1]), load(sys.argv[2])
ft, d = float(sys.argv[3]) * 1e3, float(sys.argv[4]) * 1e3
tone_dbfs = float(sys.argv[5]) if len(sys.argv) > 5 else -12.04
s, f = spec(cw); so, fo = spec(off)
# ORx bins are RF - ORx LO (checked: Tx LOL tracks -d). The DDS sign is detected from the tone (cw <kHz>
# puts the tone at LO - kHz on this board), so fe = the tone's real RF offset from the Tx LO.
dds = 1 if lvl(s, f, ft - d) >= lvl(s, f, -ft - d) else -1
ft = dds * ft
b = lambda x: x
T = lvl(s, f, b(ft - d))
txi = lvl(s, f, b(-ft - d)); rxi = lvl(s, f, b(d - ft))
lol_cw = lvl(s, f, b(-d)) if d else float("nan"); lol = lvl(so, fo, b(-d)) if d else float("nan")
floor = 20 * np.log10(np.median(s) + 1e-15)
bins = {"tone": ft - d, "Tx image": -ft - d, "ORx image": d - ft, "Tx LOL": -d, "ORx DC": 0.0,
        "ORx image of LOL": d, "ORx image of Tx image": ft + d}
clash = [(a, c) for a in bins for c in bins if a < c and abs(bins[a] - bins[c]) < 50e3]
out = f"tone {T:.1f} dBFS (RF offset {ft/1e6:+.2f} MHz) | Tx image {txi - T:.1f} dBc"
out += f" | ORx image {rxi - T:.1f} dBc" if d else " (Tx+ORx image, same bin)"
if d:
    out += f" | Tx LOL {lol - T:.1f} dBc = {lol - T + tone_dbfs:.1f} dBFS (with tone {lol_cw - T:.1f} dBc)"
out += f" | ORx DC {lvl(so, fo, 0.0, 2):.1f} dBFS | median floor {floor - T:.1f} dBc"
if clash: out += " | WARNING bins collide: " + ", ".join(f"{a}/{c}" for a, c in clash)
print(out)
