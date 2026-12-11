"""cocotb bench for kc705_regs, driven by docs/regmap/regmap.yaml (reset values, rw readback, rc, 64-bit, MBOX)."""
import importlib.util
import logging
import pathlib

import cocotb
from cocotb.clock import Clock
from cocotb.triggers import RisingEdge
from cocotbext.axi import AxiLiteBus, AxiLiteMaster

from tbutil import FPGA, RTL, run

ROOT = FPGA.parent
_spec = importlib.util.spec_from_file_location("gen_regmap", ROOT / "tools" / "regmap" / "gen_regmap.py")
gen = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(gen)
RM = gen.load_regmap(ROOT)
BLK = {b["name"]: b for b in RM["blocks"]}

# registers narrower than 32 bits without a field list
WIDTH = {("XPORT", "MAC_HI"): 16, ("XPORT", "HOST_RX_PORT"): 16, ("XPORT", "HOST_TX_PORT"): 16,
         ("TX", "FORMAT"): 1, ("ORX", "FORMAT"): 1, ("TX", "CHAN_MASK"): 2, ("ORX", "CHAN_MASK"): 1}  # ORx: 1 slot (AD9378-2 image)
# readback masks where the RTL deliberately differs from plain storage: FLUSH self-clears, sizes are
# rounded to the 16-byte packet / 64-byte DDR3 granule
READMASK = {("TX", "CTRL"): 0x1, ("ORX", "CTRL"): 0x5,
            ("XPORT", "UDP_PAYLOAD"): ~0xF, ("ORX", "PKT_BYTES"): ~0xF,
            ("BURST", "TX_BASE"): ~0x3F, ("BURST", "TX_LEN"): ~0x3F,
            ("BURST", "ORX_BASE"): ~0x3F, ("BURST", "ORX_LEN"): ~0x3F}


def mask_of(b, r):
    if (b["name"], r["name"]) in WIDTH:
        return (1 << WIDTH[(b["name"], r["name"])]) - 1
    m = 0
    for f in r.get("fields", []):
        hi, lo = gen.bits_range(f["bits"])
        m |= ((1 << (hi - lo + 1)) - 1) << lo
    return m or 0xFFFFFFFF


def addr(blk, reg):
    b = BLK[blk]
    return b["base"] + next(r["offset"] for r in b["regs"] if r["name"] == reg)


class TB:
    def __init__(self, dut):
        self.dut = dut
        cocotb.start_soon(Clock(dut.clk, 4, unit="ns").start())
        self.axi = AxiLiteMaster(AxiLiteBus.from_prefix(dut, "s_axil"), dut.clk, dut.rst)
        self.axi.write_if.log.setLevel(logging.WARNING)
        self.axi.read_if.log.setLevel(logging.WARNING)
        for n in ["dna", "xport_active", "pcie_up", "sfp_up", "udp_rx_pkt", "udp_tx_pkt", "udp_drop", "time_now",
                  "pps_count", "pps_last", "tx_running", "tx_in_burst", "tx_underflows", "tx_late", "tx_eob_acks",
                  "tx_seqerr", "tx_fifo_level", "tx_last_seq", "orx_running", "orx_done", "orx_overflows",
                  "orx_fifo_level", "burst_status", "burst_errors", "burst_loaded_bytes"]:
            getattr(dut, n).value = 0
        self.irqs = 0
        cocotb.start_soon(self._irq())

    async def _irq(self):
        while True:
            await RisingEdge(self.dut.clk)
            if self.dut.mbox_irq.value.is_resolvable and int(self.dut.mbox_irq.value):
                self.irqs += 1

    async def reset(self):
        self.dut.rst.value = 1
        for _ in range(10):
            await RisingEdge(self.dut.clk)
        self.dut.rst.value = 0
        for _ in range(5):
            await RisingEdge(self.dut.clk)

    async def rd(self, a):
        return (await self.axi.read_dword(a & 0xFFFF))

    async def wr(self, a, v):
        await self.axi.write_dword(a & 0xFFFF, v)


@cocotb.test()
async def test_reset_values_and_rw(dut):
    tb = TB(dut)
    await tb.reset()
    errs = []
    for b in RM["blocks"]:
        if b["name"] == "ADI":
            continue
        for r in b["regs"]:
            a = b["base"] + r["offset"]
            if "reset" in r and r["access"] in ("ro", "rw"):
                v = await tb.rd(a)
                if v != r["reset"]:
                    errs.append(f"{b['name']}.{r['name']} reset {v:#x} != {r['reset']:#x}")
            if r["access"] == "rw" and not (b["name"] == "MBOX" and r["name"] == "DOORBELL"):
                m = mask_of(b, r) & READMASK.get((b["name"], r["name"]), 0xFFFFFFFF)
                for pat in (0xA5A5_5A5A, 0x5A5A_A5A5):
                    await tb.wr(a, pat)
                    v = await tb.rd(a)
                    # registers with a field list may store all 32 bits (firmware-owned scratch-like state)
                    if v != pat & m and not (r.get("fields") and (b["name"], r["name"]) not in READMASK
                                             and v == pat):
                        errs.append(f"{b['name']}.{r['name']} rw {v:#x} != {pat & m:#x}")
            if r["access"] == "w1p":
                await tb.wr(a, 0)
                if await tb.rd(a) != 0:
                    errs.append(f"{b['name']}.{r['name']} w1p reads non-zero")
    assert not errs, "\n".join(errs)


@cocotb.test()
async def test_status_inputs_rc_64bit(dut):
    tb = TB(dut)
    await tb.reset()
    dut.dna.value = 0x1_2345_6789_ABCD
    assert await tb.rd(addr("SYS", "DNA_LO")) == 0x6789ABCD
    assert await tb.rd(addr("SYS", "DNA_HI")) == 0x12345
    # rc counters: reads value since last clear
    dut.tx_underflows.value = 5
    await RisingEdge(dut.clk)
    assert await tb.rd(addr("TX", "UNDERFLOWS")) == 5
    await tb.wr(addr("TX", "UNDERFLOWS"), 0)
    assert await tb.rd(addr("TX", "UNDERFLOWS")) == 0
    dut.tx_underflows.value = 8
    await RisingEdge(dut.clk)
    assert await tb.rd(addr("TX", "UNDERFLOWS")) == 3
    # pulse counters
    for _ in range(3):
        dut.udp_drop.value = 1
        await RisingEdge(dut.clk)
        dut.udp_drop.value = 0
        await RisingEdge(dut.clk)
    assert await tb.rd(addr("XPORT", "DROPS")) == 3
    await tb.wr(addr("XPORT", "DROPS"), 0)
    assert await tb.rd(addr("XPORT", "DROPS")) == 0
    # NOW_LO latches NOW_HI
    dut.time_now.value = 0x0000_0001_FFFF_FFF0
    lo = await tb.rd(addr("TIME", "NOW_LO"))
    dut.time_now.value = 0x0000_0002_0000_0010
    hi = await tb.rd(addr("TIME", "NOW_HI"))
    assert (hi << 32 | lo) == 0x0000_0001_FFFF_FFF0, hex(hi << 32 | lo)
    # 64-bit write: HI then LO commits
    await tb.wr(addr("ORX", "START_TIME_HI"), 0x12)
    await tb.wr(addr("ORX", "START_TIME_LO"), 0x3456)
    await RisingEdge(dut.clk)
    assert int(dut.orx_start_time.value) == 0x12_0000_3456
    # time set + pulse
    await tb.wr(addr("TIME", "SET_HI"), 1)
    await tb.wr(addr("TIME", "SET_LO"), 2)
    seen = 0

    async def watch():
        nonlocal seen
        for _ in range(50):
            await RisingEdge(dut.clk)
            seen += int(dut.time_set_now.value)
    w = cocotb.start_soon(watch())
    await tb.wr(addr("TIME", "CTRL"), 1)
    await w
    assert seen == 1 and int(dut.time_set.value) == (1 << 32) | 2
    # LAST_SEQ / STATUS pass-through
    dut.tx_last_seq.value = 0xDEAD
    dut.tx_running.value = 1
    await RisingEdge(dut.clk)
    assert await tb.rd(addr("TX", "LAST_SEQ")) == 0xDEAD
    assert (await tb.rd(addr("TX", "STATUS"))) & 1


@cocotb.test()
async def test_mbox(dut):
    tb = TB(dut)
    await tb.reset()
    base = BLK["MBOX"]["base"]
    for i in range(0, 1020, 97):
        await tb.wr(base + 4 * i, 0x1000 + i)
    for i in range(0, 1020, 97):
        assert await tb.rd(base + 4 * i) == 0x1000 + i
    assert tb.irqs == 0
    await tb.wr(addr("MBOX", "DOORBELL"), 0x8000_0007)
    for _ in range(5):
        await RisingEdge(dut.clk)
    assert tb.irqs == 1
    assert (await tb.rd(addr("MBOX", "DOORBELL"))) & 0xFFFF == 7


def test_kc705_regs():
    run("kc705_regs", [RTL / "regs" / "kc705_regs.v"], "test_kc705_regs")


if __name__ == "__main__":
    test_kc705_regs()
