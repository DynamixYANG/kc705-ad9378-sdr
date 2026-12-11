"""End-to-end bench for kc705_dp_core over the PCIe stream ports.

Checks, with register access through AXI-Lite and packets through the XDMA AXI-ST ports:
  * identification registers, time set
  * ORx ramp capture: timed start, finite length, SOB/EOB, timestamps, sample values (2 and 1 channel)
  * Tx timed burst + digital loopback: the ORx samples at time t equal the Tx samples sent for t
  * DDR3 burst: upload over the Tx stream, triggered play + capture (loopback), readback as ORx packets
"""
import importlib.util
import os
import logging
import random

import cocotb
from cocotb.clock import Clock
from cocotb.triggers import RisingEdge, Timer
from cocotbext.axi import AxiBus, AxiLiteBus, AxiLiteMaster, AxiRam

import kc705model as m
from tbutil import AXIS, ETH, FPGA, RTL, StreamSink, StreamSource, run

_spec = importlib.util.spec_from_file_location("regmap", FPGA.parent / "tools/kc705ctl/kc705ctl/regmap.py")
RM = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(RM)


def A(name):
    return RM.REGS[name][0]


def ramp_sample(t):
    return ((~t & 0xFFFF) << 16) | (t & 0xFFFF)


def word_samples(w, nch):
    """128-bit word -> list of (sample index within word, channel, 32-bit sample)."""
    return [(w >> (32 * k)) & 0xFFFFFFFF for k in range(4)]


class TB:
    def __init__(self, dut):
        self.dut = dut
        cocotb.start_soon(Clock(dut.pkt_clk, 4.0, unit="ns").start())
        cocotb.start_soon(Clock(dut.dev_clk, 4068, unit="ps").start())
        cocotb.start_soon(Clock(dut.eth_clk, 6.4, unit="ns").start())
        cocotb.start_soon(Clock(dut.pcie_clk, 3900, unit="ps").start())
        cocotb.start_soon(Clock(dut.ui_clk, 5.0, unit="ns").start())
        self.axil = AxiLiteMaster(AxiLiteBus.from_prefix(dut, "s_axil"), dut.pkt_clk, dut.pkt_rst)
        self.ram = AxiRam(AxiBus.from_prefix(dut, "m_axi"), dut.ui_clk, dut.ui_rst, size=2 ** 20)
        for o in (self.axil.write_if, self.axil.read_if, self.ram.write_if, self.ram.read_if):
            o.log.setLevel(logging.WARNING)
        dut.m_axil_awready.value = 0
        dut.m_axil_wready.value = 0
        dut.m_axil_bvalid.value = 0
        dut.m_axil_arready.value = 0
        dut.m_axil_rvalid.value = 0
        dut.xgmii_rxd.value = 0x0707070707070707
        dut.xgmii_rxc.value = 0xFF
        dut.sfp_up.value = 0
        dut.pcie_up.value = 1
        for k in range(4):
            getattr(dut, f"adc_data_{k}").value = 0
        dut.dna.value = 0x1_0203_0405_0607
        dut.pps_ext.value = 0
        dut.jesd_tx_sync.value = 1
        dut.jesd_orx_sync.value = 1
        dut.panel_btn.value = 0
        dut.calib_done.value = 1
        self.h2c = StreamSource(dut, dut.pcie_clk, "s_h2c")
        self.c2h = None
        self.seq = 0

    async def reset(self):
        d = self.dut
        for r in ("pkt_rst", "dev_rst", "eth_rst", "pcie_rst", "ui_rst"):
            getattr(d, r).value = 1
        await Timer(200, "ns")
        for r in ("pkt_rst", "dev_rst", "eth_rst", "pcie_rst", "ui_rst"):
            getattr(d, r).value = 0
        await Timer(200, "ns")
        self.c2h = StreamSink(d, d.pcie_clk, "m_c2h", ready_prob=0.8)

    async def rd(self, name):
        return await self.axil.read_dword(A(name))

    async def wr(self, name, v):
        await self.axil.write_dword(A(name), v & 0xFFFFFFFF)

    async def wr64(self, base, v):
        await self.wr(base + "_HI", v >> 32)
        await self.wr(base + "_LO", v)

    async def now(self):
        lo = await self.rd("TIME.NOW_LO")
        hi = await self.rd("TIME.NOW_HI")
        return (hi << 32) | lo

    async def packets(self, n, timeout_us=400):
        for _ in range(int(timeout_us * 250)):
            if len(self.c2h.packets) >= n:
                break
            await RisingEdge(self.dut.pkt_clk)
        assert len(self.c2h.packets) >= n, f"got {len(self.c2h.packets)} packets, want {n}"
        out = [self.c2h.packets.pop(0) for _ in range(n)]
        return [(m.parse_header(m.words_to_bytes(p[:2])), p[2:]) for p in out]

    async def setup_pcie(self):
        await self.wr("XPORT.SEL", 1)
        for _ in range(50):
            await RisingEdge(self.dut.pkt_clk)
        st = await self.rd("XPORT.STATUS")
        assert (st >> 4) & 3 == 1 and st & 1, hex(st)

    def send_tx(self, words, ts=None, sob=1, eob=1):
        hdr = m.make_header(m.T_TX, self.seq, 16 * len(words), ts=ts or 0, sob=sob, eob=eob,
                            has_time=int(ts is not None))
        self.seq += 1
        self.h2c.send(m.bytes_to_words(hdr) + list(words))


def check_stream(pkts, t0, nsamp, nch, sample_fn):
    """Concatenate a capture's packets and compare samples with sample_fn(t, ch)."""
    assert pkts[0][0]["sob"] == 1 and pkts[-1][0]["eob"] == 1
    assert all(h["discont"] == 0 for h, _ in pkts)
    assert pkts[0][0]["ts"] == t0, (pkts[0][0]["ts"], t0)
    words = []
    for i, (h, w) in enumerate(pkts):
        assert h["type"] == m.T_ORX and h["seq"] == i and h["length"] == 16 * len(w)
        assert h["ts"] == t0 + len(words) * 4 // nch, (i, h["ts"], t0 + len(words) * 4 // nch)
        words += w
    assert len(words) * 4 // nch == nsamp, (len(words), nsamp)
    bad = []
    for k, w in enumerate(words):
        for j in range(4):
            dt, ch = (j // 2, j % 2) if nch == 2 else (j, None)
            t = t0 + k * (4 // nch) + dt
            s = (w >> (32 * j)) & 0xFFFFFFFF
            e = sample_fn(t, ch)
            if s != e and len(bad) < 8:
                bad.append((k, j, t, hex(s), hex(e)))
    assert not bad, bad


@cocotb.test()
async def test_ident_and_time(dut):
    tb = TB(dut)
    await tb.reset()
    assert await tb.rd("SYS.DEVICE_ID") == RM.CONST["DEVICE_ID"]
    assert await tb.rd("SYS.BLOCK_ID") == RM.REGS["SYS.BLOCK_ID"][2]
    assert await tb.rd("SYS.DNA_LO") == 0x04050607
    await tb.wr64("TIME.SET", 0x1_0000_0000)
    await tb.wr("TIME.CTRL", 1)
    await Timer(200, "ns")
    t = await tb.now()
    assert 0x1_0000_0000 < t < 0x1_0000_0000 + 1000, hex(t)


@cocotb.test()
async def test_orx_ramp(dut):
    tb = TB(dut)
    await tb.reset()
    await tb.setup_pcie()
    await tb.wr("ORX.SRC", 1)
    await tb.wr("ORX.PKT_BYTES", 512)
    for nch, mask, nsamp in ((2, 3, 1000), (1, 2, 1200)):
        await tb.wr("ORX.CHAN_MASK", mask)
        await tb.wr64("ORX.NUM_SAMPS", nsamp)
        start = ((await tb.now()) + 4000) & ~3
        await tb.wr64("ORX.START_TIME", start)
        await tb.wr("ORX.CTRL", 0b101)                # enable | timed
        nwords = nsamp * nch // 4
        pkts = await tb.packets((nwords + 31) // 32)
        dut._log.info("ramp nch=%d start=%d first ts=%d", nch, start, pkts[0][0]["ts"])
        check_stream(pkts, start, nsamp, nch, lambda t, ch: ramp_sample(t))
        assert (await tb.rd("ORX.STATUS")) & 2          # DONE
        await tb.wr("ORX.CTRL", 0)
        await Timer(500, "ns")
        assert not tb.c2h.packets


@cocotb.test()
async def test_orx_overflow_indicators(dut):
    """Continuous ORx stream with the host (C2H sink) stalled: whole packets are dropped and every
    indicator says so: STATUS.OVF, OVERFLOWS, LOST_SAMPS, FIFO_HWM / C2H_HWM / C2H_LEVEL, and in-band
    seq gaps + DISCONT once the host reads again."""
    tb = TB(dut)
    await tb.reset()
    await tb.setup_pcie()
    pkt_bytes = 4096
    await tb.wr("ORX.SRC", 1)
    await tb.wr("ORX.CHAN_MASK", 1)
    await tb.wr("ORX.PKT_BYTES", pkt_bytes)
    await tb.wr64("ORX.NUM_SAMPS", 0)
    assert not (await tb.rd("ORX.STATUS")) & 4
    tb.c2h.ready_prob = 0.0                                  # host stalled
    await tb.wr("ORX.CTRL", 1)
    for _ in range(100000):                                 # 8 B/clock (1 channel): > 512 + 64 KB
        await RisingEdge(dut.dev_clk)
    st = await tb.rd("ORX.STATUS")
    ovf = await tb.rd("ORX.OVERFLOWS")
    lost = await tb.rd("ORX.LOST_SAMPS")
    hwm = await tb.rd("ORX.FIFO_HWM")
    c2h = await tb.rd("XPORT.C2H_LEVEL")
    c2h_hwm = await tb.rd("XPORT.C2H_HWM")
    dut._log.info("stalled: STATUS 0x%x OVERFLOWS %d LOST_SAMPS %d FIFO_HWM %d C2H_LEVEL %d C2H_HWM %d",
                  st, ovf, lost, hwm, c2h, c2h_hwm)
    assert st & 4 and ovf > 0
    # every dropped packet loses a whole slot: PKT_BYTES / 16 words x 4 samples (1 channel); the counters are
    # read a few clocks apart while drops continue, so allow one packet of slack
    assert abs(lost - ovf * pkt_bytes // 4) <= pkt_bytes // 4, (lost, ovf)
    assert hwm > 512 * 1024 - 3 * pkt_bytes, hwm               # payload FIFO (512 KB) filled
    assert c2h > 60 * 1024 and c2h_hwm >= c2h, (c2h, c2h_hwm)  # C2H FIFO (64 KB) full
    # clears
    await tb.wr("ORX.OVERFLOWS", 0)
    await tb.wr("ORX.LOST_SAMPS", 0)
    await tb.wr("ORX.FIFO_HWM", 0)
    await tb.wr("XPORT.C2H_HWM", 0)
    assert await tb.rd("ORX.LOST_SAMPS") < 3 * pkt_bytes // 4
    # host reads again: the stream resumes with a seq gap and DISCONT
    tb.c2h.ready_prob = 1.0
    # what was queued (512 KB + 64 KB = about 144 packets of 4 KB) comes first, then the gap
    pkts = await tb.packets(200, timeout_us=4000)
    seqs = [h["seq"] for h, _ in pkts]
    gaps = [(a, b) for a, b in zip(seqs, seqs[1:]) if b != a + 1]
    assert gaps, seqs[:40]
    for a, b in gaps:
        h = next(h for h, _ in pkts if h["seq"] == b)
        assert h["discont"] == 1, (a, b)
    await tb.wr("ORX.CTRL", 0)
    for _ in range(2000):
        await RisingEdge(dut.dev_clk)
    await tb.wr("ORX.OVERFLOWS", 0)
    assert not (await tb.rd("ORX.STATUS")) & 4
    lvl = await tb.rd("ORX.FIFO_LEVEL")
    await tb.wr("ORX.FIFO_HWM", 0)
    assert await tb.rd("ORX.FIFO_HWM") <= max(lvl, 16), lvl
    tb.c2h.packets.clear()
    await tb.wr("ORX.SRC", 0)


@cocotb.test()
async def test_orx_decim_full_rate(dut):
    """ORX.DECIM /2 and /4 with 64 KB packets (PKT_BYTES = 65504, the PCIe default) and a host that keeps up:
    every packet arrives, no overflow. (With a 128 KB payload FIFO only one such packet fit, and the next
    slot was dropped whenever the framer had not yet started reading the previous one: half rate.)"""
    tb = TB(dut)
    await tb.reset()
    await tb.setup_pcie()
    assert await tb.rd("ORX.PKT_BYTES") == 65504
    await tb.wr("ORX.SRC", 1)
    await tb.wr("ORX.CHAN_MASK", 1)
    await tb.wr64("ORX.NUM_SAMPS", 0)
    for log2 in (1, 2):
        await tb.wr("ORX.DECIM", log2)
        await tb.wr("ORX.OVERFLOWS", 0)
        await tb.wr("ORX.CTRL", 1)
        pkts = await tb.packets(3, timeout_us=4000)
        seqs = [h["seq"] for h, _ in pkts]
        ovf = await tb.rd("ORX.OVERFLOWS")
        dut._log.info("decim /%d: seqs %s, discont %s, OVERFLOWS %d", 1 << log2, seqs,
                      [h["discont"] for h, _ in pkts], ovf)
        assert seqs == [seqs[0], seqs[0] + 1, seqs[0] + 2] and not any(h["discont"] for h, _ in pkts[1:])
        assert all(h["length"] == 65504 for h, _ in pkts)
        assert ovf == 0
        await tb.wr("ORX.CTRL", 0)
        for _ in range(3000):
            await RisingEdge(dut.dev_clk)
        tb.c2h.packets.clear()
    await tb.wr("ORX.DECIM", 0)
    await tb.wr("ORX.SRC", 0)


PANEL_HZ = 25000   # panel "second" = 25000 pkt clocks (100 us)


async def panel_windows(dut, n):
    """Per-"second" (tx_rate, orx_rate) of the front panel for the next n windows."""
    out = []
    while len(out) < n:
        await RisingEdge(dut.pkt_clk)
        if int(dut.u_panel.sec_tick.value):
            await RisingEdge(dut.pkt_clk)
            await RisingEdge(dut.pkt_clk)
            out.append((int(dut.u_panel.tx_rate.value), int(dut.u_panel.orx_rate.value)))
    return out


@cocotb.test()
async def test_front_panel(dut):
    """PANEL: ORx rate of a full-rate 2-channel stream, Tx bytes of one burst, LEDs, error latch and clear."""
    tb = TB(dut)
    await tb.reset()
    await tb.setup_pcie()
    assert await tb.rd("PANEL.BLOCK_ID") == 0x504E0001
    await tb.wr("ORX.SRC", 1)
    await tb.wr("ORX.PKT_BYTES", 4096)
    await tb.wr64("ORX.NUM_SAMPS", 0)
    await tb.wr("ORX.CTRL", 1)
    w = await panel_windows(dut, 3)
    # 100 us of 245.76 MHz device clock, one 16-byte word per clock (2 channels, no decimation)
    exp = round(100e-6 * 245.76e6) * 16
    assert abs(w[-1][1] - exp) <= exp // 500, (w, exp)   # window edges follow a CDC snapshot: a few clocks of jitter
    assert await tb.rd("PANEL.ORX_RATE") == w[-1][1]
    leds = await tb.rd("PANEL.LEDS")
    assert leds & 0b0001_0111 == 0b0001_0111, f"PCIe, Tx/ORx JESD, ORx data: {leds:08b}"
    await tb.wr("ORX.CTRL", 0)
    tb.c2h.packets.clear()

    # Tx: one untimed burst of 64 words, counted at 16 bytes each (no interpolation)
    await tb.wr("TX.CTRL", 1)
    rng = random.Random(3)
    tb.send_tx([rng.getrandbits(128) | 1 for _ in range(64)])
    w = await panel_windows(dut, 3)
    assert sum(t for t, _ in w) == 64 * 16, w
    await tb.wr("TX.CTRL", 0)

    # errors: ORx JESD loses sync -> ORJ latched, LED 2 off, LED 6 blinking; cleared by a write
    assert await tb.rd("PANEL.ERRORS") == 0
    dut.jesd_orx_sync.value = 0
    for _ in range(20):
        await RisingEdge(dut.pkt_clk)
    assert await tb.rd("PANEL.ERRORS") == 0b10
    assert (await tb.rd("PANEL.LEDS")) & 0b100 == 0
    await tb.wr("PANEL.ERRORS", 0)
    assert await tb.rd("PANEL.ERRORS") == 0
    dut.jesd_orx_sync.value = 1
    await tb.wr("PANEL.CTRL", 3)
    assert dut.panel_led_fw.value == 1 and dut.panel_lcd_fw.value == 1
    await tb.wr("PANEL.CTRL", 0)


@cocotb.test()
async def test_tx_loopback(dut):
    tb = TB(dut)
    await tb.reset()
    await tb.setup_pcie()
    await tb.wr("ORX.SRC", 2)
    await tb.wr("ORX.PKT_BYTES", 1024)
    await tb.wr("TX.CTRL", 1)
    rng = random.Random(5)
    T = ((await tb.now()) + 6000) & ~3
    # Tx: 3 packets of 64 words (2 ch) = 384 samples per channel, starting at T
    words = [rng.getrandbits(128) for _ in range(192)]
    for i in range(3):
        tb.send_tx(words[64 * i:64 * (i + 1)], ts=T if i == 0 else None, sob=int(i == 0), eob=int(i == 2))
    # ORx: loopback from T - 8 for 400 samples: zeros before T, then the Tx samples
    await tb.wr64("ORX.NUM_SAMPS", 400)
    await tb.wr64("ORX.START_TIME", T - 8)
    await tb.wr("ORX.CTRL", 0b101)

    def tx_sample(t, ch):
        k = t - T
        if k < 0 or k >= 384:
            return 0
        return (words[k // 2] >> (32 * (2 * (k % 2) + ch))) & 0xFFFFFFFF
    pkts = await tb.packets(4)
    check_stream(pkts, T - 8, 400, 2, tx_sample)
    await Timer(500, "ns")
    assert await tb.rd("TX.EOB_ACKS") == 1
    assert await tb.rd("TX.UNDERFLOWS") == 0 and await tb.rd("TX.LATE") == 0
    assert await tb.rd("TX.LAST_SEQ") == 2


@cocotb.test()
async def test_burst_play_capture_readback(dut):
    tb = TB(dut)
    await tb.reset()
    await tb.setup_pcie()
    rng = random.Random(9)
    wave = [rng.getrandbits(128) for _ in range(256)]          # 4 KB, 512 samples per channel
    await tb.wr("BURST.TX_BASE", 0)
    await tb.wr("BURST.CTRL", 1 << 2)                          # LOAD
    await Timer(100, "ns")
    for i in range(4):
        tb.send_tx(wave[64 * i:64 * (i + 1)], sob=int(i == 0), eob=int(i == 3))
    for _ in range(200):
        if await tb.rd("TX.LAST_SEQ") == 3 and tb.h2c.idle():
            break
        await Timer(200, "ns")
    await tb.wr("BURST.CTRL", 1 << 3)                          # LOAD_DONE
    for _ in range(200):
        if not (await tb.rd("BURST.STATUS")) & 0x10:
            break
        await Timer(200, "ns")
    assert await tb.rd("BURST.LOADED_BYTES") == 4096
    got = m.bytes_to_words(tb.ram.read(0, 4096))
    bad = [i for i in range(256) if got[i] != wave[i]]
    assert not bad, (len(bad), bad[:10], [hex(got[i]) for i in bad[:4]], await tb.rd('TX.FIFO_LEVEL'), await tb.rd('BURST.STATUS'))
    # play x2 and capture 1.5x through the digital loopback, triggered at T
    await tb.wr("ORX.SRC", 2)
    await tb.wr("BURST.TX_LEN", 4096)
    await tb.wr("BURST.TX_REPEAT", 2)
    await tb.wr("BURST.ORX_BASE", 0x40000)
    await tb.wr("BURST.ORX_LEN", 6144)
    await tb.wr("BURST.MODE", 0b011)
    T = ((await tb.now()) + 8000) & ~3
    await tb.wr64("BURST.TRIG_TIME", T)
    await tb.wr("BURST.CTRL", 1)                               # ARM
    for _ in range(400):
        if (await tb.rd("BURST.STATUS")) & 4:
            break
        await Timer(200, "ns")
    st = await tb.rd("BURST.STATUS")
    assert st & 4 and not st & 8, hex(st)
    cap = m.bytes_to_words(tb.ram.read(0x40000, 6144))
    assert cap == (wave + wave)[:384], [i for i, (a, b) in enumerate(zip(cap, wave + wave)) if a != b][:8]
    # readback through the ORx stream: timestamps from the capture start
    await tb.wr("ORX.PKT_BYTES", 2048)
    await tb.wr("BURST.CTRL", 1 << 4)                          # READBACK
    pkts = await tb.packets(3)
    check_stream(pkts, T, 768, 2, lambda t, ch: (((wave + wave)[(t - T) // 2]) >> (32 * (2 * ((t - T) % 2) + ch)))
                 & 0xFFFFFFFF)
    assert await tb.rd("BURST.ERR_COUNT") == 0


@cocotb.test()
async def test_burst_readback_backpressure(dut):
    """DDR3 readback larger than the ORx FIFO while the host stalls, then reads slowly: the readback waits on
    the packetizer's room signal (registered, one clock late) and nothing is lost, duplicated or reordered."""
    tb = TB(dut)
    await tb.reset()
    await tb.setup_pcie()
    tb.c2h.ready_prob = 0.0                                     # host stalled: the ORx FIFO fills
    nbytes = 640 * 1024                                         # > 512 KB ORx FIFO
    rng = random.Random(21)
    data = bytes(rng.getrandbits(8) for _ in range(nbytes))
    tb.ram.write(0x40000, data)
    await tb.wr("BURST.ORX_BASE", 0x40000)
    await tb.wr("BURST.ORX_LEN", nbytes)
    await tb.wr("ORX.FIFO_HWM", 0)
    await tb.wr("BURST.CTRL", 1 << 4)                          # READBACK
    prev = -1
    for _ in range(400):                                       # fill until the level stops rising
        await Timer(2, "us")
        lvl = await tb.rd("ORX.FIFO_LEVEL")
        if lvl == prev:
            break
        prev = lvl
    assert lvl > 128 * 1024, lvl
    await Timer(20, "us")                                      # readback held off by room for a while
    assert await tb.rd("ORX.FIFO_LEVEL") == lvl, "readback should be waiting on room"
    tb.c2h.ready_prob = 0.5
    npk = -(-nbytes // 65504)
    pkts = await tb.packets(npk, timeout_us=4000)
    seqs = [h["seq"] for h, _ in pkts]
    assert seqs == list(range(seqs[0], seqs[0] + npk)), seqs
    assert not any(h["discont"] for h, _ in pkts) and pkts[-1][0]["eob"]
    got = [w for _, p in pkts for w in p][: nbytes // 16]
    want = m.bytes_to_words(data)
    bad = [i for i, (a, b) in enumerate(zip(got, want)) if a != b]
    assert len(got) == len(want) and not bad, (len(got), len(want), bad[:8])
    assert await tb.rd("ORX.OVERFLOWS") == 0 and await tb.rd("BURST.ERR_COUNT") == 0


@cocotb.test()
async def test_resample_loopback(dut):
    """Streamed Tx through TX.INTERP x2/x4/x8 (1 and 2 Tx channels) and the digital loopback: a Tx impulse
    sent for time T reaches the DAC at T + 1 (the interpolators' delays are odd), seen through the
    undecimated ORx path (exact stamps). Then x2 with ORX.DECIM /2: also stamped T + 1."""
    tb = TB(dut)
    await tb.reset()
    await tb.setup_pcie()
    await tb.wr("ORX.SRC", 2)
    await tb.wr("ORX.PKT_BYTES", 512)
    await tb.wr("ORX.CHAN_MASK", 1)
    await tb.wr("TX.CTRL", 1)
    for log2, txmask, olog2 in ((1, 1, 0), (2, 1, 0), (3, 1, 0), (1, 3, 0), (2, 3, 0), (3, 3, 0), (1, 1, 1)):
        D = 1 << log2
        Do = 1 << olog2
        await tb.wr("TX.CHAN_MASK", txmask)
        await tb.wr("TX.INTERP", log2)
        await tb.wr("ORX.DECIM", olog2)
        assert await tb.rd("TX.INTERP") == log2 and await tb.rd("ORX.DECIM") == olog2
        T = ((await tb.now()) + 8000) & ~63
        words = [30000] + [0] * 63                  # host sample 0 of Tx ch0 = impulse, rest zero
        tb.send_tx(words, ts=T)
        nsamp = 512
        await tb.wr64("ORX.NUM_SAMPS", nsamp)
        await tb.wr64("ORX.START_TIME", T - 200)
        await tb.wr("ORX.CTRL", 0b101)
        pkts = await tb.packets(nsamp * 4 // 512)
        samples = []
        for h, ws in pkts:
            assert h["chan_mask"] == 1
            for k, w in enumerate(ws):
                for j in range(4):
                    v = (w >> (32 * j)) & 0xFFFF
                    samples.append((h["ts"] + (4 * k + j) * Do, v - 0x10000 if v & 0x8000 else v))
        ts = [t for t, _ in samples]
        assert all(b - a == Do for a, b in zip(ts, ts[1:]))
        assert len(samples) == nsamp
        pk = max(samples, key=lambda p: abs(p[1]))
        dut._log.info("loopback x%d mask %d /%d: impulse sent for %d, peak %d stamped %d (T%+d)", D, txmask, Do,
                      T, pk[1], pk[0], pk[0] - T)
        assert pk[0] - T == 1, (log2, txmask, olog2, pk, T)
        assert pk[1] > 10000
        await tb.wr("ORX.CTRL", 0)
        for _ in range(200):
            await RisingEdge(dut.dev_clk)
    await tb.wr("TX.INTERP", 0)
    await tb.wr("ORX.DECIM", 0)
    await tb.wr("TX.CHAN_MASK", 3)


@cocotb.test()
async def test_burst_align(dut):
    """Burst play + capture through the digital loopback, as the bring-up align test: 1 Tx and 1 ORx slot,
    immediate trigger, a triangular marker centred on host sample 64. Same rate x1/x2/x4/x8 at 3 arm phases:
    the marker centroid comes back at capture index 64. Mixed rates (Tx x1 with ORx /2../8, Tx x2..x8 with
    ORx x1) check each side's timestamps on its own. All to within 1 device tick."""
    tb = TB(dut)
    await tb.reset()
    await tb.setup_pcie()
    nw = 512
    wave = [0] * nw
    for t in range(57, 72):
        a = 16000 - 2000 * abs(t - 64)
        wave[t] = ((-a & 0xFFFF) << 16) | (a & 0xFFFF)
    tb.ram.write(0x10000, b"".join(x.to_bytes(4, "little") for x in wave))
    await tb.wr("TX.CHAN_MASK", 1)
    await tb.wr("ORX.CHAN_MASK", 1)
    await tb.wr("ORX.SRC", 2)
    res = {}
    combos = [(a, a, ph) for a in (0, 1, 2, 3) for ph in range(3)]
    combos += [(0, 1, 0), (0, 2, 0), (0, 3, 0), (1, 0, 0), (2, 0, 0), (3, 0, 0)]
    for log2, olog2, ph in combos:
        D, Do = 1 << log2, 1 << olog2
        await tb.wr("TX.INTERP", log2)
        await tb.wr("ORX.DECIM", olog2)
        await tb.wr("BURST.CTRL", 2)                     # abort
        await tb.wr("BURST.CTRL", 0)
        await tb.wr("BURST.TX_BASE", 0x10000)
        await tb.wr("BURST.TX_LEN", nw * 4)
        await tb.wr("BURST.TX_REPEAT", 1)
        await tb.wr("BURST.ORX_BASE", 0x40000)
        ol = max(1024, 1024 * D // Do)
        await tb.wr("BURST.ORX_LEN", ol)
        await tb.wr("BURST.MODE", 0b111)                 # play + capture, immediate
        for _ in range(ph * 3 + log2):
            await RisingEdge(dut.dev_clk)
        await tb.wr("BURST.CTRL", 1)
        await tb.wr("BURST.CTRL", 0)
        for _ in range(400):
            if (await tb.rd("BURST.STATUS")) & 4:
                break
            await Timer(200, "ns")
        assert (await tb.rd("BURST.STATUS")) & 4
        cap = tb.ram.read(0x40000, ol)
        iv = []
        for k in range(ol // 4):
            v = int.from_bytes(cap[4 * k:4 * k + 2], "little")
            iv.append(v - 0x10000 if v & 0x8000 else v)
        pw = [x * x for x in iv]
        c = sum(k * p for k, p in enumerate(pw)) / sum(pw)
        # marker time from the capture's own stamps vs. its DAC time (first played sample + 64 samples)
        t0, s0 = int(dut.u_burst.cap_t0.value), int(dut.u_burst.cap_time.value)
        off = s0 + c * Do - (t0 + 64 * D)
        dut._log.info("align Tx x%d ORx /%d phase %d: centroid %.3f, offset %.2f ticks", D, Do, ph, c, off)
        if log2 == olog2:
            assert s0 == t0, (s0, t0)                    # capture starts on the first played sample
        res[(log2, olog2, ph)] = off
    await tb.wr("TX.INTERP", 0)
    await tb.wr("ORX.DECIM", 0)
    await tb.wr("ORX.SRC", 0)
    await tb.wr("TX.CHAN_MASK", 3)
    bad = {k: v for k, v in res.items() if abs(v) > 1.0}
    assert not bad, bad


def test_dp_core():
    E, X = ETH, AXIS
    eth = ["eth_mac_10g_fifo", "eth_mac_10g", "axis_xgmii_rx_64", "axis_xgmii_tx_64", "lfsr", "eth_axis_rx",
           "eth_axis_tx", "udp_complete_64", "udp_64", "udp_ip_rx_64", "udp_ip_tx_64", "ip_complete_64", "ip_64",
           "ip_eth_rx_64", "ip_eth_tx_64", "ip_arb_mux", "arp", "arp_cache", "arp_eth_rx", "arp_eth_tx",
           "eth_arb_mux", "udp_checksum_gen_64"]
    axis = ["axis_async_fifo", "axis_async_fifo_adapter", "axis_adapter", "axis_fifo", "axis_register", "arbiter",
            "priority_encoder", "axis_arb_mux", "sync_reset"]
    rtl = ["kc705_dp_core.v", "regs/kc705_regs.v", "common/cdc.v", "dp/orx_packetizer.v", "dp/tx_engine.v",
           "dp/sc12_pack.v", "dp/sc12_unpack.v", "dp/timekeeper.v", "dp/tdd_ctrl.v", "dp/credit_gen.v",
           "dp/transport_mux.v", "dp/iq_chan.v", "burst/burst_engine.v", "burst/burst_dma.v",
           "xport/udp_xport.v", "xport/udp_ctrl.v",
           "dsp/hb_mac.v", "dsp/hb_dec.v", "dsp/hb_int.v", "dsp/orx_decim.v", "dsp/tx_interp.v",
           "panel/status_panel.v", "panel/lcd_hd44780.v"]
    run("kc705_dp_core", [RTL / f for f in rtl] + [E / f"{n}.v" for n in eth] + [X / f"{n}.v" for n in axis],
        "test_dp_core", parameters={"DDR_AW": 20, "CREDIT_KEEPALIVE": 2500, "PANEL_CLK_HZ": PANEL_HZ,
                                    # 2 ORx slots to exercise the generic packer; the AD9378-2 image uses
                                    # the default CAPS (1 ORx stream), covered by test_kc705_regs
                                    "CAPS": 0x0000225F,
                                    **({"ORX_FIFO_WORDS": int(os.environ["ORX_FIFO_WORDS"])}
                                       if os.environ.get("ORX_FIFO_WORDS") else {})},
        includes=[RTL / "common", RTL / "dsp"])


if __name__ == "__main__":
    test_dp_core()
