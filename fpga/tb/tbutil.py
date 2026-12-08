"""Shared cocotb helpers: simulator runner, clock, AXI-Stream source/sink for wide buses."""
import hashlib
import os
import pathlib
import random

import cocotb
from cocotb.triggers import RisingEdge, ReadOnly

FPGA = pathlib.Path(__file__).resolve().parents[1]
RTL = FPGA / "rtl"
EXT = FPGA / "ext"
AXIS = EXT / "verilog-axis" / "rtl"
AXI = EXT / "verilog-axi" / "rtl"
ETH = EXT / "verilog-ethernet" / "rtl"


def run(toplevel, sources, test_module, parameters=None, includes=None, sim=None, waves=False):
    from cocotb_tools.runner import get_runner
    sim = sim or os.environ.get("SIM", "icarus")
    runner = get_runner(sim)
    build_dir = FPGA / "tb" / "sim_build" / f"{toplevel}_{test_module}_{hashlib.md5(str(parameters).encode()).hexdigest()[:8]}"
    runner.build(
        sources=[str(s) for s in sources],
        hdl_toplevel=toplevel,
        parameters=parameters or {},
        includes=[str(i) for i in (includes or [RTL / "common"])],
        build_dir=str(build_dir),
        always=True,
        build_args=["-g2012"] if sim == "icarus" else ["-Wno-fatal", "--timing"],
        waves=waves,
    )
    kw = {}
    if os.environ.get("TESTCASE"):
        kw["test_filter"] = os.environ["TESTCASE"]
    runner.test(hdl_toplevel=toplevel, test_module=test_module, build_dir=str(build_dir),
                test_dir=str(FPGA / "tb"), waves=waves, **kw)


class StreamSink:
    """Collects AXI-Stream beats (tdata/tlast) into packets with random back-pressure."""

    def __init__(self, dut, clk, prefix, ready_prob=1.0, seed=1):
        self.clk = clk
        self.tdata = getattr(dut, f"{prefix}_tdata")
        self.tvalid = getattr(dut, f"{prefix}_tvalid")
        self.tready = getattr(dut, f"{prefix}_tready")
        self.tlast = getattr(dut, f"{prefix}_tlast", None)
        self.ready_prob = ready_prob
        self.rng = random.Random(seed)
        self.packets = []
        self.cur = []
        self.tready.value = 0
        cocotb.start_soon(self._run())

    async def _run(self):
        self.iters = 0
        while True:
            self.iters += 1
            self.tready.value = 1 if self.rng.random() < self.ready_prob else 0
            await RisingEdge(self.clk)
            if int(self.tvalid.value) and int(self.tready.value):
                self.cur.append(int(self.tdata.value))
                if self.tlast is None or int(self.tlast.value):
                    self.packets.append(self.cur)
                    self.cur = []


class StreamSource:
    """Sends packets (lists of ints) on an AXI-Stream with random gaps."""

    def __init__(self, dut, clk, prefix, valid_prob=1.0, seed=2):
        self.clk = clk
        self.tdata = getattr(dut, f"{prefix}_tdata")
        self.tvalid = getattr(dut, f"{prefix}_tvalid")
        self.tready = getattr(dut, f"{prefix}_tready")
        self.tlast = getattr(dut, f"{prefix}_tlast", None)
        self.valid_prob = valid_prob
        self.rng = random.Random(seed)
        self.queue = []
        self.tvalid.value = 0
        self.busy = False
        cocotb.start_soon(self._run())

    def send(self, words):
        self.queue.append(list(words))

    def idle(self):
        return not self.queue and not self.busy

    async def _run(self):
        while True:
            if not self.queue:
                self.busy = False
                await RisingEdge(self.clk)
                continue
            self.busy = True
            pkt = self.queue.pop(0)
            i = 0
            while i < len(pkt):
                if self.rng.random() < self.valid_prob:
                    self.tdata.value = pkt[i]
                    if self.tlast is not None:
                        self.tlast.value = 1 if i == len(pkt) - 1 else 0
                    self.tvalid.value = 1
                    await RisingEdge(self.clk)
                    if int(self.tready.value):
                        i += 1
                else:
                    self.tvalid.value = 0
                    await RisingEdge(self.clk)
            self.tvalid.value = 0


def packet_bytes(words):
    return b"".join(w.to_bytes(16, "little") for w in words)
