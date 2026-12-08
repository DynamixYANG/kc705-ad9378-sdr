# kc705-cfgd (MicroBlaze configuration firmware)

`src/rpc_server.c` is the whole RPC protocol and bring-up state machine, in portable C99. It talks to
the radio through `src/radio.h` (`kc705_radio_ops_t`). Two backends:

* `radio_sim.c` (done): software model, compiled into the host simulator and tests.
* `radio_talise.c` (next): AD9378 through the ADI Talise API 3.6.2.1 from no-OS 2023_R2,
  following `no-OS/projects/adrv9009/src/app/` (`app_talise.c`, `app_clocking.c`, `app_jesd.c`).

Still to write for the board:

1. KC705 platform layer for no-OS: AXI Quad SPI, AXI GPIO, AXI Timer, AXI IIC (Si5324) on MicroBlaze.
2. `radio_talise.c`: map each op onto TALISE_openHw / TALISE_initialize / TALISE_initArm /
   TALISE_loadStreamFromBinary / TALISE_loadArmFromBinary / TALISE_setRfPllFrequency /
   TALISE_runInitCals / TALISE_enableFramerLink / TALISE_enableDeframerLink /
   TALISE_enableTrackingCals / TALISE_setTxAttenuation / TALISE_setObsRxManualGain and the
   axi_jesd204 / axi_adxcvr drivers for the FPGA side.
3. `main.c`: the `kc705_bus_t` read/write callbacks add `KC705_MICROBLAZE_REG_BASE` (0x7C000000) to the
   register addresses, which are offsets as seen from PCIe / UDP. Then init caches/BSP, `kc705_rpc_init()`, auto `INIT` from flash config, then
   `for (;;) kc705_rpc_poll()`; publish FW_HEARTBEAT.
4. Profiles: the three `talise_config.c` profiles in no-OS (`tx_bw100_ir122p88…`, `tx_bw200_ir245p76…`,
   `tx_bw400_ir491p52_rx_bw200_or245p76_orx_bw400_or491p52…`) are the starting point. The 491.52 one
   already has ORx at 491.52 MSPS, which helps risk item 1 of phase 0 (it still needs checking with
   both ORx channels and the AD9378 no-Rx variant in TES).

Licensing: the Talise API is under ADI's AD9378-AD9379 API license; keep it in this firmware only
(see `LICENSES.md`).

## Board facts from the FPGA design (fpga/README.md section 4, cc535f2)

| Item | Value |
|---|---|
| Register window (MicroBlaze) | 0x7C000000, 128 KB; same layout as PCIe BAR0 / UDP control |
| ADI cores | +0x10000 tx_xcvr, +0x11000 orx_xcvr, +0x12000 tx_jesd, +0x13000 orx_jesd, +0x14000 tx_tpl, +0x15000 orx_tpl |
| axi_clkgen (device clock) | 0x43C00000, MicroBlaze only |
| DDR3 | 0x80000000; firmware owns the first 64 MB; burst regions start at 0x84000000 (960 MB) |
| IRQs | 12 mailbox, 13 Tx JESD, 14 ORx JESD |
| SPI | cs0 AD9378, cs1 AD9528 |
| GPIO | 59 AD9528 reset, 58 sysref_req, 57/56 TX1/TX2 enable, 55/54 ORx1/ORx2 enable (ORed with TDD), 53 test, 52 AD9378 reset_b, 51 gpint, 50..32 AD9378 GPIO |
| Si5324 | must be programmed to 156.25 MHz over I2C, otherwise the SFP link stays down |
| Lane maps | AD9378 ORx crossbar: ORx lane n -> SERDOUTn; FPGA Tx lane map {0 3 2 1} |

The mailbox doorbell can use IRQ 12 instead of polling in `main.c`.
