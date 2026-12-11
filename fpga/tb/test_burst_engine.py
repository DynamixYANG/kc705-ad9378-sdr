"""DDR3 burst engine against a cocotbext-axi RAM model: upload, triggered play + capture alignment, readback."""
import random

import cocotb
from cocotb.clock import Clock
from cocotb.triggers import RisingEdge, ClockCycles
from cocotbext.axi import AxiBus, AxiRam

import kc705model as m
import tbutil


class Env:
    def __init__(self, dut):
        self.dut = dut
        self.t = 0
        self.play = []         # (time, word) of non-zero play words taken by the DAC
        self.errors = 0

    async def run(self):
        d = self.dut
        while True:
            d.time_now.value = self.t
            d.play_time.value = self.t
            # ORx samples: every cycle, data = f(time), arriving ORX_LAG ticks after their time (as through
            # the JESD Rx path; the capture start is set by the first play take, at its DAC time)
            d.s_cap_data.value = m.orx_word(max(self.t - ORX_LAG, 0), [0, 1])
            d.s_cap_valid.value = 1
            d.s_cap_time.value = max(self.t - ORX_LAG, 0)
            await RisingEdge(d.clk)
            if d.play_active.value.is_resolvable and int(d.play_active.value) and int(d.m_play_tready.value):
                self.play.append((self.t, int(d.m_play_tdata.value)))
            if d.err_pulse.value.is_resolvable:
                self.errors += int(d.err_pulse.value)
            self.t += 2


ORX_LAG = 64


async def _mon(dut):
    while True:
        await RisingEdge(dut.ui_clk)
        if not dut.rd_start_u.value.is_resolvable or not dut.m_axi_arvalid.value.is_resolvable:
            continue
        if int(dut.rd_start_u.value):
            print("RDSTART base", hex(int(dut.rd_base_u.value)), "len", int(dut.rd_len_u.value), "rep", int(dut.rd_rep_u.value))
        if int(dut.m_axi_arvalid.value) and int(dut.m_axi_arready.value):
            print("AR", hex(int(dut.m_axi_araddr.value)), int(dut.m_axi_arlen.value))


async def pulse(dut, name):
    getattr(dut, name).value = 1
    await RisingEdge(dut.clk)
    getattr(dut, name).value = 0


async def setup(dut):
    cocotb.start_soon(Clock(dut.clk, 4, unit="ns").start())
    cocotb.start_soon(Clock(dut.ui_clk, 5, unit="ns").start())
    for s in ("arm", "abort", "load", "load_done", "readback", "s_load_tvalid", "s_cap_valid"):
        getattr(dut, s).value = 0
    dut.mode.value = 0
    for s in ("tx_base", "tx_len", "tx_repeat", "orx_base", "orx_len", "trig_time"):
        getattr(dut, s).value = 0
    dut.m_play_tready.value = 1
    dut.m_rb_room.value = 1
    dut.calib_done.value = 1
    dut.rst.value = 1
    dut.ui_rst.value = 1
    ram = AxiRam(AxiBus.from_prefix(dut, "m_axi"), dut.ui_clk, dut.ui_rst, size=2 ** 20)
    env = Env(dut)
    cocotb.start_soon(env.run())
    import os
    if os.environ.get("DBG"):
        cocotb.start_soon(_mon(dut))
    await ClockCycles(dut.clk, 10)
    dut.rst.value = 0
    dut.ui_rst.value = 0
    await ClockCycles(dut.clk, 10)
    return env, ram


async def upload(dut, words):
    await pulse(dut, "load")
    await ClockCycles(dut.clk, 2)
    assert int(dut.load_mode.value) == 1
    i = 0
    while i < len(words):
        dut.s_load_tdata.value = words[i]
        dut.s_load_tvalid.value = 1
        await RisingEdge(dut.clk)
        if int(dut.s_load_tready.value):
            i += 1
    dut.s_load_tvalid.value = 0
    await pulse(dut, "load_done")
    for _ in range(2000):
        await RisingEdge(dut.clk)
        if int(dut.status.value) & 0x14 == 0x04:      # done, not loading
            return
    raise AssertionError("load did not finish")


@cocotb.test()
async def load_play_capture_readback(dut):
    env, ram = await setup(dut)
    rng = random.Random(7)
    wave = [rng.getrandbits(128) | 1 for _ in range(98)]        # 1568 bytes -> padded to 1600
    dut.tx_base.value = 0x0
    await upload(dut, wave)
    assert int(dut.loaded_bytes.value) == 1568
    got = ram.read(0, 1600)
    assert m.bytes_to_words(got) == wave + [0] * 2

    # play 1024 bytes x 3 and capture 2048 bytes, same trigger
    dut.tx_len.value = 1024
    dut.tx_repeat.value = 3
    dut.orx_base.value = 0x10000
    dut.orx_len.value = 2048
    trig = env.t + 4000
    dut.trig_time.value = trig
    dut.mode.value = 0b011
    await pulse(dut, "arm")
    for _ in range(5000):
        await RisingEdge(dut.clk)
        if int(dut.status.value) & 0x04:
            break
    assert int(dut.status.value) & 0x04, "burst did not finish"
    assert env.errors == 0
    # playback: starts exactly at the trigger, contiguous, 3 x first 64 words
    assert env.play[0][0] == trig, (env.play[0][0], trig)
    assert [w for _, w in env.play] == wave[:64] * 3
    assert all(b[0] - a[0] == 2 for a, b in zip(env.play, env.play[1:]))
    # capture: the first word in DDR3 is the ORx word of the trigger time
    cap = m.bytes_to_words(ram.read(0x10000, 2048))
    assert cap == [m.orx_word(trig + 2 * k, [0, 1]) for k in range(128)]
    assert int(dut.cap_time.value) == trig

    # readback the capture region
    rb = []
    await pulse(dut, "readback")
    for _ in range(3000):
        await RisingEdge(dut.clk)
        if int(dut.m_rb_tvalid.value):
            rb.append(int(dut.m_rb_tdata.value))
        if int(dut.status.value) & 0x04 and not int(dut.rb_active.value):
            break
    if rb != cap:
        print("RB", len(rb), "cap", len(cap), "rb0 in wave", [wave.index(x) if x in wave else (-2 if x in cap and cap.index(x) >= 0 else -1) for x in rb],
              "cap idx", [cap.index(x) if x in cap else -1 for x in rb[-10:]])
    assert rb == cap


@cocotb.test()
async def loop_until_abort(dut):
    env, ram = await setup(dut)
    wave = [k + 1 for k in range(16)]
    ram.write(0x2000, m.words_to_bytes(wave))
    dut.tx_base.value = 0x2000
    dut.tx_len.value = 256
    dut.tx_repeat.value = 0
    dut.mode.value = 0b101          # play, immediate
    await pulse(dut, "arm")
    await ClockCycles(dut.clk, 3000)
    await pulse(dut, "abort")
    await ClockCycles(dut.clk, 50)
    vals = [w for _, w in env.play]
    assert len(vals) > 16 * 50
    assert vals == (wave * (len(vals) // 16 + 1))[:len(vals)]
    assert env.errors == 0
    assert int(dut.play_active.value) == 0


def test_burst_engine():
    tbutil.run("burst_engine",
               [tbutil.RTL / "burst/burst_engine.v", tbutil.RTL / "burst/burst_dma.v", tbutil.RTL / "common/cdc.v",
                tbutil.AXIS / "axis_async_fifo_adapter.v", tbutil.AXIS / "axis_async_fifo.v",
                tbutil.AXIS / "axis_adapter.v"],
               "test_burst_engine", parameters={"AW": 20})
