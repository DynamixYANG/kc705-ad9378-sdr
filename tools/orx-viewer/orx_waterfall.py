#!/usr/bin/env python3
"""KC705 ORx live spectrum + waterfall straight from XDMA C2H (no SoapySDR / cfgd needed).

Drains every packet at full rate (245.76 MSPS = 983 MB/s at decim /2) in a reader thread,
and FFTs a few packets per frame for display. Works with the jesd-bringup firmware.

  orx_waterfall.py [--decim 1] [--lo 2400] [--fft 16384] [--fps 25] [--sim]
"""
import argparse, mmap, os, struct, sys, threading, time
import numpy as np
import pyqtgraph as pg
from pyqtgraph.Qt import QtCore, QtWidgets

ap = argparse.ArgumentParser()
ap.add_argument("--decim", type=int, default=1, help="ORX.DECIM log2: 0=/1 (491.52, too fast for x4), 1=/2 (245.76), 2=/4, 3=/8")
ap.add_argument("--base", type=float, default=491.52e6, help="ORx profile rate before decimation")
ap.add_argument("--lo", type=float, default=0.0, help="RF LO in MHz, only for the axis labels")
ap.add_argument("--fft", type=int, default=16384)
ap.add_argument("--avg", type=int, default=4, help="FFTs averaged per displayed line")
ap.add_argument("--fps", type=float, default=25)
ap.add_argument("--rows", type=int, default=400)
ap.add_argument("--pkt", type=int, default=65536)
ap.add_argument("--rt", type=int, default=50, help="SCHED_FIFO priority for the reader thread (0 = off)")
ap.add_argument("--snap", default="", help="save a PNG of the window here every 5 s, and print the status line")
ap.add_argument("--sim", action="store_true", help="synthetic tone + noise, no hardware")
a = ap.parse_args()
FS = a.base / (1 << a.decim)

XSEL, XSTAT, OCTRL, OSRC, ODEC, OPKT, OOVF, ONUML, ONUMH = 0x1004, 0x1008, 0x4004, 0x4030, 0x4034, 0x4018, 0x4014, 0x4024, 0x4028
st = dict(pkts=0, bytes=0, bad=0, seqerr=0, disc=0, ovf=0, mbps=0.0, rt="off")
latest = []            # packets handed to the GUI
lock = threading.Lock()
stop = threading.Event()

def set_rt():
    if a.rt <= 0: return
    try:
        os.sched_setscheduler(threading.get_native_id(), os.SCHED_FIFO, os.sched_param(a.rt))
        st["rt"] = f"FIFO {a.rt}"
    except PermissionError:
        st["rt"] = "normal (no rtprio permission)"

def reader_hw():
    # orx_drain (C, SCHED_FIFO) drains every packet at full rate and hands us one packet in `every`.
    import subprocess
    every = max(1, int(FS * 4 / a.pkt / (a.fps * a.avg)))
    exe = os.path.join(os.path.dirname(os.path.abspath(__file__)), "orx_drain")
    p = subprocess.Popen([exe, str(a.decim), str(a.pkt), str(every), str(a.rt)], stdout=subprocess.PIPE,
                         stderr=subprocess.PIPE, bufsize=0)
    st["proc"] = p
    first = p.stderr.readline().decode(errors="replace").strip()
    st["rt"] = "FIFO %d" % a.rt if "SCHED_FIFO" in first and "no" not in first else first
    f = p.stdout
    def readn(n):
        out = bytearray()
        while len(out) < n:
            c = f.read(n - len(out))
            if not c: return None
            out += c
        return bytes(out)
    while not stop.is_set():
        hdr = readn(64)
        if hdr is None:
            st["rt"] = "orx_drain 已退出: " + p.stderr.read().decode(errors="replace").strip()[-200:]
            break
        pk, se, di, sk, ov, mb, ln, _ = struct.unpack("<8Q", hdr)
        pay = readn(ln)
        if pay is None: break
        st.update(pkts=pk, seqerr=se, disc=di, bad=sk, ovf=ov, mbps=mb / 1000.0)
        with lock:
            latest.append(pay); del latest[:-64]

def reader_sim():
    set_rt()
    rng = np.random.default_rng(); k = 0; t0 = time.time()
    while not stop.is_set():
        nn = np.arange(k, k + a.pkt // 4); k += a.pkt // 4
        x = 0.3 * np.exp(2j * np.pi * (20e6 + 5e6 * np.sin(time.time())) / FS * nn) + 0.01 * (rng.standard_normal(nn.size) + 1j * rng.standard_normal(nn.size))
        iq = np.empty(2 * nn.size, np.int16); iq[0::2] = x.real * 32767; iq[1::2] = x.imag * 32767
        with lock:
            latest.append(iq.tobytes()); del latest[:-64]
        st["pkts"] += 1; st["bytes"] += a.pkt
        st["mbps"] = st["bytes"] / (time.time() - t0) / 1e6
        time.sleep(0.004)

win_fn = np.blackman(a.fft).astype(np.float32); wsum = win_fn.sum()
app = pg.mkQApp("KC705 ORx")
w = QtWidgets.QWidget(); w.setWindowTitle(f"KC705 ORx 瀑布图  {FS/1e6:.2f} MSPS"); lay = QtWidgets.QVBoxLayout(w)
f = (np.fft.fftshift(np.fft.fftfreq(a.fft, 1 / FS)) / 1e6) + a.lo
spec = pg.PlotWidget(); spec.setLabel("bottom", "MHz"); spec.setLabel("left", "dBFS"); spec.setYRange(-140, 0); spec.showGrid(x=True, y=True, alpha=0.3)
curve = spec.plot(f, np.full(a.fft, -140.0), pen="y"); lay.addWidget(spec, 1)
wfw = pg.PlotWidget(); img = pg.ImageItem(); wfw.addItem(img); lay.addWidget(wfw, 2)
img.setLookupTable(pg.colormap.get("viridis").getLookupTable()); img.setLevels([-130, -30])
water0 = np.full((min(a.fft, 2048), a.rows), -140.0, np.float32); img.setImage(water0, autoLevels=False)
img.setRect(QtCore.QRectF(float(f[0]), 0, float(f[-1] - f[0]), a.rows)); wfw.setXLink(spec); wfw.hideAxis("left")
status = QtWidgets.QLabel(); lay.addWidget(status)
NCOL = min(a.fft, 2048); GRP = a.fft // NCOL
water = np.full((NCOL, a.rows), -140.0, np.float32)
w.resize(1400, 900); w.show()

def tick():
    global water
    with lock:
        pk = latest[:]; latest.clear()
    if pk:
        raw = np.frombuffer(b"".join(pk[-a.avg * max(1, a.fft * 4 // a.pkt):]), np.int16)
        nf = raw.size // (2 * a.fft)
        if nf:
            z = (raw[: nf * 2 * a.fft].astype(np.float32) / 32768.0).view(np.complex64).reshape(nf, a.fft)
            p = (np.abs(np.fft.fft(z * win_fn, axis=1)) ** 2).mean(axis=0) / wsum ** 2
            db = np.fft.fftshift(10 * np.log10(p + 1e-20))
            curve.setData(f, db)
            water = np.roll(water, -1, axis=1); water[:, -1] = db.reshape(NCOL, GRP).max(axis=1)
            img.setImage(water, autoLevels=False)
    exp = FS * 4 / 1e6
    status.setText(f"读取 {st['mbps']:.1f} MB/s (应为 {exp:.1f})   包 {st['pkts']}   seq err {st['seqerr']}   DISCONT {st['disc']}   "
                   f"跳过字节 {st['bad']}   FPGA OVERFLOWS {st['ovf']}   读线程 {st['rt']}")

th = threading.Thread(target=reader_sim if a.sim else reader_hw, daemon=True); th.start()
tm = QtCore.QTimer(); tm.timeout.connect(tick); tm.start(int(1000 / a.fps))
if a.snap:
    def snap():
        w.grab().save(a.snap); print(time.strftime("%H:%M:%S"), status.text(), flush=True)
    ts = QtCore.QTimer(); ts.timeout.connect(snap); ts.start(5000)
def _quit():
    stop.set()
    p = st.get("proc")
    if p: p.terminate(); p.wait(3)
app.aboutToQuit.connect(_quit)
import signal
signal.signal(signal.SIGTERM, lambda *_: app.quit()); signal.signal(signal.SIGINT, lambda *_: app.quit())
_keep = QtCore.QTimer(); _keep.timeout.connect(lambda: None); _keep.start(200)   # let Python see signals
app.exec_() if hasattr(app, "exec_") else app.exec()
