"""Register and packet access over 10GbE/UDP or PCIe (XDMA). See docs/protocol.md."""
import glob
import mmap
import os
import select
import socket
import struct
import time

from . import regmap

CTL_MAGIC = 0x4B43544C
OP_READ, OP_WRITE, OP_DISCOVER = 1, 2, 3
MAX_WORDS = 256

PKT_HDR = 32
PKT_ORX, PKT_TX, PKT_CREDIT = 0, 1, 2
FLAG_SOB, FLAG_EOB, FLAG_HAS_TIME, FLAG_DISCONT = 1 << 16, 1 << 17, 1 << 18, 1 << 19


class TransportError(RuntimeError):
    pass


def pack_header(ptype, chan_mask, fmt, flags, seq, length, timestamp=0, credit=0):
    w0 = (regmap.CONST["PKT_MAGIC"] << 16) | regmap.CONST["PKT_VERSION"]
    w1 = (ptype & 0xF) | ((chan_mask & 0xF) << 4) | ((fmt & 0xF) << 8) | (flags & 0xFFFF0000)
    return struct.pack("<8I", w0, w1, seq & 0xFFFFFFFF, length, timestamp & 0xFFFFFFFF, timestamp >> 32, credit, 0)


def unpack_header(buf):
    if len(buf) < PKT_HDR:
        raise TransportError("short packet")
    w = struct.unpack_from("<8I", buf)
    if w[0] >> 16 != regmap.CONST["PKT_MAGIC"]:
        raise TransportError("bad packet magic")
    return {
        "type": w[1] & 0xF,
        "chan_mask": (w[1] >> 4) & 0xF,
        "format": (w[1] >> 8) & 0xF,
        "flags": w[1] & 0xFFFF0000,
        "seq": w[2],
        "length": w[3],
        "timestamp": w[4] | (w[5] << 32),
        "credit": w[6],
    }


class Transport:
    kind = "?"
    transport_id = 0

    def read32(self, addr):
        return self.read_block(addr, 1)[0]

    def write32(self, addr, value):
        self.write_block(addr, [value])

    def read_block(self, addr, count):
        raise NotImplementedError

    def write_block(self, addr, words):
        raise NotImplementedError

    def read64(self, lo_addr):
        lo = self.read32(lo_addr)
        hi = self.read32(lo_addr + 4)
        return lo | (hi << 32)

    def write64(self, lo_addr, value):
        self.write32(lo_addr + 4, (value >> 32) & 0xFFFFFFFF)
        self.write32(lo_addr, value & 0xFFFFFFFF)

    def close(self):
        pass


class UdpTransport(Transport):
    kind = "sfp"
    transport_id = regmap.CONST["TRANSPORT_SFP"]

    def __init__(self, addr, ctrl_port=None, data_port=None, timeout=0.1, retries=5):
        self.addr = addr
        self.ctrl_port = ctrl_port or regmap.CONST["UDP_CTRL_PORT"]
        self.data_port = data_port or regmap.CONST["UDP_DATA_PORT"]
        self.timeout = timeout
        self.retries = retries
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.connect((addr, self.ctrl_port))
        self.host_ip = self.sock.getsockname()[0]
        self.seq = os.getpid() & 0xFFFF

    def __repr__(self):
        return f"sfp {self.addr}:{self.ctrl_port}"

    def _transact(self, op, addr, count, data=None):
        self.seq = (self.seq + 1) & 0xFFFF
        req = struct.pack("<5I", CTL_MAGIC, (self.seq << 16) | op, addr, count, 0)
        if data:
            req += struct.pack(f"<{len(data)}I", *data)
        for _ in range(self.retries + 1):
            self.sock.send(req)
            deadline = time.monotonic() + self.timeout
            while True:
                left = deadline - time.monotonic()
                if left <= 0 or not select.select([self.sock], [], [], left)[0]:
                    break
                resp = self.sock.recv(65536)
                if len(resp) < 20:
                    continue
                magic, w1, _a, rcount, status = struct.unpack_from("<5I", resp)
                if magic != CTL_MAGIC or (w1 >> 16) != self.seq or (w1 & 0x7F) != op or not (w1 & 0x80):
                    continue
                if status:
                    raise TransportError(f"register access at 0x{addr:08x} failed, status {status}")
                return list(struct.unpack_from(f"<{rcount}I", resp, 20)) if op == OP_READ else []
        raise TransportError(f"no response from KC705 at {self.addr}:{self.ctrl_port}")

    def read_block(self, addr, count):
        out = []
        for i in range(0, count, MAX_WORDS):
            n = min(MAX_WORDS, count - i)
            out += self._transact(OP_READ, addr + 4 * i, n)
        return out

    def write_block(self, addr, words):
        words = list(words)
        for i in range(0, len(words), MAX_WORDS):
            chunk = words[i : i + MAX_WORDS]
            self._transact(OP_WRITE, addr + 4 * i, len(chunk), chunk)

    def open_rx(self, payload_bytes=8192):
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 32 << 20)
        s.bind(("0.0.0.0", 0))
        self.write32(regmap.REGS["XPORT.HOST_IP"][0], struct.unpack(">I", socket.inet_aton(self.host_ip))[0])
        self.write32(regmap.REGS["XPORT.HOST_RX_PORT"][0], s.getsockname()[1])
        self.write32(regmap.REGS["XPORT.UDP_PAYLOAD"][0], min(payload_bytes, 8192))
        return UdpRxLink(s)

    def open_tx(self):
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.bind(("0.0.0.0", 0))
        self.write32(regmap.REGS["XPORT.HOST_IP"][0], struct.unpack(">I", socket.inet_aton(self.host_ip))[0])
        self.write32(regmap.REGS["XPORT.HOST_TX_PORT"][0], s.getsockname()[1])
        window = self.read32(regmap.REGS["TX.FIFO_SIZE"][0]) or 65536
        return UdpTxLink(s, (self.addr, self.data_port), window, min(8160, window // 2) // 48 * 48)

    def close(self):
        self.sock.close()


class UdpRxLink:
    def __init__(self, sock):
        self.sock = sock

    def recv(self, timeout):
        if not select.select([self.sock], [], [], timeout)[0]:
            return None
        return self.sock.recv(65536)

    def close(self):
        self.sock.close()


class UdpTxLink:
    """Credit flow control as in docs/protocol.md: in flight <= credit - bytes sent after credit.seq."""

    def __init__(self, sock, dst, window, max_payload):
        self.sock, self.dst, self.window, self.max_payload = sock, dst, window, max_payload
        self.credit = window
        self.sent = {}

    def _drain(self, timeout):
        while select.select([self.sock], [], [], timeout)[0]:
            timeout = 0
            h = unpack_header(self.sock.recv(256))
            if h["type"] != PKT_CREDIT:
                continue
            for s in [s for s in self.sent if ((s - h["seq"]) & 0xFFFFFFFF) == 0 or ((s - h["seq"]) & 0x80000000)]:
                del self.sent[s]
            self.credit = min(h["credit"], self.window)

    def send(self, pkt, seq, timeout=1.0):
        deadline = time.monotonic() + timeout
        while True:
            self._drain(0)
            if sum(self.sent.values()) + len(pkt) <= self.credit:
                break
            left = deadline - time.monotonic()
            if left <= 0:
                raise TransportError("Tx flow control: no credit from the FPGA")
            self._drain(left)
        self.sock.sendto(pkt, self.dst)
        self.sent[seq] = len(pkt)

    def close(self):
        self.sock.close()


class PcieTransport(Transport):
    kind = "pcie"
    transport_id = regmap.CONST["TRANSPORT_PCIE"]

    def __init__(self, dev="/dev/xdma0", bar_size=0x20000):
        self.dev = dev
        self.fd = os.open(dev + "_user", os.O_RDWR | os.O_SYNC)
        size = os.fstat(self.fd).st_size or bar_size
        self.size = min(size, bar_size)
        self.bar = mmap.mmap(self.fd, self.size, mmap.MAP_SHARED, mmap.PROT_READ | mmap.PROT_WRITE)

    def __repr__(self):
        return f"pcie {self.dev}"

    def _check(self, addr, n):
        if addr % 4 or addr + 4 * n > self.size:
            raise TransportError(f"address 0x{addr:08x} outside the BAR")

    def read_block(self, addr, count):
        self._check(addr, count)
        return [struct.unpack_from("<I", self.bar, addr + 4 * i)[0] for i in range(count)]

    def write_block(self, addr, words):
        words = list(words)
        self._check(addr, len(words))
        for i, w in enumerate(words):
            struct.pack_into("<I", self.bar, addr + 4 * i, w & 0xFFFFFFFF)

    def open_rx(self, payload_bytes=65536):
        self.write32(regmap.REGS["ORX.PKT_BYTES"][0], payload_bytes)
        return PcieRxLink(self.dev + "_c2h_0", payload_bytes + PKT_HDR)

    def open_tx(self):
        return PcieTxLink(self.dev + "_h2c_0")

    def close(self):
        self.bar.close()
        os.close(self.fd)


class PcieRxLink:
    def __init__(self, path, max_pkt):
        self.fd = os.open(path, os.O_RDONLY)
        self.max_pkt = max_pkt

    def recv(self, timeout):
        if not select.select([self.fd], [], [], timeout)[0]:
            return None
        return os.read(self.fd, self.max_pkt)

    def close(self):
        os.close(self.fd)


class PcieTxLink:
    max_payload = 65536

    def __init__(self, path):
        self.fd = os.open(path, os.O_WRONLY)

    def send(self, pkt, seq, timeout=1.0):
        os.write(self.fd, pkt)

    def close(self):
        os.close(self.fd)


def discover(addr="255.255.255.255", ctrl_port=None, wait=0.2, pcie_glob="/dev/xdma*_user"):
    """Returns a list of dicts: transport, addr/dev, serial, fpga_version."""
    found = []
    for user in sorted(glob.glob(pcie_glob)):
        dev = user[: -len("_user")]
        try:
            t = PcieTransport(dev)
            if t.read32(regmap.REGS["SYS.DEVICE_ID"][0]) == regmap.CONST["DEVICE_ID"]:
                dna = t.read32(regmap.REGS["SYS.DNA_LO"][0]) | (t.read32(regmap.REGS["SYS.DNA_HI"][0]) << 32)
                found.append({"transport": "pcie", "dev": dev, "serial": f"{dna:014x}"})
            t.close()
        except OSError:
            pass
    port = ctrl_port or regmap.CONST["UDP_CTRL_PORT"]
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
    try:
        s.sendto(struct.pack("<5I", CTL_MAGIC, (1 << 16) | OP_DISCOVER, 0, 0, 0), (addr, port))
        deadline = time.monotonic() + wait
        while True:
            left = deadline - time.monotonic()
            if left <= 0 or not select.select([s], [], [], left)[0]:
                break
            resp, src = s.recvfrom(1024)
            if len(resp) < 48 or struct.unpack_from("<I", resp)[0] != CTL_MAGIC:
                continue
            d = struct.unpack_from("<7I", resp, 20)
            if d[0] != regmap.CONST["DEVICE_ID"]:
                continue
            found.append({"transport": "sfp", "addr": src[0], "serial": f"{d[3] | (d[4] << 32):014x}",
                          "fpga_version": d[1]})
    except OSError:
        pass
    finally:
        s.close()
    return found
