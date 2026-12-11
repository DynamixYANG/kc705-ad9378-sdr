#!/usr/bin/env python3
"""ORx C2H stream test over XDMA: c2h_test.py <src 0 jesd|1 ramp> <decim_log2> <seconds> [pkt_bytes]"""
import mmap, os, struct, sys, time
src, dec, secs = int(sys.argv[1]), int(sys.argv[2]), float(sys.argv[3])
pkt = int(sys.argv[4]) if len(sys.argv) > 4 else 65536
fd = os.open("/dev/xdma0_user", os.O_RDWR | os.O_SYNC)
m = mmap.mmap(fd, 0x20000, mmap.MAP_SHARED, mmap.PROT_READ | mmap.PROT_WRITE)
rd = lambda a: struct.unpack_from("<I", m, a)[0]
def wr(a, v): struct.pack_into("<I", m, a, v)
XSEL, XSTAT, OCTRL, OSTAT, OOVF, OPKT, ONUML, ONUMH, OSRC, ODEC = 0x1004, 0x1008, 0x4004, 0x4010, 0x4014, 0x4018, 0x4024, 0x4028, 0x4030, 0x4034
wr(OCTRL, 0); time.sleep(0.01)
wr(XSEL, 1); wr(OSRC, src); wr(ODEC, dec); wr(OPKT, pkt); wr(ONUML, 0); wr(ONUMH, 0)
wr(OCTRL, 2); rd(OOVF)
c2h = os.open("/dev/xdma0_c2h_0", os.O_RDONLY)
wr(OCTRL, 1)
n = bad = disc = seqerr = rampbad = 0; total = 0; last_seq = None; t0 = time.time(); ramp_next = None
while time.time() - t0 < secs:
    b = os.read(c2h, pkt + 32)
    n += 1; total += len(b)
    w0, w1, seq, ln = struct.unpack_from("<IIII", b, 0)
    if w0 != 0xC7050001 or ln != len(b) - 32: bad += 1; continue
    if w1 & (1 << 19): disc += 1
    if last_seq is not None and seq != (last_seq + 1) & 0xFFFFFFFF: seqerr += 1
    last_seq = seq
    if src == 1 and n % 64 == 1:
        s = struct.unpack_from("<8I", b, 32)
        if any(((s[i+1] - s[i]) & 0xFFFF) != ((s[1] - s[0]) & 0xFFFF) for i in range(7)): rampbad += 1
dt = time.time() - t0
wr(OCTRL, 0)
print(f"src {src} decim /{1<<dec} pkt {pkt}: {n} packets, {total/dt/1e6:.1f} MB/s over {dt:.1f} s, bad hdr {bad}, seq err {seqerr}, DISCONT {disc}, ramp err {rampbad}, OVERFLOWS {rd(OOVF)}, XPORT.STATUS {rd(XSTAT):#x}")
if src == 1: print("first payload words:", [hex(x) for x in struct.unpack_from("<4I", b, 32)])
