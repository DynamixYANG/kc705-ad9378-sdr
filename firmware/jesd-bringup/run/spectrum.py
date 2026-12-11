import sys, numpy as np, matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
fn, out, fs, title = sys.argv[1], sys.argv[2], float(sys.argv[3]), sys.argv[4]
raw = np.fromfile(fn, dtype="<i2")
iq = (raw[0::2].astype(float) + 1j * raw[1::2].astype(float))
np.save(out + ".npy", iq)
n = len(iq)
w = np.blackman(n)
spec = np.fft.fftshift(np.fft.fft(iq * w)) / (np.sum(w) * 32768.0)
db = 20 * np.log10(np.abs(spec) + 1e-15)
f = np.fft.fftshift(np.fft.fftfreq(n, 1 / fs)) / 1e6
k = np.argmax(db)
peak = (f[k], db[k])
fig, ax = plt.subplots(2, 1, figsize=(11, 8))
ax[0].plot(f, db, lw=0.6)
ax[0].set_xlabel("frequency offset from LO (MHz)"); ax[0].set_ylabel("dBFS")
ax[0].set_ylim(-160, 5); ax[0].grid(alpha=.3)
ax[0].set_title(f"{title}: peak {peak[1]:.1f} dBFS at {peak[0]:.3f} MHz, {n} samples @ {fs/1e6:.2f} MSPS")
m = min(400, n)
ax[1].plot(iq.real[:m], lw=.7, label="I"); ax[1].plot(iq.imag[:m], lw=.7, label="Q")
ax[1].set_xlabel("sample"); ax[1].set_ylabel("code"); ax[1].legend(); ax[1].grid(alpha=.3)
fig.tight_layout(); fig.savefig(out + ".png", dpi=110)
print(f"N={n} peak {peak[1]:.2f} dBFS at {peak[0]:.4f} MHz; rms {np.sqrt(np.mean(np.abs(iq)**2)):.1f} codes; max |I|,|Q| {np.abs(iq.real).max():.0f},{np.abs(iq.imag).max():.0f}")
