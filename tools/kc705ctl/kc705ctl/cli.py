"""kc705ctl command line. Run `kc705ctl -h` or `kc705ctl COMMAND -h`."""
import argparse
import json
import os
import struct
import sys
import time

from . import __version__, regmap
from .device import Device, decode_fields, reg_addr
from . import link as link_mod
from .rpc import STEP_NAME, RpcError, put_str32
from .transport import TransportError, discover

LO = regmap.LO


def parse_freq(s):
    """'2.4e9', '2400M', '915.5MHz', '10k' -> Hz (int)."""
    t = s.strip().lower().replace("hz", "")
    mult = 1
    for suf, m in (("g", 1e9), ("m", 1e6), ("k", 1e3)):
        if t.endswith(suf):
            t, mult = t[:-1], m
            break
    return int(round(float(t) * mult))


def parse_int(s):
    return int(s, 0)


def out(args, data, text=None):
    if args.json:
        print(json.dumps(data, indent=2, sort_keys=True))
    elif text is not None:
        print(text)
    elif isinstance(data, dict):
        w = max((len(k) for k in data), default=0)
        for k, v in data.items():
            print(f"{k:<{w}}  {v}")
    else:
        print(data)


def progress_printer(args):
    if args.json or args.quiet:
        return None
    return lambda step: print(f"  step {step}: {STEP_NAME.get(step, step)}", file=sys.stderr)


# ---------------------------------------------------------------------------------------------- commands

def cmd_discover(args, _dev):
    found = discover(args.addr or "255.255.255.255", args.ctrl_port)
    if args.json:
        out(args, found)
    elif not found:
        print("no KC705 found")
    for d in found if not args.json else []:
        where = d.get("dev") or d.get("addr")
        print(f"{d['transport']:5} {where:20} serial {d['serial']}")


def cmd_info(args, dev):
    d = dev.info()
    try:
        _, v = dev.rpc.call("VERSION")
        d["firmware_version"] = f"{v[0] >> 24}.{(v[0] >> 16) & 0xFF}.{v[0] & 0xFFFF}"
        d["talise_api"] = ".".join(str((v[1] >> s) & 0xFF) for s in (24, 16, 8, 0))
        d["profile"] = dev.rpc.profile_info()["name"]
    except RpcError as e:
        d["firmware"] = str(e)
    out(args, d)


def status_dict(dev):
    rs = decode_fields("SYS.RADIO_STATE", dev.read("SYS.RADIO_STATE"))
    d = {
        "radio": "READY" if rs["READY"] else STEP_NAME.get(rs["STEP"], rs["STEP"]),
        "error": f"code {rs['ERR_CODE']} at {STEP_NAME.get(rs['STEP'], rs['STEP'])}" if rs["ERROR"] else "none",
        "sample_rate": dev.read("SYS.SAMPLE_RATE"),
        "fw_heartbeat": dev.read("SYS.FW_HEARTBEAT"),
    }
    try:
        s = dev.rpc.status()
        d["jesd_tx"] = "linked" if s["jesd_flags"] & 1 else "down"
        d["jesd_orx"] = "linked" if s["jesd_flags"] & 2 else "down"
        d["lo_locked"] = bool(s["lo_locked"] & 1)
        d["temperature_c"] = s["temp_mdegc"] / 1000.0
        if s["err_code"]:
            d["error"] = f"code {s['err_code']} at {STEP_NAME.get(s['err_step'], s['err_step'])}"
    except (RpcError, TransportError) as e:
        d["firmware"] = f"not answering: {e}"
    xs = decode_fields("XPORT.STATUS", dev.read("XPORT.STATUS"))
    d["pcie_link"] = bool(xs["PCIE_UP"])
    d["sfp_link"] = bool(xs["SFP_UP"])
    d["data_path"] = ["none", "pcie", "sfp", "?"][xs["ACTIVE"]] + (" (streaming)" if xs["BUSY"] else "")
    d["orx_overflows"] = dev.read("ORX.OVERFLOWS")
    d["tx_underflows"] = dev.read("TX.UNDERFLOWS")
    d["tx_late"] = dev.read("TX.LATE")
    return d


def cmd_status(args, dev):
    while True:
        out(args, status_dict(dev))
        if not args.watch:
            return
        time.sleep(args.watch)
        print()


def cmd_reg(args, dev):
    if args.op == "read":
        a = reg_addr(args.reg)
        v = dev.t.read32(a)
        name = next((k for k, r in regmap.REGS.items() if r[0] == a), None)
        fields = decode_fields(name, v) if name else {}
        out(args, {"addr": f"0x{a:08x}", "name": name, "value": f"0x{v:08x}", "fields": fields},
            f"{name or ''} 0x{a:08x} = 0x{v:08x}" + ("  " + " ".join(f"{k}={x}" for k, x in fields.items()) if fields else ""))
    elif args.op == "write":
        dev.t.write32(reg_addr(args.reg), parse_int(args.value))
    elif args.op == "dump":
        rows = {}
        for name, (addr, acc, _reset, _f) in regmap.REGS.items():
            if args.reg and not name.startswith(args.reg.upper() + "."):
                continue
            if acc in ("wo", "w1p"):
                continue
            if name.startswith("TIME.") and name.endswith("_HI"):
                continue  # read through the LO latch
            rows[name] = dev.t.read32(addr)
        if args.json:
            out(args, {k: f"0x{v:08x}" for k, v in rows.items()})
        else:
            for k, v in rows.items():
                print(f"0x{regmap.REGS[k][0]:08x}  {k:<24} 0x{v:08x}")


def cmd_init(args, dev):
    a = put_str32(args.profile or "")
    job = dev.rpc.job("INIT", a, timeout=args.timeout, progress=progress_printer(args), wait=not args.no_wait)
    out(args, {"job": job, "status": "started" if args.no_wait else "ready"})


def cmd_reset(args, dev):
    dev.rpc.call("RESET")
    out(args, {"radio": "reset"})


def cmd_profile(args, dev):
    if args.op == "list":
        names = dev.rpc.profile_list()
        active = dev.rpc.profile_info()["name"]
        if args.json:
            out(args, {"profiles": names, "active": active})
        else:
            for n in names:
                i = dev.rpc.profile_info(n)
                print(f"{'*' if n == active else ' '} {n:16} {i['sample_rate'] / 1e6:9.3f} MSPS  Tx BW {i['tx_bw'] / 1e6:6.1f} MHz"
                      f"  ORx BW {i['orx_bw'] / 1e6:6.1f} MHz  lane {i['lane_rate_khz'] / 1e6:.4f} Gb/s")
    elif args.op == "info":
        out(args, dev.rpc.profile_info(args.name or ""))
    elif args.op == "load":
        dev.rpc.job("PROFILE_LOAD", put_str32(args.name), timeout=args.timeout, progress=progress_printer(args))
        out(args, dev.rpc.profile_info())


def _link(args, dev):
    return link_mod.detect(dev.t, args.link)


def _max_log2(dev):
    bit = regmap.REGS["SYS.CAPS"][3]["RESAMP"][0]
    return 3 if (dev.read("SYS.CAPS") >> bit) & 1 else 0


def _rate_label(rate, profile_rate):
    if rate <= 0:
        return "burst only"
    return f"{rate / 1e6:g}" + ("" if rate == profile_rate else f" (/{round(profile_rate / rate)})")


def _use_case_stream(args, dev, u, rate=None):
    """Highest host rate (MSPS) that streams continuously in sc16 for use case u, using FPGA resampling."""
    if rate is None:
        try:
            rate = dev.rpc.profile_info(u["profile"])["sample_rate"]
        except RpcError as e:
            if e.status != regmap.ST["NOT_FOUND"]:
                raise
            # the board lacks the preset's recommended profile; USE_CASE_SET then keeps the active one
            rate = dev.rpc.profile_info()["sample_rate"]
    n_tx = bin(u["tx_mask"]).count("1")
    return link_mod.max_host_rate(_link(args, dev), rate, n_tx, 1 if u["orx_enable"] else 0, _max_log2(dev))


def cmd_link(args, dev):
    """Host link capacity and the highest sc16 host rate per use case and profile (FPGA interpolation /
    decimation by 1, 2, 4 or 8 keeps the converters at the profile rate)."""
    l = _link(args, dev)
    profiles = [dev.rpc.profile_info(n) for n in dev.rpc.profile_list()]
    table = {}
    for n in dev.rpc.use_case_list():
        u = dev.rpc.use_case_info(n)
        table[n] = {p["name"]: _use_case_stream(args, dev, u, p["sample_rate"]) for p in profiles}
    if args.json:
        out(args, {"link": l, "max_host_rate": table})
        return
    print(f"host link: {l['desc']} ({l['how']}), {l['bytes_per_sec'] / 1e9:.2f} GB/s per direction for samples")
    print("highest continuous sc16 host rate, MSPS (/N = FPGA rate conversion; DDR3 bursts run at the profile rate):")
    print(f"  {'':16}" + "".join(f"{p['name']:>18}" for p in profiles))
    for n, row in table.items():
        print(f"  {n:16}" + "".join(f"{_rate_label(row[p['name']], p['sample_rate']):>18}" for p in profiles))


RATE_LOG2 = {1: 0, 2: 1, 4: 2, 8: 3}


def cmd_rate(args, dev):
    """FPGA rate conversion between the profile rate and the host: Tx interpolation, ORx decimation."""
    if args.tx is not None or args.orx is not None:
        if not _max_log2(dev):
            raise SystemExit("this FPGA image has no rate conversion (SYS.CAPS.RESAMP)")
        if args.tx is not None:
            dev.write("TX.INTERP", RATE_LOG2[args.tx])
        if args.orx is not None:
            dev.write("ORX.DECIM", RATE_LOG2[args.orx])
    fs = dev.rpc.profile_info()["sample_rate"]
    ti, od = 1 << (dev.read("TX.INTERP") & 3), 1 << (dev.read("ORX.DECIM") & 3)
    d = {"profile_rate": fs, "tx_interp": ti, "orx_decim": od, "tx_host_rate": fs / ti, "orx_host_rate": fs / od}
    out(args, d, f"profile {fs / 1e6:g} MSPS  Tx host {fs / ti / 1e6:g} MSPS (x{ti} in FPGA)"
                 f"  ORx host {fs / od / 1e6:g} MSPS (/{od} in FPGA)")


def _use_case_line(u, active, stream=None):
    tx = "+".join(f"Tx{i + 1}" for i in range(2) if u["tx_mask"] & (1 << i)) or "no Tx"
    orx = ("ORx on " + ("AUX LO" if u["orx_lo"] == "aux" else "Tx LO")) if u["orx_enable"] else "no ORx"
    return (f"{'*' if u['name'] == active else ' '} {u['name']:16} {tx:8} {orx:15} profile {u['profile']:14}"
            f" init 0x{u['init_cal_mask']:05x} track 0x{u['track_cal_mask']:02x}"
            + ("" if stream is None else f"  stream <= {stream / 1e6:g} MSPS sc16" if stream else "  burst only"))


def cmd_use_case(args, dev):
    """Use case presets: Tx / ORx enables, ORx LO source, calibration masks, recommended profile."""
    if args.op == "list":
        names = dev.rpc.use_case_list()
        active = dev.rpc.use_case_info()["name"]
        infos = [dev.rpc.use_case_info(n) for n in names]
        for u in infos:
            u["max_host_rate"] = _use_case_stream(args, dev, u)
        if args.json:
            out(args, {"use_cases": infos, "active": active})
        else:
            for u in infos:
                print(_use_case_line(u, active, u["max_host_rate"]))
    elif args.op == "info":
        out(args, dev.rpc.use_case_info(args.name or ""))
    elif args.op == "set":
        if not args.name:
            raise SystemExit("use-case set needs a name (see 'use-case list')")
        dev.rpc.job("USE_CASE_SET", put_str32(args.name) + put_str32(args.profile or ""), timeout=args.timeout,
                    progress=progress_printer(args))
        out(args, {"use_case": dev.rpc.use_case_info(), "profile": dev.rpc.profile_info()["name"]})


def cmd_lo(args, dev):
    which = LO["AUX_LO"] if args.aux else LO["RF_PLL"]
    if args.freq is not None:
        hz = parse_freq(args.freq)
        dev.rpc.call("SET_LO", [which, hz & 0xFFFFFFFF, hz >> 32])
    _, w = dev.rpc.call("GET_LO", [which])
    _, lk = dev.rpc.call("LO_LOCKED")
    hz = w[0] | (w[1] << 32)
    out(args, {"lo": "aux" if args.aux else "rf_pll", "freq_hz": hz, "locked": bool(lk[0] & (1 << which))},
        f"{'AUX' if args.aux else 'RF'} LO {hz / 1e6:.6f} MHz, {'locked' if lk[0] & (1 << which) else 'NOT locked'}")


def cmd_tx_atten(args, dev):
    if args.db is not None:
        dev.rpc.call("SET_TX_ATTEN", [args.chan, int(round(args.db * 1000))])
    _, w = dev.rpc.call("GET_TX_ATTEN", [args.chan])
    out(args, {"chan": args.chan, "atten_db": w[0] / 1000.0}, f"Tx{args.chan + 1} attenuation {w[0] / 1000.0:.2f} dB")


def cmd_orx_gain(args, dev):
    if args.index is not None:
        dev.rpc.call("SET_ORX_GAIN", [args.chan, args.index])
    _, w = dev.rpc.call("GET_ORX_GAIN", [args.chan])
    db = struct.unpack("<i", struct.pack("<I", w[1]))[0] / 1000.0
    out(args, {"chan": args.chan, "index": w[0], "gain_db": db}, f"ORx{args.chan + 1} gain index {w[0]} ({db:+.1f} dB)")


def cmd_orx_input(args, dev):
    """AD9378-2: one ORx path, fed from ORx1 or ORx2."""
    if args.input is not None:
        dev.rpc.job("ORX_SELECT", [args.input - 1], timeout=args.timeout)
    _, w = dev.rpc.call("ORX_INPUT")
    out(args, {"orx_input": w[0] + 1, "live_switch": bool(w[1])},
        f"ORx input: ORx{w[0] + 1} ({'switches live' if w[1] else 'fixed at init in this profile, changing it re-initialises the radio'})")


def cmd_ranges(args, dev):
    out(args, dev.rpc.ranges())


# Talise init calibrations (taliseInitCalibrations_t, user guide v4.11 Table 70), same names as the
# jesd-bringup console `initcal` / `cal` commands
INIT_CALS = {
    "txbbf": 0x00001, "adctuner": 0x00002, "tia": 0x00004, "dcoffset": 0x00008, "txattdelay": 0x00010,
    "flash": 0x00040, "pathdelay": 0x00080, "txlolint": 0x00100, "txlolext": 0x00200, "txqec": 0x00400,
    "lbrxlodelay": 0x00800, "lbrxqec": 0x01000, "orxlodelay": 0x10000, "orxqec": 0x20000, "txdac": 0x40000,
    "adcstitch": 0x80000,
}
# Talise tracking calibrations (taliseTrackingCalibrations_t)
TRACK_CALS = {"orx1qec": 0x04, "orx2qec": 0x08, "tx1lol": 0x10, "tx2lol": 0x20, "tx1qec": 0x40, "tx2qec": 0x80}
INIT_CALS_DEFAULT = 0xFFFFFFFF  # CAL_INIT_MASK_SET: back to the use case default


def parse_mask(s, names, current=0):
    """'0x400', 'txqec,txlolint', 'none', 'all', '+txlolext' / '-tia' or '~tia' (edit current), 'default' (None).
    '~' is the same as '-' and avoids `--` on the command line."""
    t = s.strip().lower().replace("~", "-")
    if t == "default":
        return None
    try:
        return int(t, 0)
    except ValueError:
        pass
    if t == "none":
        return 0
    if t == "all":
        return sum(names.values())
    mask = current if t[0] in "+-" else 0
    for tok in t.replace("+", ",+").replace("-", ",-").split(","):
        if not tok:
            continue
        op, name = (tok[0], tok[1:]) if tok[0] in "+-" else ("+", tok)
        if name not in names:
            raise ValueError(f"unknown calibration '{name}' (known: {', '.join(names)})")
        mask = mask | names[name] if op == "+" else mask & ~names[name]
    return mask


def mask_names(mask, names):
    return [n for n, b in names.items() if mask & b]


def fmt_mask(mask, names):
    return {"mask": f"0x{mask:05x}", "cals": mask_names(mask, names)}


def track_status(dev, mask):
    res = {}
    for name, bit in TRACK_CALS.items():
        if not mask & bit:
            continue
        _, w = dev.rpc.call("TRACK_CAL_STATUS", [bit])
        d = {"error": w[0], "percent": w[1], "iterations": w[3], "updates": w[4], "pending": bool(w[5] & bit)}
        d["self_check_irr_db" if "orx" in name else "metric"] = w[2]
        res[name] = d
    return res


def cmd_cal(args, dev):
    """init-mask: init cals for the next init; run: one-shot (manual) init cals now; track: online tracking."""
    op = args.op
    if op == "names":
        out(args, {"init": {n: f"0x{b:05x}" for n, b in INIT_CALS.items()},
                   "track": {n: f"0x{b:02x}" for n, b in TRACK_CALS.items()}})
        return
    if op == "init-mask":
        if args.mask is not None:
            _, cur = dev.rpc.call("CAL_INIT_MASK_GET")
            m = parse_mask(args.mask, INIT_CALS, cur[0])
            dev.rpc.call("CAL_INIT_MASK_SET", [INIT_CALS_DEFAULT if m is None else m])
        _, w = dev.rpc.call("CAL_INIT_MASK_GET")
        out(args, fmt_mask(w[0], INIT_CALS))
        return
    if op == "run":
        if args.mask is None:
            raise ValueError("cal run needs a mask, e.g. txqec,txlolint,orxqec (see `cal names`)")
        m = parse_mask(args.mask, INIT_CALS)
        if m is None:
            _, w = dev.rpc.call("CAL_INIT_MASK_GET")
            m = w[0]
        # Talise stops the radio for init cals; the firmware restores Tx / ORx afterwards
        dev.rpc.job("CAL_RUN", [m], timeout=args.timeout)
        op = "status"
    if op == "status":
        _, w = dev.rpc.call("CAL_STATUS")
        _, im = dev.rpc.call("CAL_INIT_MASK_GET")
        _, tm = dev.rpc.call("TRACK_CAL_GET")
        out(args, {"init_cals_done": f"0x{w[0]:08x}", "init_cal_errors": f"0x{w[1]:08x}",
                   "init_cals_done_names": mask_names(w[0], INIT_CALS),
                   "init_cal_mask_next": f"0x{im[0]:05x}", "tracking_cals": f"0x{tm[0]:08x}",
                   "tracking": track_status(dev, tm[0])})
        return
    if op == "track":
        if args.mask is not None:
            _, cur = dev.rpc.call("TRACK_CAL_GET")
            m = parse_mask(args.mask, TRACK_CALS, cur[0])
            dev.rpc.call("TRACK_CAL_ENABLE", [0xFC if m is None else m])
        if args.window_ms:
            # Tx QEC / Tx LOL tracking only runs while the ORx enable is low
            for _ in range(args.windows):
                dev.rpc.job("TRACK_CAL_RUN_WINDOW", [args.window_ms], timeout=args.timeout)
        _, w = dev.rpc.call("TRACK_CAL_GET")
        out(args, {"tracking_cals": f"0x{w[0]:08x}", "names": mask_names(w[0], TRACK_CALS),
                   "status": track_status(dev, w[0])})



def cmd_jesd(args, dev):
    if args.op == "status":
        _, w = dev.rpc.call("JESD_STATUS")
        names = {0: "down", 1: "CGS", 2: "ILAS", 3: "DATA"}
        out(args, {"fpga_tx": names.get(w[0], w[0]), "fpga_rx": names.get(w[1], w[1]),
                   "ad9378_deframer": f"0x{w[2]:02x}", "ad9378_framer": f"0x{w[3]:02x}", "lanes": f"0x{w[4]:x}"})
    elif args.op == "prbs":
        d = {"tx": 0, "orx": 1}[args.dir]
        dev.rpc.job("JESD_PRBS", [d, args.order, args.ms], timeout=args.ms / 1000 + 30)
        _, w = dev.rpc.call("JESD_PRBS_RESULT")
        out(args, {f"lane{i}_errors": e for i, e in enumerate(w)})
    elif args.op == "relink":
        dev.rpc.job("JESD_RELINK", timeout=args.timeout, progress=progress_printer(args))
        out(args, {"jesd": "relinked"})
    elif args.op == "eyescan":
        d = {"tx": 0, "orx": 1}[args.dir]
        dev.rpc.job("XCVR_EYESCAN", [d, args.lane], timeout=args.timeout)
        out(args, {"eyescan": "done"})


def cmd_temp(args, dev):
    _, w = dev.rpc.call("TEMPERATURE")
    t = struct.unpack("<i", struct.pack("<I", w[0]))[0] / 1000.0
    out(args, {"temperature_c": t}, f"{t:.1f} C")


def cmd_clk(args, dev):
    if args.op == "select":
        dev.rpc.call("CLK_SELECT", [regmap.CLK["EXTERNAL_10M"] if args.source == "external" else regmap.CLK["INTERNAL"]])
    _, w = dev.rpc.call("CLK_STATUS")
    out(args, {"source": "external" if w[0] else "internal", "ad9528_locked": bool(w[1] & 1), "si5324_locked": bool(w[1] & 2)})


def cmd_gpio(args, dev):
    dev.rpc.call("GPIO_SET", [parse_int(args.mask), parse_int(args.value)])


def cmd_transport(args, dev):
    if args.sel:
        dev.write("XPORT.SEL", {"none": 0, "pcie": 1, "sfp": 2}[args.sel])
    out(args, {"transport_sel": ["none", "pcie", "sfp", "?"][dev.read("XPORT.SEL") & 3]})


def cmd_time(args, dev):
    if args.op == "set":
        dev.t.write64(regmap.REGS["TIME.SET_LO"][0], parse_int(args.ticks))
        f = regmap.REGS["TIME.CTRL"][3]
        dev.write("TIME.CTRL", 1 << (f["SET_NEXT_PPS"][0] if args.pps else f["SET_NOW"][0]))
    t = dev.t.read64(regmap.REGS["TIME.NOW_LO"][0])
    fs = dev.read("SYS.SAMPLE_RATE") or 1
    out(args, {"ticks": t, "seconds": t / fs}, f"{t} ticks ({t / fs:.6f} s)")


def _mask(chans):
    m = 0
    for c in chans.split(","):
        m |= 1 << int(c)
    return m


def cmd_burst(args, dev):
    if args.op == "load":
        data = open(args.file, "rb").read()
        if args.file.endswith((".cf32", ".fc32")):
            n = len(data) // 4
            f = struct.unpack(f"<{n}f", data[: 4 * n])
            data = struct.pack(f"<{n}h", *(max(-32768, min(32767, int(round(x * 32768)))) for x in f))
        n = dev.burst_load(data, _mask(args.chans))
        out(args, {"loaded_bytes": n})
    elif args.op == "arm":
        trig = None if args.trig is None else parse_int(args.trig)
        dev.burst_arm(trig, args.repeat, args.capture, _mask(args.chans), play=not args.no_play)
        out(args, {"armed": True, "trigger": trig if trig is not None else "now"})
    elif args.op == "status":
        st = decode_fields("BURST.STATUS", dev.read("BURST.STATUS"))
        out(args, {k.lower(): v for k, v in st.items()})
    elif args.op == "wait":
        out(args, {k.lower(): v for k, v in dev.burst_wait(args.timeout).items()})
    elif args.op == "readback":
        first, mask, fmt, data = dev.burst_readback(args.timeout)
        with open(args.file, "wb") as f:
            f.write(data)
        out(args, {"file": args.file, "bytes": len(data), "first_timestamp": first, "chan_mask": mask,
                   "format": "sc12" if fmt else "sc16"})
    elif args.op == "abort":
        dev.write("BURST.CTRL", 1 << regmap.REGS["BURST.CTRL"][3]["ABORT"][0])


# ---------------------------------------------------------------------------------------------- parser

def build_parser():
    p = argparse.ArgumentParser(prog="kc705ctl", description="KC705 + AD9378 configuration tool")
    p.add_argument("--version", action="version", version=f"kc705ctl {__version__}")
    p.add_argument("--addr", default=os.environ.get("KC705_ADDR"), help="FPGA IP for the SFP/UDP path (default 192.168.10.2)")
    p.add_argument("--pcie", default=os.environ.get("KC705_PCIE"), metavar="DEV", help="XDMA device prefix, e.g. /dev/xdma0")
    p.add_argument("--ctrl-port", type=int, default=None)
    p.add_argument("--data-port", type=int, default=None)
    p.add_argument("--json", action="store_true", help="machine-readable output")
    p.add_argument("--link", default=os.environ.get("KC705_LINK"), metavar="SPEC",
                   help="override host link detection: pcie:<gen>:<width> or sfp:<Mb/s>")
    p.add_argument("-q", "--quiet", action="store_true")
    sub = p.add_subparsers(dest="cmd", required=True)

    def add(name, fn, help_):
        s = sub.add_parser(name, help=help_)
        s.set_defaults(fn=fn)
        return s

    add("discover", cmd_discover, "find boards on PCIe and the network").set_defaults(no_device=True)
    add("info", cmd_info, "FPGA / firmware versions and capabilities")
    s = add("status", cmd_status, "radio bring-up state, JESD links, counters")
    s.add_argument("--watch", type=float, metavar="SEC")
    s = add("reg", cmd_reg, "register access by name (SYS.SCRATCH) or address")
    s.add_argument("op", choices=["read", "write", "dump"])
    s.add_argument("reg", nargs="?")
    s.add_argument("value", nargs="?")
    s = add("init", cmd_init, "full radio bring-up (clocks, Talise, ARM, PLL, cals, JESD)")
    s.add_argument("--profile")
    s.add_argument("--no-wait", action="store_true")
    s.add_argument("--timeout", type=float, default=120)
    add("reset", cmd_reset, "hold the AD9378 in reset")
    s = add("profile", cmd_profile, "list / show / load Talise profiles")
    s.add_argument("op", choices=["list", "info", "load"])
    s.add_argument("name", nargs="?")
    s.add_argument("--timeout", type=float, default=120)
    add("link", cmd_link, "host link capacity and the highest streaming host rate per use case / profile")
    s = add("rate", cmd_rate, "show / set FPGA Tx interpolation and ORx decimation (host rate = profile rate / N)")
    s.add_argument("--tx", type=int, choices=[1, 2, 4, 8], help="Tx interpolation factor")
    s.add_argument("--orx", type=int, choices=[1, 2, 4, 8], help="ORx decimation factor")
    s = add("use-case", cmd_use_case, "list / show / set use case presets (re-initialises the radio)")
    s.add_argument("op", choices=["list", "info", "set"])
    s.add_argument("name", nargs="?")
    s.add_argument("--profile", help="override the preset's recommended profile")
    s.add_argument("--timeout", type=float, default=120)
    s = add("lo", cmd_lo, "get or set the LO frequency")
    s.add_argument("freq", nargs="?", help="e.g. 2.4G, 915M, 3500000000")
    s.add_argument("--aux", action="store_true", help="ORx auxiliary LO")
    s = add("tx-atten", cmd_tx_atten, "get or set Tx attenuation (dB, 0.05 dB steps)")
    s.add_argument("chan", type=int, choices=[0, 1])
    s.add_argument("db", type=float, nargs="?")
    s = add("orx-input", cmd_orx_input, "get or set the ORx input (1 or 2) of the single ORx path")
    s.add_argument("input", type=int, nargs="?", choices=[1, 2])
    s.add_argument("--timeout", type=float, default=120)
    s = add("orx-gain", cmd_orx_gain, "get or set ORx gain table index of ORx input chan (0 = ORx1, 1 = ORx2)")
    s.add_argument("chan", type=int, choices=[0, 1])
    s.add_argument("index", type=int, nargs="?")
    add("ranges", cmd_ranges, "gain / attenuation / LO ranges of the loaded profile")
    s = add("cal", cmd_cal, "calibrations: init-mask (for next init), run (one-shot now), track (online), "
            "status, names. Masks: hex or names joined by ',' (txqec,txlolint,orxqec), +name / ~name add to / "
            "remove from the current mask, none, all, default")
    s.add_argument("op", choices=["names", "init-mask", "run", "status", "track"])
    s.add_argument("mask", nargs="?")
    s.add_argument("--window-ms", type=int, default=0,
                   help="track: drop ORx enable for this long so Tx QEC / LOL tracking can run")
    s.add_argument("--windows", type=int, default=1, help="track: number of ORx-off windows")
    s.add_argument("--timeout", type=float, default=120)
    s = add("jesd", cmd_jesd, "JESD204B link status and tests")
    s.add_argument("op", choices=["status", "prbs", "relink", "eyescan"])
    s.add_argument("--dir", choices=["tx", "orx"], default="orx")
    s.add_argument("--order", type=int, choices=[7, 15, 31], default=31)
    s.add_argument("--ms", type=int, default=1000)
    s.add_argument("--lane", type=int, default=0)
    s.add_argument("--timeout", type=float, default=120)
    add("temp", cmd_temp, "AD9378 die temperature")
    s = add("clk", cmd_clk, "reference clock status / selection")
    s.add_argument("op", choices=["status", "select"])
    s.add_argument("source", nargs="?", choices=["internal", "external"])
    s = add("gpio", cmd_gpio, "set AD9378 GPIO pins")
    s.add_argument("mask")
    s.add_argument("value")
    s = add("transport", cmd_transport, "show / select the data path owner")
    s.add_argument("sel", nargs="?", choices=["none", "pcie", "sfp"])
    s = add("time", cmd_time, "hardware sample counter")
    s.add_argument("op", choices=["get", "set"])
    s.add_argument("ticks", nargs="?", default="0")
    s.add_argument("--pps", action="store_true", help="apply at the next PPS edge")
    s = add("burst", cmd_burst, "DDR3 burst mode: load, arm, wait, readback")
    s.add_argument("op", choices=["load", "arm", "status", "wait", "readback", "abort"])
    s.add_argument("file", nargs="?", help="waveform (.cs16/.cf32, channel-interleaved) or capture output")
    s.add_argument("--chans", default="0,1")
    s.add_argument("--trig", help="trigger time in samples (default: now)")
    s.add_argument("--repeat", type=int, default=1)
    s.add_argument("--capture", type=int, default=0, metavar="SAMPLES")
    s.add_argument("--no-play", action="store_true")
    s.add_argument("--timeout", type=float, default=10)
    return p


def main(argv=None):
    args = build_parser().parse_args(argv)
    try:
        dev = None
        if not getattr(args, "no_device", False):
            dev = Device.open(args.addr, args.pcie, args.ctrl_port, args.data_port)
        args.fn(args, dev)
        return 0
    except (RpcError, TransportError, KeyError, ValueError, OSError) as e:
        print(f"kc705ctl: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
