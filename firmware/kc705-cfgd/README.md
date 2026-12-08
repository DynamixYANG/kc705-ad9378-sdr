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
