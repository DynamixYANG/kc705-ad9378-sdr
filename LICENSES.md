# Licensing notes

This repository's own code has **no license chosen yet** (all rights reserved by the owner until a
LICENSE file is added). The points below matter when choosing one and when distributing builds.

## Third-party components (fetched by `scripts/fetch_deps.sh`, not committed)

| Component | Used by | License | Notes |
|---|---|---|---|
| SoapySDR 0.8.1 | host/soapy | Boost Software License 1.0 | Permissive; our module links it dynamically. |
| ADI no-OS (2023_R2), platform + drivers | firmware/kc705-cfgd | ADI BSD (`LICENSE_ADI_BSD`), some files GPL/other per header | Check each file's header before copying. |
| **Talise API** (`no-OS/drivers/rf-transceiver/talise/api`, or the AD9378/9 package; use the version that matches the AD9378-2 ARM image `TaliseTxArmFirmware.bin`) and ARM/stream binaries | firmware/kc705-cfgd only | **ADI "AD9378-AD9379 API license"** (`api/LICENSE.txt`, Source Code Software License Agreement 20130524-CISC-CTSLA). The same files also carry an `SPDX: GPL-2.0` line, which conflicts with the header text; treat the ADI license as binding. | The license forbids combining the API with software that would put it under different terms. So: **never link the Talise API into GPL code**, keep it confined to the MicroBlaze firmware (ADI BSD + our code), ship `LICENSE.txt` with any distribution, and mark modified files as modified. The host side never links Talise; it only speaks the RPC in `docs/protocol.md`. |
| AMD dma_ip_drivers (XDMA) | host kernel driver | Dual BSD/GPL (kernel module) | Built and loaded separately; user space talks to it through `/dev/xdma*`, no linking. |
| GoogleTest | host tests | BSD-3-Clause | Test-only. |
| ADI HDL (hdl_2023_r2) | fpga/ | ADI BSD for most IP, some cores GPL / LGPL / dual | See FPGA thread notes; affects bitstream distribution. |
| verilog-ethernet (if chosen for 10GbE) | fpga/ | MIT | AMD 10G Ethernet Subsystem alternative needs a paid license. |
| GNU Radio / gr-soapy / Gqrx | users of the driver | GPL-3.0 | Loading our SoapySDR module from a GPL app is normal use; if a combined binary is distributed, our module must be GPL-compatible. A permissive license (MIT/BSD/BSL) for host/ keeps this simple. |

## Recommendation

* host/, tools/, common/: a permissive license (MIT or BSL-1.0 like SoapySDR).
* firmware/kc705-cfgd: ADI BSD-compatible terms, because it is combined with the Talise API.
