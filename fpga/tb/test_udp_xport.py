"""cocotb bench for udp_xport: XGMII in/out with scapy frames, AXI-Lite RAM behind the control engine."""
import logging
import struct

import cocotb
from cocotb.clock import Clock
from cocotb.queue import Queue
from cocotb.triggers import RisingEdge, Timer, with_timeout
from cocotbext.axi import AxiLiteBus, AxiLiteRam
from cocotbext.eth import XgmiiFrame, XgmiiSink, XgmiiSource
from scapy.layers.inet import IP, UDP
from scapy.layers.l2 import ARP, Ether
from scapy.packet import Raw

import kc705model as m
from tbutil import RTL, AXIS, ETH, StreamSink, StreamSource, run

DEV_MAC, DEV_IP = "02:00:00:c7:05:01", "192.168.10.2"
HOST_MAC, HOST_IP = "02:00:00:00:00:aa", "192.168.10.1"
CTRL, DATA, HRX, HTX = 49705, 49706, 50000, 50001
KCTL = 0x4B43544C
DEBUG = 0


def ip2int(s):
    return int.from_bytes(bytes(int(x) for x in s.split(".")), "big")


class TB:
    def __init__(self, dut):
        self.dut = dut
        cocotb.start_soon(Clock(dut.clk, 6.4, unit="ns").start())
        cocotb.start_soon(Clock(dut.pkt_clk, 4, unit="ns").start())
        self.src = XgmiiSource(dut.xgmii_rxd, dut.xgmii_rxc, dut.clk, dut.rst)
        self.sink = XgmiiSink(dut.xgmii_txd, dut.xgmii_txc, dut.clk, dut.rst)
        self.ram = AxiLiteRam(AxiLiteBus.from_prefix(dut, "m_axil"), dut.clk, dut.rst, size=2**16)
        dut.local_mac.value = int(DEV_MAC.replace(":", ""), 16)
        dut.local_ip.value = ip2int(DEV_IP)
        dut.netmask.value = 0xFFFFFF00
        dut.host_ip.value = ip2int(HOST_IP)
        dut.host_rx_port.value = HRX
        dut.host_tx_port.value = HTX
        self.rx = Queue()
        for o in (self.src, self.sink):
            o.log.setLevel(logging.WARNING)
        self.ram.write_if.log.setLevel(logging.WARNING)
        self.ram.read_if.log.setLevel(logging.WARNING)
        self.arps = 0

    async def reset(self):
        self.dut.rst.value = 1
        self.dut.pkt_rst.value = 1
        for _ in range(20):
            await RisingEdge(self.dut.clk)
        self.dut.rst.value = 0
        self.dut.pkt_rst.value = 0
        for _ in range(20):
            await RisingEdge(self.dut.clk)
        cocotb.start_soon(self._rx())

    async def _rx(self):
        """Answers the device's ARP requests for the host, queues everything else."""
        while True:
            f = await self.sink.recv()
            pkt = Ether(bytes(f.get_payload()))
            if ARP in pkt and pkt[ARP].op == 1:
                self.arps += 1
                rep = Ether(dst=pkt.src, src=HOST_MAC) / ARP(op=2, hwsrc=HOST_MAC, psrc=HOST_IP,
                                                               hwdst=pkt.src, pdst=pkt[ARP].psrc)
                await self.send(rep)
            else:
                await self.rx.put(pkt)

    async def send(self, pkt):
        await self.src.send(XgmiiFrame.from_payload(bytes(pkt)))

    async def udp(self, dport, payload, dst_ip=DEV_IP, sport=55555):
        dst_mac = "ff:ff:ff:ff:ff:ff" if dst_ip.endswith("255") else DEV_MAC
        await self.send(Ether(dst=dst_mac, src=HOST_MAC) / IP(src=HOST_IP, dst=dst_ip) /
                        UDP(sport=sport, dport=dport) / Raw(payload))

    async def recv(self, timeout_us=200):
        return await with_timeout(self.rx.get(), timeout_us, "us")

    async def ctrl(self, op, addr, count=0, data=(), seq=1, dst_ip=DEV_IP):
        req = struct.pack("<5I", KCTL, (seq << 16) | op, addr, count, 0) + b"".join(
            struct.pack("<I", d) for d in data)
        await self.udp(CTRL, req, dst_ip=dst_ip)
        if DEBUG:
            for _ in range(3000):
                await RisingEdge(self.dut.clk)
            d = self.dut
            self.dut._log.info("arps=%d ram100=%x ctrl_st=%s rstate=%s tstate=%s chv=%s hdrv=%s hdrr=%s",
                self.arps, self.ram.read_dword(0x100), d.u_ctrl.st.value, d.rstate.value, d.tstate.value,
                d.c_hdr_valid.value, d.tx_udp_hdr_valid.value, d.tx_udp_hdr_ready.value)
        p = await self.recv()
        assert p[UDP].sport == CTRL and p[UDP].dport == 55555 and p[IP].dst == HOST_IP
        b = bytes(p[UDP].payload)
        w = struct.unpack(f"<{len(b) // 4}I", b[:len(b) // 4 * 4])
        assert w[0] == KCTL and w[1] == (seq << 16) | 0x80 | op, [hex(x) for x in w[:5]]
        return w[4], list(w[5:])


@cocotb.test()
async def test_ctrl_rw_discover(dut):
    tb = TB(dut)
    dut.s_axis_tvalid.value = 0
    dut.m_axis_tready.value = 1
    await tb.reset()
    st, d = await tb.ctrl(2, 0x100, 4, [0x11111111, 0x22222222, 0x33333333, 0xDEADBEEF], seq=7)
    assert st == 0
    assert tb.ram.read_dword(0x100) == 0x11111111 and tb.ram.read_dword(0x10C) == 0xDEADBEEF
    tb.ram.write_dword(0x200, 0xCAFEF00D)
    st, d = await tb.ctrl(1, 0x1FC, 3, seq=8)
    assert st == 0 and d[:3] == [0, 0xCAFEF00D, 0], [hex(x) for x in d]
    # odd count read
    st, d = await tb.ctrl(1, 0x100, 5, seq=9)
    assert d[:5] == [0x11111111, 0x22222222, 0x33333333, 0xDEADBEEF, 0], [hex(x) for x in d]
    for i, a in enumerate([0x04, 0x08, 0x14, 0x20, 0x24, 0x1C, 0x1004]):
        tb.ram.write_dword(a, 0xA0 + i)
    st, d = await tb.ctrl(3, 0, 0, seq=10, dst_ip="192.168.10.255")
    assert d[:7] == [0xA0 + i for i in range(7)], [hex(x) for x in d]
    # bad op
    st, d = await tb.ctrl(0x33, 0, 0, seq=11)
    assert st == 2
    assert tb.arps >= 1


@cocotb.test()
async def test_data_paths(dut):
    tb = TB(dut)
    dut.m_axis_tready.value = 1
    src = StreamSource(dut, dut.pkt_clk, "s_axis")
    await tb.reset()
    sink = StreamSink(dut, dut.pkt_clk, "m_axis", ready_prob=0.7)
    # host -> FPGA Tx packets
    sent = []
    for k in range(4):
        words = [k * 1000 + j | (j << 100) for j in range(16 * (k + 1))]
        pkt = m.make_header(m.T_TX, k, len(words) * 16, ts=1000 * k, has_time=1) + m.words_to_bytes(words)
        sent.append(m.bytes_to_words(pkt))
        await tb.udp(DATA, pkt)
    # wrong port / not for me: dropped
    await tb.udp(DATA + 5, b"x" * 64)
    for _ in range(4000):
        await RisingEdge(dut.pkt_clk)
        if len(sink.packets) == 4:
            break
    assert sink.packets == sent
    # FPGA -> host: ORx and credit packets
    orx = []
    for k in range(3):
        pay = [(k << 120) | j for j in range(8 * (k + 1))]
        orx.append(m.bytes_to_words(m.make_header(m.T_ORX, k, len(pay) * 16, ts=4 * k, sob=k == 0)
                                    + m.words_to_bytes(pay)))
    cred = m.bytes_to_words(m.make_header(m.T_CREDIT, 3, 0, credit=65536))
    for p in orx[:2] + [cred] + orx[2:]:
        src.send(p)
    got = [await tb.recv() for _ in range(4)]
    exp = orx[:2] + [cred] + orx[2:]
    for p, e in zip(got, exp):
        assert p[IP].dst == HOST_IP and p[UDP].sport == DATA
        h = m.parse_header(bytes(p[UDP].payload))
        assert p[UDP].dport == (HTX if h["type"] == m.T_CREDIT else HRX)
        assert bytes(p[UDP].payload) == m.words_to_bytes(e)
        assert p[UDP].len == 8 + len(m.words_to_bytes(e))


def test_udp_xport():
    E, A = ETH, AXIS
    eth = ["eth_mac_10g_fifo", "eth_mac_10g", "axis_xgmii_rx_64", "axis_xgmii_tx_64", "lfsr", "eth_axis_rx",
           "eth_axis_tx", "udp_complete_64", "udp_64", "udp_ip_rx_64", "udp_ip_tx_64", "ip_complete_64", "ip_64",
           "ip_eth_rx_64", "ip_eth_tx_64", "ip_arb_mux", "arp", "arp_cache", "arp_eth_rx", "arp_eth_tx",
           "eth_arb_mux", "udp_checksum_gen_64"]
    axis = ["axis_async_fifo", "axis_async_fifo_adapter", "axis_adapter", "axis_fifo", "arbiter",
            "priority_encoder"]
    run("udp_xport", [RTL / "xport" / "udp_xport.v", RTL / "xport" / "udp_ctrl.v"] +
        [E / f"{n}.v" for n in eth] + [A / f"{n}.v" for n in axis], "test_udp_xport")


if __name__ == "__main__":
    test_udp_xport()
