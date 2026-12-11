"""FPGA rate conversion: ORx halfband decimation and Tx halfband interpolation (x/÷ 2, 4, 8).

Checks passband gain, alias / image rejection, output rate, and that the latency compensation puts an
impulse at its true time (ORx timestamps) or a fixed, known delay (Tx).
"""
import math
import os

import cocotb
import numpy as np
from cocotb.clock import Clock
from cocotb.triggers import ClockCycles, FallingEdge, RisingEdge, ReadOnly

import tbutil

DSP = tbutil.RTL / "dsp"


def s16(v):
    v &= 0xFFFF
    return v - 0x10000 if v & 0x8000 else v


def cplx(word32):
    return complex(s16(word32), s16(word32 >> 16))


def pack(z):
    i = int(round(z.real)) & 0xFFFF
    q = int(round(z.imag)) & 0xFFFF
    return (q << 16) | i


def tone_db(x, f):
    """Amplitude (dBFS re 32767) of the complex tone at normalised frequency f in x (Hann window)."""
    n = np.arange(len(x))
    w = np.hanning(len(x))
    a = abs(np.sum(x * w * np.exp(-2j * np.pi * f * n))) / np.sum(w)
    return 20 * math.log10(max(a, 1e-9) / 32767)


# ---------------------------------------------------------------------------------------------- ORx
async def orx_run(dut, log2d, gen, ncyc):
    """Drive the ORx bus with gen(t) (t = JESD sample index) on slot 0, collect output samples."""
    await FallingEdge(dut.clk)
    dut.log2d.value = log2d
    dut.rst.value = 1
    dut.bus.value = 0
    dut.bus_t.value = 0
    await ClockCycles(dut.clk, 4)
    await FallingEdge(dut.clk)
    dut.rst.value = 0
    out = []   # (time, sample)
    t = 0
    for _ in range(ncyc):
        await FallingEdge(dut.clk)
        w = pack(gen(t)) | (pack(gen(t + 1)) << 64)
        dut.bus.value = w
        dut.bus_t.value = t
        await RisingEdge(dut.clk)
        await ReadOnly()
        if int(dut.valid.value):
            d = int(dut.data.value)
            t0 = int(dut.data_t.value)
            D = 1 << log2d
            for k in range(4):
                out.append((t0 + k * D, cplx(d >> (32 * k))))
        t += 2
    return out


@cocotb.test()
async def orx_decimation(dut):
    if dut._name != "orx_decim":
        return
    # the filter windows have no reset: drive the inputs before the first clock edge (no X in the window)
    dut.bus.value = 0
    dut.bus_t.value = 0
    dut.rst.value = 1
    cocotb.start_soon(Clock(dut.clk, 4, unit="ns").start())
    amp = 0.5 * 32767
    for log2d in (1, 2, 3):
        D = 1 << log2d
        fo = 1.0 / D                       # output rate, normalised to the JESD rate
        # in-band tone at 0.15 of the output rate, and an alias-band tone that would fold onto -0.15
        f_in = 0.15 * fo
        f_alias = f_in + fo * 0.7           # lands in the stopband of the last stage, folds in-band
        ncyc = 1200 * D
        out = await orx_run(dut, log2d, lambda t: amp * np.exp(2j * np.pi * f_in * t), ncyc)
        ts = [t for t, _ in out]
        bad = [(i, a, b) for i, (a, b) in enumerate(zip(ts, ts[1:])) if (b - a) % (1 << 64) != D]
        assert not bad, f"timestamps not spaced by {D}: {bad[:5]}"
        x = np.array([s for _, s in out][64:])
        g = tone_db(x, f_in * D) - 20 * math.log10(0.5)
        assert abs(g) < 0.1, (log2d, g)
        out = await orx_run(dut, log2d, lambda t: amp * np.exp(2j * np.pi * f_alias * t), ncyc)
        x = np.array([s for _, s in out][64:])
        rej = 20 * math.log10(0.5) - tone_db(x, (f_alias * D) % 1.0)
        dut._log.info("decim /%d: gain %.3f dB, alias rejection %.1f dB", D, g, rej)
        assert rej > 60, (log2d, rej)
        # impulse at a known time: the output peak must be stamped with that time (to one output sample)
        T = 4000 + 2 * D * 37 + 1
        out = await orx_run(dut, log2d, lambda t: 30000.0 if t == T else 0.0, 3000 + 300 * D)
        # skip the start: the windows still hold the previous run's tone (they are not reset)
        pk = max((p for p in out if 2000 <= p[0] < 1 << 62), key=lambda p: abs(p[1]))
        dut._log.info("decim /%d: impulse at %d, peak stamped %d", D, T, pk[0])
        assert os.environ.get("CAL") or pk[0] == T, (log2d, T, pk[0])
        # output words start on stamps == 1 mod 4D (the Tx interpolator's word grid in the core)
        assert all((t - 1) % (4 * D) == 0 for t, _ in out[::4]), (log2d, out[0][0])


def test_orx_decim():
    tbutil.run("orx_decim", [DSP / "orx_decim.v", DSP / "hb_dec.v", DSP / "hb_mac.v"], "test_resample",
               includes=[DSP], parameters={})


# ----------------------------------------------------------------------------------------------- Tx
async def tx_run(dut, log2d, mask, gen, ncyc):
    """Feed host samples gen(k) per slot on ready, collect the JESD bus. Returns (bus samples per slot,
    clock index of the first pull)."""
    await FallingEdge(dut.clk)
    dut.log2d.value = log2d
    dut.chan_mask.value = mask
    dut.rst.value = 1
    dut.word.value = 0
    dut.time_now.value = 0
    await ClockCycles(dut.clk, 4)
    await FallingEdge(dut.clk)
    dut.rst.value = 0
    k = 0                                  # host sample index
    ch0, ch1 = [], []
    first = None
    for c in range(ncyc):
        await FallingEdge(dut.clk)
        if mask == 3:
            w = pack(gen(k, 0)) | (pack(gen(k, 1)) << 32) | (pack(gen(k + 1, 0)) << 64) | (pack(gen(k + 1, 1)) << 96)
        else:
            w = sum(pack(gen(k + j, 0)) << (32 * j) for j in range(4))
        dut.word.value = w
        dut.time_now.value = 2 * c
        await ReadOnly()
        took = int(dut.ready.value)
        await RisingEdge(dut.clk)
        await ReadOnly()
        b = int(dut.bus.value)
        ch0 += [cplx(b), cplx(b >> 64)]
        ch1 += [cplx(b >> 32), cplx(b >> 96)]
        if took:
            if first is None:
                first = c
            k += 2 if mask == 3 else 4
    return np.array(ch0), np.array(ch1), first


@cocotb.test()
async def tx_interpolation(dut):
    if dut._name != "tx_interp":
        return
    dut.word.value = 0
    dut.time_now.value = 0
    dut.rst.value = 1
    dut.log2d.value = 0
    dut.chan_mask.value = 3
    cocotb.start_soon(Clock(dut.clk, 4, unit="ns").start())
    amp = 0.5 * 32767
    for log2d in (1, 2, 3):
        D = 1 << log2d
        fh = 0.17                           # tone at 0.17 of the host rate
        for mask in (3, 1):
            x0, x1, _ = await tx_run(dut, log2d, mask, lambda k, ch: amp * np.exp(2j * np.pi * fh * k * (1 if ch == 0 else -1)), 1500 * D)
            x = x0[400 * D:]
            g = tone_db(x, fh / D) - 20 * math.log10(0.5)
            # images of the host-rate spectrum sit at fh/D + m/D
            img = max(tone_db(x, (fh + m) / D) for m in range(1, D))
            dut._log.info("interp x%d mask %d: gain %.3f dB, worst image %.1f dBc", D, mask, g, img - tone_db(x, fh / D))
            assert abs(g) < 0.1, (log2d, mask, g)
            assert tone_db(x, fh / D) - img > 60, (log2d, mask)
            if mask == 3:
                y = x1[400 * D:]
                assert abs(tone_db(y, -fh / D) - tone_db(x, fh / D)) < 0.1
            else:
                # the filter windows are not reset: the previous run's tail flushes out within the latency
                assert np.max(np.abs(x1[64 * D:])) == 0
        # impulse: host sample 0 of a word pulled at clock c appears at the DAC at a fixed delay
        x0, _, first = await tx_run(dut, log2d, 3, lambda k, ch: 30000.0 if (k == 64 and ch == 0) else 0.0, 400 * D)
        pk = int(np.argmax(np.abs(x0)))
        # the word with host samples 64, 65 was pulled at tick 2 * (first + 32 * D) (one word per D clocks);
        # x0[n] is the sample at tick n
        pull = 2 * (first + 32 * D)
        dut._log.info("interp x%d: impulse pulled at tick %d, at the DAC at tick %d (delay %d)", D, pull, pk, pk - pull)
        assert pull % (2 * D) == 0
        assert pk - pull == {1: 47, 2: 113, 3: 221}[log2d] or os.environ.get("CAL"), pk - pull


def test_tx_interp():
    # pull grid unphased (PH_n = 0) so pulls fall on multiples of 2D; the core's phasing is checked
    # end to end in test_dp_core.py
    tbutil.run("tx_interp", [DSP / "tx_interp.v", DSP / "hb_int.v", DSP / "hb_mac.v"], "test_resample",
               parameters={"PH_1": 0, "PH_2": 0, "PH_3": 0}, includes=[DSP])
