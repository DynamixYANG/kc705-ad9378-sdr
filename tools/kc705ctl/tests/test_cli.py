import json
import struct

from kc705ctl.cli import main, parse_freq


def run(capsys, *argv):
    rc = main(list(argv))
    cap = capsys.readouterr()
    return rc, cap.out, cap.err


def js(capsys, conn, *argv):
    rc, o, e = run(capsys, *conn, "--json", *argv)
    assert rc == 0, e
    return json.loads(o) if o.strip() else None


def test_parse_freq():
    assert parse_freq("2.4G") == 2400000000
    assert parse_freq("915.5MHz") == 915500000
    assert parse_freq("10k") == 10000
    assert parse_freq("3500000000") == 3500000000


def test_info_status(capsys, sim):
    d = js(capsys, sim, "info")
    assert d["protocol"] == "1.0"
    assert d["talise_api"] == "0.0.0.0"  # the simulator reports no Talise API
    assert d["profile"] == "sim_1m92"
    s = js(capsys, sim, "status")
    assert s["radio"] == "READY"
    assert s["jesd_orx"] == "linked"
    assert s["error"] == "none"


def test_discover(capsys, sim):
    rc, o, _ = run(capsys, "--ctrl-port", sim[3], "--addr", "127.0.0.1", "discover")
    assert rc == 0 and "sfp" in o and "127.0.0.1" in o


def test_registers(capsys, sim):
    assert run(capsys, *sim, "reg", "write", "SYS.SCRATCH", "0xC0FFEE")[0] == 0
    r = js(capsys, sim, "reg", "read", "sys.scratch")
    assert r["value"] == "0x00c0ffee"
    r = js(capsys, sim, "reg", "read", "SYS.CAPS")
    assert r["fields"]["NUM_ORX"] == 1  # AD9378-2: one ORx path
    d = js(capsys, sim, "reg", "dump", "SYS")
    assert d["SYS.DEVICE_ID"] == "0x4b373035"
    assert run(capsys, *sim, "reg", "read", "NOPE.X")[0] == 1


def test_lo_gain_cal(capsys, sim):
    assert js(capsys, sim, "lo", "3.5G")["freq_hz"] == 3500000000
    assert js(capsys, sim, "lo")["locked"] is True
    assert js(capsys, sim, "tx-atten", "1", "7.33")["atten_db"] == 7.3
    g = js(capsys, sim, "orx-gain", "0", "241")
    assert g["index"] == 241 and g["gain_db"] == -7.0
    assert js(capsys, sim, "cal", "track", "0x0c")["tracking_cals"] == "0x0000000c"
    assert js(capsys, sim, "cal", "run", "0x400")["init_cal_errors"] == "0x00000000"
    rc, _, err = run(capsys, *sim, "lo", "10")
    assert rc == 1 and "BAD_ARG" in err


def test_parse_mask():
    from kc705ctl.cli import INIT_CALS, TRACK_CALS, parse_mask
    assert parse_mask("0x400", INIT_CALS) == 0x400
    assert parse_mask("txqec,txlolint", INIT_CALS) == 0x500
    assert parse_mask("+txlolext", INIT_CALS, 0x500) == 0x700
    assert parse_mask("-txqec+orxqec", INIT_CALS, 0x500) == 0x20100
    assert parse_mask("default", INIT_CALS) is None
    assert parse_mask("all", TRACK_CALS) == 0xFC
    assert parse_mask("none", TRACK_CALS) == 0
    try:
        parse_mask("txqecc", INIT_CALS)
        assert False
    except ValueError as e:
        assert "txqecc" in str(e)


def test_cal_init_manual_tracking(capsys, sim):
    # init cal mask for the next init: named edit, then back to default
    d = js(capsys, sim, "cal", "init-mask", "~txqec~txlolint")
    assert "txqec" not in d["cals"] and "txlolint" not in d["cals"] and "orxqec" in d["cals"]
    assert js(capsys, sim, "cal", "init-mask", "+txlolext")["cals"].count("txlolext") == 1
    default = js(capsys, sim, "cal", "init-mask", "default")
    assert "txqec" in default["cals"] and "txlolext" not in default["cals"]
    # manual one-shot cal by name
    s = js(capsys, sim, "cal", "run", "txqec,txlolint,orxqec")
    assert s["init_cal_errors"] == "0x00000000"
    assert {"txqec", "txlolint", "orxqec"} <= set(s["init_cals_done_names"])
    # online tracking: Tx cals stay pending until an ORx-off window
    t = js(capsys, sim, "cal", "track", "tx1qec,tx1lol,orx1qec")
    assert t["tracking_cals"] == "0x00000054"
    assert t["status"]["tx1qec"]["pending"] and t["status"]["tx1qec"]["iterations"] == 0
    assert t["status"]["orx1qec"]["self_check_irr_db"] == 70
    t = js(capsys, sim, "cal", "track", "--window-ms", "1000", "--windows", "2")
    assert t["status"]["tx1qec"]["iterations"] > 0 and not t["status"]["tx1lol"]["pending"]
    assert t["status"]["tx1qec"]["percent"] == 100
    assert js(capsys, sim, "cal", "track", "--", "-orx1qec")["names"] == ["tx1lol", "tx1qec"]
    st = js(capsys, sim, "cal", "status")
    assert set(st["tracking"]) == {"tx1lol", "tx1qec"}
    assert js(capsys, sim, "cal", "track", "none")["tracking_cals"] == "0x00000000"
    assert "txqec" in js(capsys, sim, "cal", "names")["init"]
    rc, _, err = run(capsys, *sim, "cal", "run", "bogus")
    assert rc == 1 and "bogus" in err


def test_profiles_and_init(capsys, sim):
    d = js(capsys, sim, "profile", "list")
    assert "tx491_orx491" in d["profiles"] and d["active"] == "sim_1m92"
    assert "tx122_orx122" not in d["profiles"]
    assert js(capsys, sim, "profile", "load", "tx245_orx245")["sample_rate"] == 245760000
    assert js(capsys, sim, "status")["sample_rate"] == 245760000
    assert js(capsys, sim, "init", "--profile", "sim_1m92")["status"] == "ready"
    rc, o, _ = run(capsys, *sim, "profile", "list")
    assert rc == 0 and "* sim_1m92" in o


def test_jesd(capsys, sim):
    assert js(capsys, sim, "jesd", "status")["fpga_rx"] == "DATA"
    assert js(capsys, sim, "jesd", "prbs", "--dir", "orx", "--ms", "10") == {f"lane{i}_errors": 0 for i in range(4)}
    rc, _, err = run(capsys, *sim, "jesd", "eyescan")
    assert rc == 1 and "NOT_SUPPORTED" in err
    assert js(capsys, sim, "jesd", "relink")["jesd"] == "relinked"


def test_misc(capsys, sim):
    assert js(capsys, sim, "temp")["temperature_c"] == 45.0
    assert js(capsys, sim, "clk", "select", "external")["source"] == "external"
    assert js(capsys, sim, "transport", "sfp")["transport_sel"] == "sfp"
    t = js(capsys, sim, "time", "set", "1000000")
    assert 1000000 <= t["ticks"] < 1000000 + 1920000


def test_burst_roundtrip(capsys, sim, tmp_path):
    wf = tmp_path / "w.cs16"
    n = 2000
    with open(wf, "wb") as f:
        for t in range(n):
            f.write(struct.pack("<hhhh", t, -t, 3 * t, 5))
    assert js(capsys, sim, "reg", "write", "ORX.SRC", "2") is None  # digital loopback in the model
    assert js(capsys, sim, "burst", "load", str(wf))["loaded_bytes"] == n * 8
    js(capsys, sim, "burst", "arm", "--capture", str(n + 16))
    assert js(capsys, sim, "burst", "wait")["done"] == 1
    cap = tmp_path / "cap.cs16"
    r = js(capsys, sim, "burst", "readback", str(cap))
    assert r["chan_mask"] == 1 and r["format"] == "sc16"  # one ORx stream: loopback of Tx1
    data = cap.read_bytes()
    vals = struct.unpack(f"<{len(data) // 2}h", data)
    for t in range(n):
        assert vals[2 * t : 2 * t + 2] == (t, -t)


def test_orx_input(capsys, sim):
    d = js(capsys, sim, "orx-input")
    assert d == {"orx_input": 1, "live_switch": True}
    assert js(capsys, sim, "orx-input", "2")["orx_input"] == 2
    js(capsys, sim, "profile", "load", "tx491_orx491")
    d = js(capsys, sim, "orx-input")
    assert d == {"orx_input": 2, "live_switch": False}
    assert js(capsys, sim, "orx-input", "1")["orx_input"] == 1
    assert js(capsys, sim, "status")["radio"] == "READY"


def test_use_case(capsys, sim):
    d = js(capsys, sim, "use-case", "list")
    assert d["active"] == "dpd_2t1r"
    assert [u["name"] for u in d["use_cases"]] == ["dpd_2t1r", "fdd_2t1r_split", "lp_1t1r", "orx_only", "tx_only"]
    d = js(capsys, sim, "use-case", "set", "fdd_2t1r_split", "--profile", "sim_1m92")
    assert d["use_case"]["orx_lo"] == "aux" and d["profile"] == "sim_1m92"
    assert js(capsys, sim, "lo", "1.95G", "--aux")["freq_hz"] == 1950000000
    assert js(capsys, sim, "status")["radio"] == "READY"
    rc, o, _ = run(capsys, *sim, "use-case", "list")
    assert rc == 0 and "* fdd_2t1r_split" in o
    js(capsys, sim, "use-case", "set", "dpd_2t1r", "--profile", "sim_1m92")
    rc, _, e = run(capsys, *sim, "lo", "1.95G", "--aux")
    assert rc != 0 and "NOT_SUPPORTED" in e


def test_link(capsys, sim):
    d = js(capsys, sim, "--link", "pcie:2:4", "link")
    assert d["link"]["desc"] == "PCIe Gen2 x4" and d["link"]["bytes_per_sec"] == 1.6e9
    t = d["max_host_rate"]
    assert t["dpd_2t1r"]["tx245_orx245"] == 122.88e6  # 2 Tx sc16 at 245.76 = 1.97 GB/s -> FPGA /2
    assert t["dpd_2t1r"]["tx491_orx491"] == 122.88e6  # /4
    assert t["lp_1t1r"]["tx491_orx491"] == 245.76e6
    assert t["orx_only"]["tx245_orx245"] == 245.76e6
    d = js(capsys, sim, "--link", "sfp:1000", "use-case", "list")
    by = {u["name"]: u["max_host_rate"] for u in d["use_cases"]}
    assert by["lp_1t1r"] == 30.72e6
    rc, o, _ = run(capsys, *sim, "--link", "pcie:2:4", "link")
    assert rc == 0 and "PCIe Gen2 x4" in o and "122.88 (/2)" in o


def test_rate(capsys, sim):
    d = js(capsys, sim, "rate", "--tx", "2", "--orx", "4")
    assert d["tx_interp"] == 2 and d["orx_decim"] == 4
    assert d["orx_host_rate"] == d["profile_rate"] / 4
    assert js(capsys, sim, "reg", "read", "ORX.DECIM")["value"] == "0x00000002"
    d = js(capsys, sim, "rate", "--tx", "1", "--orx", "1")
    assert d["tx_host_rate"] == d["profile_rate"]
