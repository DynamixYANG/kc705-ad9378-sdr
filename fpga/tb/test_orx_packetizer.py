"""ORx packetizer: payload integrity, timestamps, seq, SOB/EOB, sc12, finite capture, overflow/DISCONT."""
import random

import cocotb
import pytest
from cocotb.clock import Clock
from cocotb.triggers import RisingEdge, ClockCycles

import kc705model as m
import tbutil
from tbutil import StreamSink


async def setup(dut, ready_prob=1.0):
    cocotb.start_soon(Clock(dut.clk, 4, unit="ns").start())             # 250 MHz-ish device clock
    cocotb.start_soon(Clock(dut.pkt_clk, 3.9, unit="ns").start())       # packet clock slightly faster
    dut.pkt_rst.value = 0
    for s in ("enable", "flush", "timed", "fmt_sc12", "s_valid"):
        getattr(dut, s).value = 0
    dut.start_time.value = 0
    dut.num_samps.value = 0
    dut.chan_mask.value = 3
    dut.pkt_bytes.value = 1024
    dut.tpw_log2.value = 0
    dut.time_now.value = 0
    dut.s_time.value = 0
    dut.s_data.value = 0
    dut.rst.value = 1
    dut.m_axis_tready.value = 0
    await ClockCycles(dut.clk, 5)
    dut.rst.value = 0
    sink = StreamSink(dut, dut.pkt_clk, "m_axis", ready_prob=ready_prob)
    return sink


async def drive_samples(dut, chans, t0=1000, gap_prob=0.0, rng=None):
    """Drives time_now (+2/cycle) and cpack-style words forever."""
    rng = rng or random.Random(5)
    t = t0
    phase = 0
    while True:
        dut.time_now.value = t
        dut.s_time.value = t
        valid = False
        if len(chans) == 2:
            valid = rng.random() >= gap_prob
            if valid:
                dut.s_data.value = m.orx_word(t, chans)
        else:
            valid = (phase == 0)
            if valid:
                dut.s_data.value = m.orx_word(t, chans)
            phase ^= 1
        dut.s_valid.value = 1 if valid else 0
        await RisingEdge(dut.clk)
        t += 2


def check_packets(pkts, chans, sc12, exp_len=None):
    import os
    if os.environ.get("DUMP"):
        for i, p in enumerate(pkts):
            h = m.parse_header(tbutil.packet_bytes(p))
            print("PKT", i, len(p), {x: h[x] for x in ("magic", "seq", "length", "ts", "sob", "eob", "discont")})
    tpw = 2 if len(chans) == 2 else 4
    last_seq = None
    for idx, p in enumerate(pkts):
        b = tbutil.packet_bytes(p)
        h = m.parse_header(b)
        assert h["magic"] == 0xC705 and h["version"] == 1
        assert h["type"] == m.T_ORX
        assert h["has_time"] == 1
        assert h["fmt"] == (1 if sc12 else 0)
        assert h["chan_mask"] == (3 if len(chans) == 2 else (1 << chans[0]))
        assert h["length"] == len(b) - 32, (h, len(b))
        if exp_len is not None and not h["eob"]:
            assert h["length"] == exp_len
        if last_seq is not None:
            assert h["seq"] > last_seq
            if h["seq"] != last_seq + 1:
                assert h["discont"] == 1
        last_seq = h["seq"]
        assert h["sob"] == (1 if idx == 0 else 0)
        pay = m.bytes_to_words(b[32:])
        nin = len(pay) * 4 // 3 if sc12 else len(pay)
        exp = [m.orx_word(h["ts"] + k * tpw, chans) for k in range(nin)]
        if sc12:
            exp = m.sc16_to_sc12_words(exp)
        assert pay == exp, f"packet {idx} payload mismatch (ts={h['ts']})"


@cocotb.test()
async def continuous_sc16_2ch(dut):
    sink = await setup(dut, ready_prob=0.9)
    cocotb.start_soon(drive_samples(dut, [0, 1], gap_prob=0.0))
    dut.enable.value = 1
    await ClockCycles(dut.clk, 3000)
    dut.enable.value = 0
    await ClockCycles(dut.clk, 2500)   # drain the backlog (sink is slower than the ADC)
    pkts = sink.packets
    assert len(pkts) > 20
    check_packets(pkts, [0, 1], False, exp_len=1024)
    assert m.parse_header(tbutil.packet_bytes(pkts[-1]))["eob"] == 1
    assert int(dut.running.value) == 0


@cocotb.test()
async def sc12_one_channel_finite(dut):
    sink = await setup(dut)
    cocotb.start_soon(drive_samples(dut, [1]))
    dut.chan_mask.value = 2
    dut.fmt_sc12.value = 1
    dut.pkt_bytes.value = 960            # 20 x 48 bytes
    dut.num_samps.value = 5000           # 1250 words -> 1252 (sc12 group), last packet short
    dut.enable.value = 1
    await ClockCycles(dut.clk, 4000)
    assert int(dut.done.value) == 1
    dut.enable.value = 0
    await ClockCycles(dut.clk, 50)
    pkts = sink.packets
    check_packets(pkts, [1], True, exp_len=960)
    total = sum(m.parse_header(tbutil.packet_bytes(p))["length"] for p in pkts)
    assert total == 1252 * 12
    assert m.parse_header(tbutil.packet_bytes(pkts[-1]))["eob"] == 1


@cocotb.test()
async def timed_start(dut):
    sink = await setup(dut)
    cocotb.start_soon(drive_samples(dut, [0, 1], t0=1000))
    dut.timed.value = 1
    dut.start_time.value = 1400
    dut.num_samps.value = 256
    dut.enable.value = 1
    await ClockCycles(dut.clk, 600)
    pkts = sink.packets
    h = m.parse_header(tbutil.packet_bytes(pkts[0]))
    assert h["ts"] == 1400, h
    check_packets(pkts, [0, 1], False)


@cocotb.test()
async def overflow_discont(dut):
    sink = await setup(dut, ready_prob=0.3)   # host too slow: FIFO must overflow
    cocotb.start_soon(drive_samples(dut, [0, 1]))
    dut.pkt_bytes.value = 4096
    ovf = 0
    dut.enable.value = 1
    for _ in range(20000):
        await RisingEdge(dut.clk)
        ovf += int(dut.ovf_pulse.value)
    dut.enable.value = 0
    sink.ready_prob = 1.0
    await ClockCycles(dut.clk, 3000)
    pkts = sink.packets
    assert ovf > 0
    check_packets(pkts, [0, 1], False, exp_len=4096)
    hs = [m.parse_header(tbutil.packet_bytes(p)) for p in pkts]
    seqs = [h["seq"] for h in hs]
    gaps = sum(b - a - 1 for a, b in zip(seqs, seqs[1:]))
    # a dropped final slot is reported as a zero-length EOB packet carrying that slot's seq
    if hs[-1]["length"] == 0 and hs[-1]["discont"]:
        gaps += 1
    assert gaps == ovf, (gaps, ovf)
    assert hs[-1]["eob"] == 1


def test_orx_packetizer():
    tbutil.run("orx_packetizer",
               [tbutil.RTL / "dp/orx_packetizer.v", tbutil.RTL / "dp/sc12_pack.v", tbutil.AXIS / "axis_async_fifo.v", tbutil.AXIS / "sync_reset.v"],
               "test_orx_packetizer", parameters={"FIFO_WORDS": 2048})
