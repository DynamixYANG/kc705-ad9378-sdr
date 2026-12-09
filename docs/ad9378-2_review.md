# AD9378-2 design review

Check of the design (FPGA, firmware plan, host, regmap/RPC) against the AD9378-1/-2 / AD9379
datasheet, Talise User Guide UG-1295 v4.11 ("UG"), the Talise register map, the phase sync
init sequence and the AD9378-2CE01B card schematic. The vendor documents are under NDA and
are not in this repository; only page and table references are given here.

Severity: **High** = would not work on hardware; **Medium** = wrong behaviour or wasted
resources; **Low** = documentation / cleanup.

| # | Sev | Finding | Source | Change in this branch |
|---|---|---|---|---|
| 1 | High | Only one ORx input is active at a time. The design assumed two ORx channels streamed together (ORx framer L=4 M=4). | UG p.7, p.262; datasheet | ORx link is L=2 M=2 F=2 on SERDOUT0/1. CAPS NUM_ORX=1, ORX CHAN_MASK masked to slot 0. Soapy exposes one RX channel with antennas ORX1/ORX2. New RPC `ORX_SELECT` / `ORX_INPUT`. |
| 2 | High | With ORx bandwidth above 200 MHz the ORx input cannot be switched after init. | UG p.222, p.227 | `ORX_SELECT` runs a re-init (TALISE_INIT to TRACK_CALS) when live switching is not allowed; Soapy refuses while streams are open. |
| 3 | High | ORx enable uses the device RX1/RX2_ENABLE pins in pin mode (`TAL_ORX_USES_RX_PINS`); Tx tracking cals only run while ORx is off. | UG p.113-115 | FPGA: GPIO 60 picks which ORx enable the TDD signal drives; firmware notes. |
| 4 | High | Six FMC signals on the AD9378-2CE01B differ from the ADRV9009-W pinout used before: TEST (D11), GPIO_18 (D12), GPIO_14 (G30), GPIO_13 (G31), GPIO_17 (G2), GPIO_16 (G3). | Card schematic | `gen_fmc_xdc.py` now uses a card table from the schematic; `fmc_constr.xdc` regenerated. |
| 5 | High | ARM image: the AD9378-2 uses `TaliseTxArmFirmware.bin`, not the ADRV9009 TDD image. The stream binary and profile must be Tx + ORx (no Rx). | UG p.197 | Firmware README, `rpc.yaml` step comments. |
| 6 | High | Lane rate is 20 x IQ rate on both links. Talise allows 3686.4-12288 Mbps, but the KC705 GTX tops out near 10.3 Gb/s, so 307.2 MSPS does not fit and 122.88 MSPS (2.4576 Gb/s) is below the Talise minimum. | Datasheet, UG JESD chapter | Profiles reduced to 245.76 and 491.52 MSPS (`tx245_orx245` default, `tx491_orx491`). |
| 7 | Medium | Init cal mask: ORX_LO_DELAY and RX_LO_DELAY should not be used; external LOL needs the PA loopback and a separate per-Tx run with TALISE_setTxToOrxMapping. | UG Table 70, Table 79 | Default init cals drop ORX_LO_DELAY; external LOL constant added but not in the default. |
| 8 | Medium | Init sequence includes multi-chip sync after TALISE_initialize; phase sync (optional) runs after RF PLL lock. | UG p.109; Phase Sync Init Sequence | `rpc.yaml` step comments, firmware README. |
| 9 | Medium | Card clocking: AD9528 with 122.88 MHz VCXO; OUT1 to FPGA ref (GBTCLK1), OUT3 to FPGA SYSREF (LA00_CC), OUT12/13 to the device. GBTCLK0 not fitted. | Card schematic | Matches the existing design; noted in `fpga/README.md`. |
| 10 | Medium | Card power: external 5-12 V on P501, power module enabled by PG_C2M; VDD_INTERFACE must be 2.5 V to match KC705 VADJ. | Card schematic | `fpga/README.md` bring-up notes. |
| 11 | Low | Names: `adrv9009_*` ports and sysid string. | - | Renamed to `ad9378_*`; sysid reports the new link parameters. |
| 12 | Low | Product ID: the mapping of the product ID register to -1/-2/-3 is not documented in the files checked; TALISE_initialize only checks the silicon revision. | Register map | Bring-up should print the ID and not fail on it. |

## Open items

* Generate the Tx + ORx profiles and stream binary in TES and confirm 491.52 MSPS ORx with
  L=2 is allowed for the AD9378-2.
* Write `radio_talise.c` (see `firmware/kc705-cfgd/README.md`).
* Bring-up branch (PR 1): fix the six pins in `fpga/bringup/constr/fmc_ad9378.xdc` and make the
  product ID check informational.
