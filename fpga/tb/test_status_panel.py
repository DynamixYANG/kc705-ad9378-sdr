"""Front panel: LED map, LCD rate page (HD44780 decoded from the bus), error latching and clearing.

CLK_HZ is scaled down (100 kHz: 1 ms = 100 clocks, 1 us = 1 clock) so seconds simulate quickly."""
import cocotb
from cocotb.clock import Clock
from cocotb.triggers import ClockCycles, FallingEdge, RisingEdge

import tbutil

CLK_HZ = 100_000
SEC = CLK_HZ
MS = CLK_HZ // 1000


class Lcd:
    """HD44780 in 4-bit mode, decoded from the E falling edges."""

    def __init__(self, dut):
        self.dut = dut
        self.screen = [[" "] * 16 for _ in range(2)]
        self.addr = 0
        self.four_bit = False
        self.pending = None
        self.frames = 0
        self.falls = 0
        self.log = []

    def text(self):
        return ["".join(r) for r in self.screen]

    async def run(self):
        while True:
            await FallingEdge(self.dut.u_lcd.e)
            if not self.dut.lcd.value.is_resolvable:
                continue
            v = int(self.dut.lcd.value)
            self.falls += 1
            self.log.append(hex(v))
            rs, nib = (v >> 5) & 1, v & 0xF
            if not self.four_bit:
                if rs == 0 and nib == 0x2:
                    self.four_bit = True
                continue
            if self.pending is None:
                self.pending = (rs, nib)
                continue
            prs, hi = self.pending
            self.pending = None
            b = (hi << 4) | nib
            if prs == 0:
                if b & 0x80:
                    self.addr = b & 0x7F
                    if self.addr == 0:
                        self.frames += 1
            else:
                row, col = (1, self.addr - 0x40) if self.addr >= 0x40 else (0, self.addr)
                if 0 <= col < 16:
                    self.screen[row][col] = chr(b)
                self.addr += 1


async def setup(dut):
    cocotb.start_soon(Clock(dut.clk, 10, unit="us").start())
    for n in ("tx_sync_a", "orx_sync_a", "btn_clear_a", "dev_hb_a", "pcie_up", "sfp_up", "tx_seqerr", "err_clear"):
        getattr(dut, n).value = 0
    for n in ("tx_units", "orx_units", "tx_underflows", "tx_late", "orx_overflows"):
        getattr(dut, n).value = 0
    dut.rst.value = 1
    await ClockCycles(dut.clk, 5)
    dut.rst.value = 0
    lcd = Lcd(dut)
    cocotb.start_soon(lcd.run())
    return lcd


async def wait_sec_tick(dut):
    while True:
        await RisingEdge(dut.clk)
        if int(dut.sec_tick.value):
            await ClockCycles(dut.clk, 2)    # registers that act on the tick have updated
            return


@cocotb.test()
async def rates_leds_and_errors(dut):
    lcd = await setup(dut)
    dut.pcie_up.value = 1
    dut.sfp_up.value = 1
    dut.tx_sync_a.value = 1
    dut.orx_sync_a.value = 1
    await wait_sec_tick(dut)
    led = int(dut.led.value)
    assert led & 0b0010_0111 == 0b0010_0111, f"PCIe / Tx JESD / ORx JESD / SFP LEDs: {led:08b}"
    assert led & 0b0101_1000 == 0, f"no activity, no error yet: {led:08b}"

    # one second of data: 245.76 M units Tx (3932.16 MB/s), 122.88 M units ORx (1966.08 MB/s)
    await ClockCycles(dut.clk, 10)
    dut.tx_units.value = 245_760_000
    dut.orx_units.value = 122_880_000
    await ClockCycles(dut.clk, 3 * MS)
    led = int(dut.led.value)
    assert led & 0b0001_1000 == 0b0001_1000, f"activity LEDs: {led:08b}"
    await wait_sec_tick(dut)
    assert int(dut.tx_rate.value) == 3_932_160_000 and int(dut.orx_rate.value) == 1_966_080_000
    await ClockCycles(dut.clk, 60 * MS)       # activity stretch is 50 ms
    assert int(dut.led.value) & 0b0001_1000 == 0
    f0 = lcd.frames
    for _ in range(100):
        if lcd.frames >= f0 + 2:
            break
        await ClockCycles(dut.clk, MS)
    assert lcd.frames >= f0 + 2, f"LCD not refreshing: st {dut.u_lcd.st.value} cnt {dut.u_lcd.cnt.value} wait {dut.u_lcd.wait_after.value} US {dut.u_lcd.US.value} {lcd.falls} E pulses, 4-bit {lcd.four_bit}, log {lcd.log[:24]}"
    assert lcd.text() == ["TX  3932.16 MB/s", "ORX 1966.08 MB/s"], lcd.text()
    await wait_sec_tick(dut)                  # no data in this second: 0.00
    f0 = lcd.frames
    for _ in range(100):
        if lcd.frames >= f0 + 2:
            break
        await ClockCycles(dut.clk, MS)
    assert lcd.frames >= f0 + 2, "LCD not refreshing"
    assert lcd.text() == ["TX     0.00 MB/s", "ORX    0.00 MB/s"], lcd.text()

    # errors: Tx JESD loses sync, one underflow, one sequence error
    dut.tx_sync_a.value = 0
    dut.tx_underflows.value = 1
    dut.tx_seqerr.value = 1
    await RisingEdge(dut.clk)
    dut.tx_seqerr.value = 0
    await ClockCycles(dut.clk, 10)
    assert int(dut.errors.value) == 0b0011001, f"{int(dut.errors.value):07b}"   # SEQ, UF, TXJ
    assert int(dut.led.value) & 0b10 == 0       # Tx JESD LED off
    # the error page shows within two seconds, then the rate page again a second later
    seen_err = seen_rate = False
    for _ in range(int(4 * 1000 / 50)):
        await ClockCycles(dut.clk, 50 * MS)
        t = lcd.text()
        if t == ["ERR TXJ         ", "UF SEQ          "]:
            seen_err = True
        elif t[0].startswith("TX "):
            seen_rate = seen_rate or seen_err
    assert seen_err and seen_rate, lcd.text()
    # LED6 blinks while latched
    vals = set()
    for _ in range(12):
        await ClockCycles(dut.clk, 100 * MS)
        vals.add((int(dut.led.value) >> 6) & 1)
    assert vals == {0, 1}

    # register clear
    dut.err_clear.value = 1
    await RisingEdge(dut.clk)
    dut.err_clear.value = 0
    await ClockCycles(dut.clk, 3)
    assert int(dut.errors.value) == 0

    # ORx overflow + PCIe link loss, cleared with the (debounced) centre button
    dut.orx_overflows.value = 5
    dut.pcie_up.value = 0
    await ClockCycles(dut.clk, 10)
    assert int(dut.errors.value) == 0b1000100, f"{int(dut.errors.value):07b}"
    dut.btn_clear_a.value = 1
    await ClockCycles(dut.clk, 3 * MS)         # a bounce shorter than 10 ms does nothing
    dut.btn_clear_a.value = 0
    await ClockCycles(dut.clk, 15 * MS)
    assert int(dut.errors.value) != 0
    dut.btn_clear_a.value = 1
    await ClockCycles(dut.clk, 15 * MS)
    assert int(dut.errors.value) == 0


def test_status_panel():
    tbutil.run("status_panel", [tbutil.RTL / "panel/status_panel.v", tbutil.RTL / "panel/lcd_hd44780.v"],
               "test_status_panel", parameters={"CLK_HZ": CLK_HZ})
