"""Mailbox RPC client for kc705-cfgd (docs/protocol.md section 4, opcodes in docs/regmap/rpc.yaml)."""
import os
import struct
import time

from . import regmap

R = regmap.REGS
DOORBELL = R["MBOX.DOORBELL"][0]
RESP_STATUS = R["MBOX.RESP_STATUS"][0]
LOCK = R["MBOX.LOCK"][0]
GO = 1 << 31
DONE = 1 << 31

ST_NAME = {v: k for k, v in regmap.ST.items()}
STEP_NAME = {v: k for k, v in regmap.STEP.items()}


class RpcError(RuntimeError):
    def __init__(self, op, status, code=0, msg=None):
        self.op, self.status, self.code = op, status, code
        super().__init__(msg or f"{op}: {ST_NAME.get(status, status)}" + (f" (code {code})" if code else ""))


def put_str32(s):
    b = s.encode("ascii")[:31].ljust(32, b"\0")
    return list(struct.unpack("<8I", b))


def get_str32(words):
    return struct.pack("<8I", *words[:8]).split(b"\0", 1)[0].decode("ascii", "replace")


def job_error(code):
    """Job error codes: 0x8000 | RPC status for firmware-detected errors, otherwise the Talise / driver code."""
    if code & 0x8000:
        return ST_NAME.get(code & 0x7FFF, f"status {code & 0x7FFF}")
    return f"hardware error code {code}"


class RpcClient:
    def __init__(self, transport, timeout=2.0):
        self.t = transport
        self.timeout = timeout
        # random start: back-to-back CLI processes must not reuse the previous process's sequence numbers
        self.seq = int.from_bytes(os.urandom(2), "little")
        self.token = (os.getpid() << 8 | 0x5A) & 0xFFFFFFFF or 1

    def _lock(self):
        deadline = time.monotonic() + 1.0
        while True:
            cur = self.t.read32(LOCK)
            if cur == self.token:
                return
            if cur == 0 or time.monotonic() > deadline:
                self.t.write32(LOCK, self.token)
                if self.t.read32(LOCK) == self.token:
                    return
            time.sleep(0.001)

    def _unlock(self):
        if self.t.read32(LOCK) == self.token:
            self.t.write32(LOCK, 0)

    def call(self, op, args=(), timeout=None):
        """op: name from rpc.yaml or numeric code. Returns (status, reply words)."""
        name = op if isinstance(op, str) else next((k for k, v in regmap.OPS.items() if v[0] == op), hex(op))
        code = regmap.OPS[op][0] if isinstance(op, str) else op
        args = [a & 0xFFFFFFFF for a in args]
        self._lock()
        try:
            self.seq = (self.seq + 1) & 0xFFFF
            self.t.write_block(regmap.MBOX_REQ, [(self.seq << 16) | code, len(args)] + args)
            self.t.write32(RESP_STATUS, 0)  # drop a stale DONE left by an earlier client (we hold the lock)
            self.t.write32(DOORBELL, GO | self.seq)
            deadline = time.monotonic() + (timeout or self.timeout)
            while True:
                st = self.t.read32(RESP_STATUS)
                if st & DONE and (st & 0xFFFF) == self.seq:
                    break
                if time.monotonic() > deadline:
                    raise RpcError(name, regmap.ST["TIMEOUT"], msg=f"{name}: no response from kc705-cfgd")
                time.sleep(0.0002)
            hdr = self.t.read_block(regmap.MBOX_RESP, 2)
            n = min(hdr[1], 506)
            words = self.t.read_block(regmap.MBOX_RESP + 8, n) if n else []
        finally:
            self._unlock()
        status = hdr[0] & 0xFFFF
        if status not in (regmap.ST["OK"], regmap.ST["JOB_STARTED"]):
            raise RpcError(name, status, words[0] if status == regmap.ST["HW_ERROR"] and words else 0)
        return status, words

    def wait_job(self, job_id, timeout=120.0, progress=None):
        deadline = time.monotonic() + timeout
        last = None
        while True:
            _, w = self.call("JOB_STATUS", [job_id], timeout=5.0)
            state, step, err = w[0], w[1], w[2]
            if progress and step != last:
                progress(step)
            last = step
            if state == regmap.JOB["DONE"]:
                return
            if state == regmap.JOB["FAILED"]:
                raise RpcError("JOB_STATUS", regmap.ST["HW_ERROR"], err, f"job {job_id} failed" +
                               (f" at step {STEP_NAME.get(step, step)}" if step else "") + ": " + job_error(err))
            if time.monotonic() > deadline:
                raise RpcError("JOB_STATUS", regmap.ST["TIMEOUT"], msg="job timed out")
            time.sleep(0.005)

    def job(self, op, args=(), timeout=120.0, progress=None, wait=True):
        _, w = self.call(op, args)
        if wait:
            self.wait_job(w[0], timeout, progress)
        return w[0]

    # helpers
    def status(self):
        _, w = self.call("STATUS")
        keys = ["step", "ready", "err_step", "err_code", "lo_locked", "jesd_flags", "temp_mdegc"]
        d = dict(zip(keys, w))
        d["temp_mdegc"] = struct.unpack("<i", struct.pack("<I", d["temp_mdegc"]))[0]
        return d

    def profile_list(self):
        _, w = self.call("PROFILE_LIST")
        return [get_str32(w[1 + 8 * i : 9 + 8 * i]) for i in range(w[0])]

    def profile_info(self, name=""):
        _, w = self.call("PROFILE_INFO", put_str32(name))
        return {"name": get_str32(w[:8]), "sample_rate": w[8], "tx_bw": w[9], "orx_bw": w[10], "lane_rate_khz": w[11]}

    def use_case_list(self):
        _, w = self.call("USE_CASE_LIST")
        return [get_str32(w[1 + 8 * i : 9 + 8 * i]) for i in range(w[0])]

    def use_case_info(self, name=""):
        _, w = self.call("USE_CASE_INFO", put_str32(name))
        return {"name": get_str32(w[:8]), "tx_mask": w[8], "orx_enable": bool(w[9]),
                "orx_lo": "aux" if w[10] == 1 else "rf_pll", "init_cal_mask": w[11], "track_cal_mask": w[12],
                "profile": get_str32(w[13:21])}

    def ranges(self):
        _, w = self.call("GET_RANGES")
        s32 = lambda v: struct.unpack("<i", struct.pack("<I", v))[0]
        return {"tx_atten_min_mdb": w[0], "tx_atten_max_mdb": w[1], "tx_atten_step_mdb": w[2],
                "orx_index_min": w[3], "orx_index_max": w[4], "orx_gain_min_mdb": s32(w[5]),
                "orx_gain_max_mdb": s32(w[6]), "lo_min_hz": w[7] | (w[8] << 32), "lo_max_hz": w[9] | (w[10] << 32)}
