"""Tx engine: payload integrity (sc16/sc12), exact timed start, late drop, underflow, EOB, seq errors, load mode."""
import random

import cocotb
from cocotb.clock import Clock
from cocotb.triggers import RisingEdge, ClockCycles

import kc705model as m
import tbutil
from tbutil import StreamSource


class Env:
    def __init__(self, dut):
        self.dut = dut
        self.t = 0
        self.out = []            # (time, word) of every non-zero word handed to the DAC
        self.counts = dict(underflow=0, late=0, eob=0, seqerr=0, bad=0, consumed=0)
        self.dac_ready_pattern = None

    async def clock_and_time(self):
        d = self.dut
        while True:
            d.time_now.value = self.t
            await RisingEdge(d.clk)
            # sample DAC side at this edge
            if not (d.m_axis_tdata.value.is_resolvable and d.m_axis_tready.value.is_resolvable):
                self.t += 2
                continue
            if int(d.m_axis_tready.value) and int(d.m_axis_tvalid.value):
                w = int(d.m_axis_tdata.value)
                if w:
                    self.out.append((self.t, w))
            if not d.underflow_pulse.value.is_resolvable:
                self.t += 2
                continue
            self.counts["underflow"] += int(d.underflow_pulse.value)
            self.counts["late"] += int(d.late_pulse.value)
            self.counts["eob"] += int(d.eob_pulse.value)
            self.counts["consumed"] += int(d.consumed_pulse.value)
            self.t += 2

    async def pkt_counters(self):
        d = self.dut
        while True:
            await RisingEdge(d.pkt_clk)
            if d.seqerr_pulse.value.is_resolvable:
                self.counts["seqerr"] += int(d.seqerr_pulse.value)
                self.counts["bad"] += int(d.badpkt_pulse.value)

    async def dac(self, two_ch=True):
        d = self.dut
        ph = 0
        while True:
            d.m_axis_tready.value = 1 if (two_ch or ph == 0) else 0
            ph ^= 1
            await RisingEdge(d.clk)


async def setup(dut, sc12=False, two_ch=True):
    cocotb.start_soon(Clock(dut.clk, 4, unit="ns").start())
    cocotb.start_soon(Clock(dut.pkt_clk, 3.9, unit="ns").start())
    dut.pkt_rst.value = 0
    dut.rst.value = 1
    dut.enable.value = 0
    dut.fmt_sc12.value = 1 if sc12 else 0
    dut.load_mode.value = 0
    dut.m_load_tready.value = 1
    dut.s_axis_tvalid.value = 0
    dut.m_axis_tready.value = 0
    env = Env(dut)
    cocotb.start_soon(env.clock_and_time())
    cocotb.start_soon(env.dac(two_ch))
    cocotb.start_soon(env.pkt_counters())
    await ClockCycles(dut.clk, 5)
    dut.rst.value = 0
    dut.enable.value = 1
    await ClockCycles(dut.clk, 10)
    src = StreamSource(dut, dut.pkt_clk, "s_axis", valid_prob=1.0)
    return env, src


def burst_packets(seq0, ts, nwords_list, sc12=False, timed=True, rng=None, tbase=0):
    """Build a burst of packets; returns (packets, expected sc16 words in order)."""
    rng = rng or random.Random(3)
    pkts, exp = [], []
    seq = seq0
    for i, n in enumerate(nwords_list):
        words16 = [rng.getrandbits(128) | 1 for _ in range(n)]
        if sc12:
            # host sends sc12; DAC gets sc16 with zeroed low nibbles
            pay = m.sc16_to_sc12_words(words16)
            exp += m.sc12_to_sc16_words(pay)
        else:
            pay = words16
            exp += words16
        hdr = m.make_header(m.T_TX, seq, 16 * len(pay), ts=ts, fmt=1 if sc12 else 0,
                            sob=int(i == 0), eob=int(i == len(nwords_list) - 1), has_time=int(timed and i == 0))
        pkts.append(m.bytes_to_words(hdr) + pay)
        seq += 1
    return pkts, exp


@cocotb.test()
async def timed_burst_exact(dut):
    env, src = await setup(dut)
    ts = 4000
    pkts, exp = burst_packets(0, ts, [64, 64, 32])
    for p in pkts:
        src.send(p)
    await ClockCycles(dut.clk, 2500)
    assert env.out[0][0] == ts, f"first sample at {env.out[0][0]}, wanted {ts}"
    assert [w for _, w in env.out] == exp
    # contiguous: one word per clock
    assert all(b[0] - a[0] == 2 for a, b in zip(env.out, env.out[1:]))
    assert env.counts["eob"] == 1 and env.counts["underflow"] == 0 and env.counts["late"] == 0
    assert int(dut.last_seq.value) == 2


@cocotb.test()
async def late_packet_dropped(dut):
    env, src = await setup(dut)
    pkts, _ = burst_packets(0, 2, [16])       # time already passed
    src.send(pkts[0])
    await ClockCycles(dut.clk, 200)
    assert env.counts["late"] == 1
    assert env.out == []
    # next timed burst still works
    pkts, exp = burst_packets(1, env.t + 600, [16])
    src.send(pkts[0])
    await ClockCycles(dut.clk, 600)
    assert [w for _, w in env.out] == exp


@cocotb.test()
async def underflow_counted(dut):
    env, src = await setup(dut)
    pkts, exp = burst_packets(0, 2000, [32, 32, 32])
    src.send(pkts[0])
    await ClockCycles(dut.clk, 1200)          # burst starts at t=2000 and runs dry after 32 words
    src.send(pkts[1])
    src.send(pkts[2])
    await ClockCycles(dut.clk, 400)
    # the restart is just-in-time, so it may starve again between packets; at least the first gap counts
    assert env.counts["underflow"] >= 1
    assert [w for _, w in env.out] == exp
    assert env.counts["eob"] == 1
    assert int(dut.in_burst.value) == 0


@cocotb.test()
async def underflow_counts_dry_spells_not_cycles(dut):
    """Each time the FIFO runs dry inside a burst counts once, however many DAC clocks the gap lasts."""
    env, src = await setup(dut)
    pkts, exp = burst_packets(0, 2000, [32, 32, 32, 32])
    src.send(pkts[0])
    for p in pkts[1:]:
        await ClockCycles(dut.clk, 1200)      # first wait covers the timed start; later ones are 1000+ dry clocks
        src.send(p)
    await ClockCycles(dut.clk, 400)
    assert [w for _, w in env.out] == exp
    assert env.counts["underflow"] == 3, env.counts
    assert env.counts["eob"] == 1


@cocotb.test()
async def sc12_untimed_two_bursts_seqerr(dut):
    env, src = await setup(dut, sc12=True)
    p1, e1 = burst_packets(0, 0, [12, 24], sc12=True, timed=False)
    p2, e2 = burst_packets(5, 0, [12], sc12=True, timed=False, rng=random.Random(9))   # seq jumps 2 -> 5
    for p in p1 + p2:
        src.send(p)
    await ClockCycles(dut.clk, 600)
    assert [w for _, w in env.out] == e1 + e2
    assert env.counts["eob"] == 2
    assert env.counts["seqerr"] == 1


@cocotb.test()
async def one_channel_rate_and_load_mode(dut):
    env, src = await setup(dut, two_ch=False)
    pkts, exp = burst_packets(0, 3000, [16], timed=True)
    src.send(pkts[0])
    await ClockCycles(dut.clk, 1600)
    assert [w for _, w in env.out] == exp
    assert env.out[0][0] in (3000, 3002)      # upack asks every other clock
    assert all(b[0] - a[0] == 4 for a, b in zip(env.out, env.out[1:]))
    # load mode: payload goes to m_load, nothing to the DAC
    dut.load_mode.value = 1
    got = []
    pkts, exp = burst_packets(1, 0, [8, 8], timed=False)
    for p in pkts:
        src.send(p)
    for _ in range(200):
        await RisingEdge(dut.clk)
        if int(dut.m_load_tvalid.value) and int(dut.m_load_tready.value):
            got.append(int(dut.m_load_tdata.value))
    assert got == exp
    assert len(env.out) == 16


@cocotb.test()
async def empty_eob_and_short_frame(dut):
    env, src = await setup(dut)
    # burst of one packet without EOB, then an empty EOB packet closes it
    p1, e1 = burst_packets(0, 0, [8], timed=False)
    hdr = m.make_header(m.T_TX, 0, 128, sob=1, eob=0)
    src.send(m.bytes_to_words(hdr) + p1[0][2:])
    src.send(m.bytes_to_words(m.make_header(m.T_TX, 1, 0, eob=1)))
    await ClockCycles(dut.clk, 200)
    assert [w for _, w in env.out] == e1
    assert env.counts["eob"] == 1 and int(dut.in_burst.value) == 0
    # frame shorter than its length: zero padded, flagged, stream stays in step
    hdr = m.make_header(m.T_TX, 2, 64, sob=1, eob=1)
    src.send(m.bytes_to_words(hdr) + [11, 12])
    p3, e3 = burst_packets(3, 0, [4], timed=False)
    src.send(p3[0])
    await ClockCycles(dut.clk, 200)
    assert env.counts["bad"] == 1
    assert [w for _, w in env.out] == e1 + [11, 12] + e3


@cocotb.test()
async def long_burst_no_bubbles(dut):
    """1 word/clock for 40 packets: header handling must not starve the DAC."""
    env, src = await setup(dut)
    pkts, exp = burst_packets(0, 3000, [64] * 40)
    for p in pkts:
        src.send(p)
    await ClockCycles(dut.clk, 4500)
    assert env.counts["underflow"] == 0
    assert [w for _, w in env.out] == exp
    assert all(b[0] - a[0] == 2 for a, b in zip(env.out, env.out[1:]))


@cocotb.test()
async def bad_magic_dropped(dut):
    env, src = await setup(dut)
    hdr = bytearray(m.make_header(m.T_TX, 0, 64))
    hdr[3] = 0x12
    src.send(m.bytes_to_words(bytes(hdr)) + [5, 6, 7, 8])
    pkts, exp = burst_packets(1, 0, [4], timed=False)
    src.send(pkts[0])
    await ClockCycles(dut.clk, 200)
    assert env.counts["bad"] == 1
    assert [w for _, w in env.out] == exp


def test_tx_engine():
    tbutil.run("tx_engine",
               [tbutil.RTL / "dp/tx_engine.v", tbutil.RTL / "dp/sc12_unpack.v", tbutil.AXIS / "axis_fifo.v",
                tbutil.AXIS / "axis_async_fifo.v", tbutil.AXIS / "sync_reset.v"],
               "test_tx_engine", parameters={"FIFO_WORDS": 1024})
