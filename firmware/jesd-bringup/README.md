# jesd-bringup: AD9378-2 JESD204B link bring-up (MicroBlaze, main design)

Bare-metal program for the main design (`fpga/projects/kc705_ad9378`). It brings up the clocks and both
JESD204B links and reports their state on the UART (115200) and the KC705 16x2 LCD:

1. AD9528: 122.88 MHz VCXO free-running (no REFA, PLL1 unused), PLL2 -> 245.76 MHz device / FPGA
   reference clock, SYSREF 960 kHz (LMFC 15.36 MHz / 16).
2. FPGA: axi_clkgen device clock, axi_adxcvr Tx (QPLL) and ORx, axi_jesd204_tx/rx config and Tx ILAS.
3. AD9378-2 through the ADI Talise API: TALISE_initialize, multi-chip sync, ARM (TaliseTxArmFirmware.bin)
   and stream load, RF PLL, init cals, framer B (ORx) and deframer A (Tx), SYSREF, link enable.
   Sequence after no-OS `projects/adrv9009/src/app/app_talise.c`.

Profile: no-OS `tx_bw400_ir491p52_rx_bw200_or245p76_orx_bw400_or491p52_dc245p76`, patched by
`scripts/gen_sources.py` for the AD9378-2: Rx off (framer A unused), ORx1 only, framer B on SERDOUT0/1.
Tx L=4 M=4 F=2 K=32 and ORx L=2 M=2 F=2 K=32, both 9.8304 Gb/s (the util_adxcvr build default).

The Talise API (AD9378-AD9379 API license) and the ARM / stream images (ADI Talise firmware license) are
not in this repository; `scripts/fetch_talise.sh` fetches pinned revisions into `ext/`.

```
cd firmware/jesd-bringup
scripts/fetch_talise.sh && python3 scripts/gen_sources.py
source /tools/Xilinx/Vitis/2023.2/settings64.sh
xsct scripts/build_fw.tcl        # uses ../../fpga/projects/kc705_ad9378/ad9378_kc705.sdk/system_top.xsa
```

Tx link start (`tx_link_start` in main.c): deframer off and SYSREF to it off, FPGA Tx link on,
deframer on, deserializer PHY enable toggled, then SYSREF to the deframer and 10 ms of continuous
SYSREF. The link counts as up when the FPGA core is in DATA with SYNC~ high and the deframer status
& 0xF7 = 0x86. Otherwise the whole Tx sequence repeats, up to 5 times (about 1 in 5 inits needed it:
deframer FS lost while the FPGA waited for SYNC~). `init` and `relink` both use it.

Load: program `system_top.bit`, then `xsct` `dow build/jesd_bringup.elf; con` on the MicroBlaze (code runs
from DDR3). Console commands: `status`, `init`, `relink`, `lo <MHz>`, `spilog 0|1`, `r`/`w` AD9378 registers.

### Calibration commands (Tx -> ORx)

Masks are hex or names joined by `,` (`help`, `calnames` list them); a leading `+` / `-` edits the current
mask, `default` / `none` also work.

| Command | What it does |
|---|---|
| `initcal [m]` | init cal mask used by the next `init` (default 0xe1dcf: external LOL and Tx atten delay left out) |
| `cal [m]` | manual one-shot init cals now: radio off, Tx1 -> ORx1 mapping, TALISE_runInitCals, radio back on |
| `track [m]` | online tracking cals (`tx1qec,tx1lol,orx1qec`), applied now and after every `init` |
| `orxoff <ms>` | drop the ORx1 enable for `ms` so Tx QEC / Tx LOL tracking can run (they wait while ORx is on) |
| `calstat` | init cal result / error code, tracking enable / pending, Tx1 QEC / LOL and ORx1 QEC status |
| `dcoff <hex>` | ORx digital DC offset enable (ORx1 = 4) |

`scripts/cal/meas.sh <tag>` measures image (QMC), ORx DC and Tx LO leakage over the attenuator loopback;
results on the board: `docs/calibration.md`.
