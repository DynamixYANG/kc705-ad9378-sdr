"""Device handle: transport + RPC + register map helpers + burst data path."""
import struct
import time

from . import regmap
from .rpc import RpcClient
from .transport import (FLAG_EOB, FLAG_HAS_TIME, PKT_HDR, PKT_ORX, PKT_TX, PcieTransport, TransportError,
                        UdpTransport, pack_header, unpack_header)

R = regmap.REGS


def reg_addr(name_or_addr):
    if isinstance(name_or_addr, int):
        return name_or_addr
    key = name_or_addr.upper()
    if key in R:
        return R[key][0]
    try:
        return int(name_or_addr, 0)
    except ValueError:
        raise KeyError(f"unknown register {name_or_addr}") from None


def decode_fields(name, value):
    fields = R[name][3] if name in R else {}
    return {f: (value >> lo) & ((1 << w) - 1) for f, (lo, w) in fields.items()}


class Device:
    def __init__(self, transport):
        self.t = transport
        dev_id = self.t.read32(R["SYS.DEVICE_ID"][0])
        if dev_id != regmap.CONST["DEVICE_ID"]:
            raise TransportError(f"not a KC705 SDR image (DEVICE_ID 0x{dev_id:08x})")
        proto = self.t.read32(R["SYS.PROTO_VERSION"][0])
        if proto >> 16 != regmap.PROTO_VERSION >> 16:
            raise TransportError(f"FPGA protocol {proto >> 16}.{proto & 0xFFFF}, tool needs {regmap.PROTO_VERSION >> 16}.x")
        self.rpc = RpcClient(self.t)

    @classmethod
    def open(cls, addr=None, pcie=None, ctrl_port=None, data_port=None):
        if pcie:
            return cls(PcieTransport(pcie))
        return cls(UdpTransport(addr or "192.168.10.2", ctrl_port, data_port))

    def read(self, reg):
        return self.t.read32(reg_addr(reg))

    def write(self, reg, value):
        self.t.write32(reg_addr(reg), value)

    def info(self):
        g = lambda n: self.read(n)
        v = g("SYS.FPGA_VERSION")
        p = g("SYS.PROTO_VERSION")
        caps = g("SYS.CAPS")
        return {
            "transport": repr(self.t),
            "fpga_version": f"{v >> 24}.{(v >> 16) & 0xFF}.{v & 0xFFFF}",
            "git_hash": f"{g('SYS.GIT_HASH'):08x}",
            "build_time": time.strftime("%Y-%m-%d %H:%M:%S", time.gmtime(g("SYS.BUILD_TIME"))),
            "protocol": f"{p >> 16}.{p & 0xFFFF}",
            "serial": f"{g('SYS.DNA_LO') | (g('SYS.DNA_HI') << 32):014x}",
            "caps": ", ".join(k.lower() for k, val in decode_fields("SYS.CAPS", caps).items() if val and k not in ("NUM_TX", "NUM_ORX"))
            + f"; {decode_fields('SYS.CAPS', caps)['NUM_TX']} Tx, {decode_fields('SYS.CAPS', caps)['NUM_ORX']} ORx",
            "sample_rate": g("SYS.SAMPLE_RATE"),
            "transport_sel": ["none", "pcie", "sfp", "?"][g("XPORT.SEL") & 3],
        }

    def claim(self):
        """Select this transport for the data path (refused by the FPGA while streams run)."""
        st = decode_fields("XPORT.STATUS", self.read("XPORT.STATUS"))
        if st["BUSY"] and st["ACTIVE"] != self.t.transport_id:
            raise TransportError("data path busy on the other transport")
        self.write("XPORT.SEL", self.t.transport_id)

    # ---- burst data path -------------------------------------------------------------------------------
    def burst_load(self, payload, chan_mask, fmt=0):
        """payload: wire-format bytes, channel-interleaved (docs/protocol.md)."""
        align = 48 if fmt == 1 else 16
        unit = 192 if fmt == 1 else 64  # DDR3 burst lengths are multiples of 64 bytes
        if len(payload) % unit:
            payload += b"\0" * (unit - len(payload) % unit)
        self.claim()
        self.write("TX.CHAN_MASK", chan_mask)
        self.write("TX.FORMAT", fmt)
        self.write("BURST.CTRL", 1 << R["BURST.CTRL"][3]["LOAD"][0])
        link = self.t.open_tx()
        try:
            self.write("TX.CTRL", 1)
            step = min(getattr(link, "max_payload", 8160), 8160) // align * align
            seq = -1
            for seq, off in enumerate(range(0, len(payload), step)):
                chunk = payload[off : off + step]
                link.send(pack_header(PKT_TX, chan_mask, fmt, 0, seq, len(chunk)) + chunk, seq)
            # control and data travel separately: wait until the last packet has been accepted
            deadline = time.monotonic() + 2.0
            while self.read("TX.LAST_SEQ") != seq:
                if time.monotonic() > deadline:
                    raise TransportError("burst load: FPGA did not receive all packets")
                time.sleep(0.001)
        finally:
            link.close()
            self.write("TX.CTRL", 0)
        self.write("BURST.CTRL", 1 << R["BURST.CTRL"][3]["LOAD_DONE"][0])
        loaded = self.read("BURST.LOADED_BYTES")
        if loaded < len(payload):
            raise TransportError(f"FPGA stored {loaded} of {len(payload)} bytes")
        self.write("BURST.TX_BASE", 0)
        self.write("BURST.TX_LEN", len(payload))
        return len(payload)

    def num_orx(self):
        """ORx streams of the FPGA image (SYS.CAPS.NUM_ORX); 1 on the AD9378-2, which has one ORx path."""
        return max(1, decode_fields("SYS.CAPS", self.read("SYS.CAPS"))["NUM_ORX"])

    def burst_arm(self, trig=None, repeat=1, capture_samples=0, capture_mask=3, capture_fmt=0, play=True):
        f = R["BURST.MODE"][3]
        capture_mask &= (1 << self.num_orx()) - 1
        capture_mask = capture_mask or 1
        mode = (play << f["PLAY"][0]) | ((capture_samples > 0) << f["CAPTURE"][0]) | ((trig is None) << f["IMMEDIATE"][0])
        if capture_samples:
            nch = bin(capture_mask).count("1")
            per = 3 * nch if capture_fmt == 1 else 4 * nch
            q = 192 if capture_fmt == 1 else 64  # multiple of 64 bytes and of the sc12 group
            nbytes = (capture_samples * per + q - 1) // q * q
            ddr = self.read("BURST.DDR_SIZE")
            self.write("ORX.CHAN_MASK", capture_mask)
            self.write("ORX.FORMAT", capture_fmt)
            self.write("BURST.ORX_BASE", ddr // 2)
            self.write("BURST.ORX_LEN", nbytes)
        self.write("BURST.TX_REPEAT", repeat)
        self.t.write64(R["BURST.TRIG_TIME_LO"][0], trig or 0)
        self.write("BURST.MODE", mode)
        self.write("BURST.CTRL", 1 << R["BURST.CTRL"][3]["ARM"][0])

    def burst_wait(self, timeout=10.0):
        deadline = time.monotonic() + timeout
        while True:
            st = decode_fields("BURST.STATUS", self.read("BURST.STATUS"))
            if st["ERROR"]:
                raise TransportError("burst engine error")
            if st["DONE"]:
                return st
            if time.monotonic() > deadline:
                raise TransportError("burst not done")
            time.sleep(0.001)

    def burst_readback(self, timeout=5.0):
        """Returns (first_timestamp, chan_mask, fmt, payload bytes) of the ORx capture."""
        self.claim()
        self.write("BURST.CTRL", 1 << R["BURST.CTRL"][3]["READBACK"][0])
        link = self.t.open_rx(8192)
        data, first, mask, fmt = bytearray(), None, 0, 0
        try:
            self.write("ORX.CTRL", 1)
            deadline = time.monotonic() + timeout
            while True:
                pkt = link.recv(0.2)
                if pkt is None:
                    if time.monotonic() > deadline:
                        raise TransportError("burst readback timed out")
                    continue
                h = unpack_header(pkt)
                if h["type"] != PKT_ORX:
                    continue
                if first is None:
                    first, mask, fmt = h["timestamp"], h["chan_mask"], h["format"]
                data += pkt[PKT_HDR : PKT_HDR + h["length"]]
                if h["flags"] & FLAG_EOB:
                    break
        finally:
            self.write("ORX.CTRL", 2)  # flush / stop
            link.close()
        return first, mask, fmt, bytes(data)
