"""Host link capacity and continuous-stream fit. Same model as host/libkc705/src/Link.cpp.

DDR3 burst playback / capture does not use the host link while it runs, so it is never limited here.
"""
import ipaddress
import os
import socket
import struct

PCIE_EFFICIENCY = 0.80  # usable share of raw PCIe for XDMA streaming
PKT_HDR = 32
UDP_PAYLOAD = 8192
ETH_OVERHEAD = 66  # preamble/SFD 8 + IFG 12 + Ethernet 14 + FCS 4 + IPv4 20 + UDP 8
BYTES_PER_SAMPLE = {"sc16": 4, "sc12": 3}


def pcie_link(gen, width, how="detected"):
    per_lane = 500e6 if gen >= 2 else 250e6
    bps = per_lane * width * PCIE_EFFICIENCY
    return {"kind": "pcie", "desc": f"PCIe Gen{gen} x{width}", "how": how, "bytes_per_sec": bps}


def sfp_link(mbps, how="detected"):
    eff = UDP_PAYLOAD / (UDP_PAYLOAD + PKT_HDR + ETH_OVERHEAD)
    m = min(mbps, 10000)
    return {"kind": "sfp", "desc": f"10GbE, host NIC {mbps} Mb/s", "how": how, "bytes_per_sec": m * 1e6 / 8 * eff}


def _read(path):
    try:
        with open(path) as f:
            return f.read().strip()
    except OSError:
        return ""


def _route_iface(ip):
    try:
        a = struct.unpack("<I", socket.inet_aton(ip))[0]
    except OSError:
        return ""
    best, best_len = "", -1
    for line in _read("/proc/net/route").splitlines()[1:]:
        f = line.split()
        if len(f) < 8:
            continue
        dest, mask = int(f[1], 16), int(f[7], 16)
        if (a & mask) == (dest & mask) and bin(mask).count("1") > best_len:
            best, best_len = f[0], bin(mask).count("1")
    return best


def parse_override(s):
    p = s.split(":")
    if p[0] == "pcie" and len(p) == 3 and p[1] in ("1", "2") and 1 <= int(p[2]) <= 8:
        return pcie_link(int(p[1]), int(p[2]), "set by --link")
    if p[0] == "sfp" and len(p) == 2 and int(p[1]) > 0:
        return sfp_link(int(p[1]), "set by --link")
    raise ValueError(f"--link must be pcie:<gen>:<width> or sfp:<Mb/s>, got {s!r}")


def detect(transport, override=None):
    if override:
        return parse_override(override)
    if transport.kind == "pcie":
        name = os.path.basename(transport.dev)
        base = f"/sys/class/xdma/{name}_user/device/"
        sp, w = _read(base + "current_link_speed"), _read(base + "current_link_width")
        if sp and w:
            return pcie_link(2 if float(sp.split()[0]) >= 5.0 else 1, int(w))
        return pcie_link(2, 8, "assumed")
    ifn = _route_iface(transport.addr)
    try:
        mbps = int(_read(f"/sys/class/net/{ifn}/speed")) if ifn else -1
    except ValueError:
        mbps = -1
    if mbps > 0:
        l = sfp_link(mbps)
        l["desc"] += f" ({ifn})"
        return l
    return sfp_link(10000, "assumed")


def max_host_rate(link, profile_rate, n_tx, n_orx, max_log2=3, fmt="sc16"):
    """Highest host rate profile_rate / 2**n (n <= max_log2, FPGA interpolation / decimation) at which n_tx Tx and
    n_orx ORx streams fit the link in fmt; 0 when none does (DDR3 burst only)."""
    cap = link["bytes_per_sec"]
    n = max(n_tx, n_orx)
    for k in range(max_log2 + 1):
        r = profile_rate / (1 << k)
        if r * BYTES_PER_SAMPLE[fmt] * n <= cap:
            return r
    return 0
