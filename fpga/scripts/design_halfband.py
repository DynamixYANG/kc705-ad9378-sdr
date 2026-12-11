#!/usr/bin/env python3
"""Design the 39-tap halfband used by fpga/rtl/dsp (hb_coef.vh) and print its quantised coefficients and
response. Minimax-like design by iteratively reweighted least squares on the halfband's odd-tap amplitude
function G(w) = 2 sum g_k cos((2k-1) w), which must be ~0.5 over the passband (the centre tap 0.5 then makes the
filter 1 in the passband and 0 in the stopband, by symmetry about fs/4).

Usage: design_halfband.py [--check]   (--check compares with hb_coef.vh and exits 1 on a mismatch)
"""
import re
import sys
from pathlib import Path

import numpy as np

M, FP, SCALE = 10, 0.2, 1 << 17  # pairs, passband edge (x fs_in), coefficient scale


def design(iters=200):
    w = np.linspace(0, 2 * np.pi * FP, 2000)
    k = np.arange(1, M + 1)
    A = np.cos(np.outer(w, 2 * k - 1))
    wt = np.ones_like(w)
    for _ in range(iters):
        g, *_ = np.linalg.lstsq(A * wt[:, None], 0.25 * wt, rcond=None)
        e = np.abs(A @ g - 0.25)
        wt = wt * (e / e.max() + 1e-3) ** 0.5
        wt /= wt.max()
    return g


def response(gq):
    h = np.zeros(4 * M - 1)
    c = 2 * M - 1
    h[c] = 0.5
    for i, v in enumerate(gq, 1):
        h[c - (2 * i - 1)] = h[c + (2 * i - 1)] = v / SCALE
    f = np.linspace(0, 0.5, 8192)
    H = np.abs(np.exp(-2j * np.pi * np.outer(f, np.arange(len(h)))) @ h)
    pb = 20 * np.log10(H[f <= FP])
    sb = 20 * np.log10(H[f >= 0.5 - FP].max())
    return pb.max() - pb.min(), sb


def main():
    gq = np.round(design() * SCALE).astype(int)
    ripple, stop = response(gq)
    print("g =", [int(v) for v in gq])
    print(f"passband 0..{FP} fs ripple {ripple:.4f} dB, stopband {0.5 - FP}..0.5 fs {stop:.1f} dB")
    if "--check" in sys.argv:
        vh = (Path(__file__).resolve().parents[1] / "rtl/dsp/hb_coef.vh").read_text()
        have = [int(v.replace("-18'sd", "-").replace("18'sd", "")) for v in re.findall(r"\d+: hb_g = (-?18'sd\d+);", vh)]
        r2, s2 = response(np.array(have))
        print(f"hb_coef.vh: ripple {r2:.4f} dB, stopband {s2:.1f} dB")
        if s2 > -68 or r2 > 0.01:
            sys.exit(1)


if __name__ == "__main__":
    main()
