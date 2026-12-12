# kc705-cfgd (MicroBlaze configuration firmware)

`src/rpc_server.c` is the whole RPC protocol and bring-up state machine, in portable C99. It talks to
the radio through `src/radio.h` (`kc705_radio_ops_t`). Two backends:

* `radio_sim.c` (done): software model, compiled into the host simulator and tests.
* `radio_talise.c` (written, board test pending): AD9378-2 through the ADI Talise API, reusing the
  verified jesd-bringup platform layer and sequence. `main.c` serves the mailbox, starts INIT at
  power-up, publishes FW_HEARTBEAT and has a UART console (`help`).

Build and load:

```
cd firmware/jesd-bringup && scripts/fetch_talise.sh && python3 scripts/gen_sources.py
cd ../kc705-cfgd && scripts/check_host.sh        # host gcc compile + link against the Talise API
xsct scripts/build_fw.tcl [system_top.xsa]       # -> build/kc705_cfgd.elf
xsct: connect; targets -set -filter {name =~ "MicroBlaze*"}; stop; dow build/kc705_cfgd.elf; con
```

Boot from flash (no JTAG): `boot/bootloader.c` sits in the MicroBlaze LMB BRAM of the bitstream and copies
the firmware image from BPI flash offset 0x01000000 into DDR3 at power-up.

```
xsct scripts/build_boot.tcl <system_top.xsa>     # bootloader, updatemem -> build/boot/system_top_boot.bit,
                                                 # mkimage -> build/boot/kc705_cfgd_flash.bin
vivado -mode batch -source scripts/program_flash.tcl -tclargs build/boot   # bit at 0x0, image at 0x01000000
```

Keep SW13 A25/A24 = 00. A blank or corrupt image makes the bootloader print why on the UART and wait, so
JTAG loading (`dow`) still works. To update only the firmware, rerun build_fw.tcl + build_boot.tcl and
program again.

On the board only `tx491_orx491` exists (the FPGA links are fixed at 9.8304 Gb/s); use cases that
recommend `tx245_orx245` keep the current profile. JESD PRBS, eye scan, custom gain tables and an
external 10 MHz reference answer NOT_SUPPORTED. The backend answers JOB_STATUS / STATUS from inside
long steps (init cals, ARM load) through `kc705_rpc_service()`.

Original notes:

* `radio_talise.c`: AD9378-2 through the ADI Talise API. The no-OS `projects/adrv9009/src/app/`
  code (`app_talise.c`, `app_clocking.c`, `app_jesd.c`) is still the model for the call order, but the
  binaries and profile must be the AD9378-2 ones (see below and `docs/ad9378-2_review.md`).

Still to write for the board:

1. KC705 platform layer for no-OS: AXI Quad SPI, AXI GPIO, AXI Timer, AXI IIC (Si5324) on MicroBlaze.
2. `radio_talise.c`: map each op onto the init sequence of the Talise User Guide (p.109):
   TALISE_openHw / TALISE_resetDevice / TALISE_initialize, multi-chip sync (TALISE_enableMultichipSync
   plus SYSREF pulses), TALISE_initArm / TALISE_loadStreamFromBinary / TALISE_loadArmFromBinary,
   TALISE_setRfPllFrequency, optional phase sync (Talise Phase Sync Init Sequence), TALISE_runInitCals,
   TALISE_enableFramerLink / TALISE_enableDeframerLink with SYSREF, TALISE_enableTrackingCals,
   TALISE_setTxAttenuation / TALISE_setObsRxManualGain, and the axi_jesd204 / axi_adxcvr drivers for
   the FPGA side.
   * Binaries: `TaliseTxArmFirmware.bin` (the AD9378-2 / ADRV9008-2 image, UG p.197), not the
     ADRV9009 `TaliseTDDArmFirmware.bin`. The stream binary comes from the TES / Transceiver
     Evaluation Software for the chosen profile. Keep the API version that matches the firmware.
   * ORx: only one ORx input is active at a time. Use `TAL_ORX_USES_RX_PINS`; the FPGA drives the
     device RX1_ENABLE / RX2_ENABLE pins (GPIO 55/54, or TDD with GPIO 60 choosing the input).
     `orx_select` sets the pins (pin mode, TALISE_setRadioCtlPinMode) or TALISE_setRxTxEnable (SPI mode); with ORx BW above 200 MHz the
     input can only change through a new init (rpc_server.c already sequences that).
   * Use cases (`use_case.c`, RPC `USE_CASE_SET`): `talise_init` gets a `kc705_radio_cfg_t` with the Tx mask,
     ORx on/off, ORx input and ORx LO source. Map them onto `tx.txChannels`, `obsRx.obsRxChannelsEnable`
     and `obsRx.obsRxLoSource` (UG p.263); for the AUX LO, call TALISE_setRfPllFrequency(TAL_AUX_PLL) with
     the radio off (the server calls `set_lo(AUX)` right after the RF PLL step).
   * Init cals: do not set ORX_LO_DELAY or RX_LO_DELAY (UG Table 70). External LOL needs the PA
     loopback and is a separate, per-Tx run with TALISE_setTxToOrxMapping.
3. `main.c`: the `kc705_bus_t` read/write callbacks add `KC705_MICROBLAZE_REG_BASE` (0x7C000000) to the
   register addresses, which are offsets as seen from PCIe / UDP. Then init caches/BSP, `kc705_rpc_init()`, auto `INIT` from flash config, then
   `for (;;) kc705_rpc_poll()`; publish FW_HEARTBEAT.
4. Profiles: generate Tx + ORx profiles for the AD9378-2 in TES (no Rx). The ADRV9009 `talise_config.c`
   profiles in no-OS configure Rx and both ORx and do not match. Lane rate is 20 x IQ rate on both links,
   so only 245.76 MSPS (4.9152 Gb/s) and 491.52 MSPS (9.8304 Gb/s) fit the KC705 GTX; the sim profiles
   `tx245_orx245` and `tx491_orx491` stand for those two.

Licensing: the Talise API is under ADI's AD9378-AD9379 API license; keep it in this firmware only
(see `LICENSES.md`).

## Board facts from the FPGA design (fpga/README.md section 4, cc535f2)

| Item | Value |
|---|---|
| Register window (MicroBlaze) | 0x7C000000, 128 KB; same layout as PCIe BAR0 / UDP control |
| ADI cores | +0x10000 tx_xcvr, +0x11000 orx_xcvr, +0x12000 tx_tpl (8 KB), +0x14000 tx_jesd (16 KB), +0x18000 orx_jesd (16 KB), +0x1C000 orx_tpl (8 KB) |
| axi_clkgen (device clock) | 0x43C00000, MicroBlaze only |
| DDR3 | 0x80000000; firmware owns the first 64 MB; burst regions start at 0x84000000 (960 MB) |
| IRQs | 12 mailbox, 13 Tx JESD, 14 ORx JESD |
| SPI | cs0 AD9378, cs1 AD9528 |
| GPIO | 59 AD9528 reset, 58 sysref_req, 57/56 TX1/TX2 enable, 55/54 ORx1/ORx2 enable (ORed with TDD; GPIO 60 picks which one TDD drives), 53 test, 52 AD9378 reset_b, 51 gpint, 50..32 AD9378 GPIO |
| Si5324 | must be programmed to 156.25 MHz over I2C, otherwise the SFP link stays down |
| JESD | Tx deframer A L=4 M=4 F=2; ORx framer B L=2 M=2 F=2 on SERDOUT0/1 |
| Lane maps | AD9378 ORx crossbar: ORx lane n -> SERDOUTn; FPGA Tx lane map {0 3 2 1} |

The mailbox doorbell can use IRQ 12 instead of polling in `main.c`.
