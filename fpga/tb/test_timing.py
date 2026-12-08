"""cocotb benches for timekeeper and tdd_ctrl (device-clock timing blocks)."""
import os

import cocotb
from cocotb.clock import Clock
from cocotb.triggers import RisingEdge, ReadOnly

from tbutil import RTL, run


async def setup(dut, sigs):
    cocotb.start_soon(Clock(dut.clk, 4, unit="ns").start())
    for n, v in sigs.items():
        getattr(dut, n).value = v
    dut.rst.value = 1
    for _ in range(5):
        await RisingEdge(dut.clk)
    dut.rst.value = 0


async def pulse(dut, name):
    getattr(dut, name).value = 1
    await RisingEdge(dut.clk)
    getattr(dut, name).value = 0


@cocotb.test()
async def test_timekeeper(dut):
    if os.environ.get("TOP") != "timekeeper":
        return
    await setup(dut, dict(set_val=0, set_now=0, set_next_pps=0, pps_src=0, sample_rate=200, pps_ext=0))
    # free run: +2 per clock
    await RisingEdge(dut.clk)
    await ReadOnly()
    t0 = int(dut.time_now.value)
    for k in range(1, 20):
        await RisingEdge(dut.clk)
        await ReadOnly()
        assert int(dut.time_now.value) == t0 + 2 * k
    await RisingEdge(dut.clk)
    # SET_NOW
    dut.set_val.value = 1_000_000
    await pulse(dut, "set_now")
    await ReadOnly()
    assert int(dut.time_now.value) == 1_000_000
    await RisingEdge(dut.clk)
    # internal PPS every sample_rate/2 = 100 clocks; time at PPS advances by sample_rate
    lasts, cycles, n = [], [], 0
    while len(lasts) < 4:
        await RisingEdge(dut.clk)
        await ReadOnly()
        n += 1
        if int(dut.pps.value):
            lasts.append(int(dut.pps_last.value))
            cycles.append(n)
    assert all(b - a == 100 for a, b in zip(cycles, cycles[1:])), cycles
    assert all(b - a == 200 for a, b in zip(lasts, lasts[1:])), lasts
    # SET_NEXT_PPS: time becomes set_val exactly at the next PPS
    await RisingEdge(dut.clk)
    dut.set_val.value = 5_000_000
    await pulse(dut, "set_next_pps")
    await ReadOnly()
    assert int(dut.set_armed.value) == 1
    while True:
        await RisingEdge(dut.clk)
        await ReadOnly()
        if int(dut.pps.value):
            break
    assert int(dut.time_now.value) == 5_000_000 and int(dut.pps_last.value) == 5_000_000
    assert int(dut.set_armed.value) == 0
    # external PPS
    await RisingEdge(dut.clk)
    dut.pps_src.value = 1
    c0 = int(dut.pps_count.value)
    for _ in range(3):
        dut.pps_ext.value = 1
        for _ in range(10):
            await RisingEdge(dut.clk)
        dut.pps_ext.value = 0
        for _ in range(300):        # no internal PPS while external is selected
            await RisingEdge(dut.clk)
    assert int(dut.pps_count.value) == c0 + 3


def inwin(p, on, off):
    return (on <= p < off) if on <= off else (p >= on or p < off)


@cocotb.test()
async def test_tdd(dut):
    if os.environ.get("TOP") != "tdd_ctrl":
        return
    W = dict(tx=(10, 40), orx=(60, 10), pa=(8, 42), lna=(58, 12))
    sig = dict(enable=0, sync_pps=0, pps=0, frame_len=100, gpio_out=0b1010, gpio_pol=0)
    for k, (a, b) in W.items():
        sig[f"{k}_on"], sig[f"{k}_off"] = a, b
    await setup(dut, sig)
    for _ in range(3):
        await RisingEdge(dut.clk)
    await ReadOnly()
    assert int(dut.pins.value) == 0b1010           # disabled: GPIO_OUT
    await RisingEdge(dut.clk)
    dut.enable.value = 1
    seq = []
    for _ in range(200):
        await RisingEdge(dut.clk)
        await ReadOnly()
        seq.append(int(dut.pins.value))

    def model(pos):
        return (inwin(pos, *W["tx"]) | inwin(pos, *W["orx"]) << 1 | inwin(pos, *W["pa"]) << 2 |
                inwin(pos, *W["lna"]) << 3)
    # pins at cycle i reflect frame position 2*(i - d) mod 100 for a fixed pipeline delay d
    ok = [d for d in range(4) if all(seq[i] == model((2 * (i - d)) % 100) for i in range(d + 1, 200))]
    assert ok, [bin(x) for x in seq[:60]]
    # polarity inversion
    await RisingEdge(dut.clk)
    dut.gpio_pol.value = 0b0100
    seq2 = []
    for _ in range(100):
        await RisingEdge(dut.clk)
        await ReadOnly()
        seq2.append(int(dut.pins.value))
    assert any(x & 0b0100 for x in seq2)
    assert any(all(seq2[i] ^ 0b0100 == model((2 * (i - ph)) % 100) for i in range(5, 100)) for ph in range(50))
    # SYNC_PPS: restart frame at PPS
    await RisingEdge(dut.clk)
    dut.gpio_pol.value = 0
    dut.sync_pps.value = 1
    for _ in range(37):
        await RisingEdge(dut.clk)
    await pulse(dut, "pps")
    seq3 = []
    for _ in range(60):
        await ReadOnly()
        seq3.append(int(dut.pins.value))
        await RisingEdge(dut.clk)
    # after the PPS the frame position restarts at SPC
    assert any(all(seq3[i] == model((2 + 2 * (i - s)) % 100) for i in range(s + 1, 60)) for s in range(4)), \
        [bin(x) for x in seq3[:20]]


def test_run_timekeeper():
    os.environ["TOP"] = "timekeeper"
    run("timekeeper", [RTL / "dp" / "timekeeper.v"], "test_timing")


def test_run_tdd_ctrl():
    os.environ["TOP"] = "tdd_ctrl"
    run("tdd_ctrl", [RTL / "dp" / "tdd_ctrl.v"], "test_timing")


if __name__ == "__main__":
    test_run_timekeeper()
    test_run_tdd_ctrl()
