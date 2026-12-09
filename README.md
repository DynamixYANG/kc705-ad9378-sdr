# kc705-ad9378-sdr

KC705 + AD9378-2 (Talise Tx: 2 Tx + 1 ORx path with 2 selectable inputs, no Rx) software-defined radio: FPGA image, on-board config firmware,
host library, SoapySDR driver and command-line config tool. Design doc:
"KC705 + AD9378 SoapySDR 驱动完整方案".

| Path | Contents |
|---|---|
| `docs/regmap/regmap.yaml` | Register map, **single source of truth** for host, firmware and FPGA |
| `docs/regmap/rpc.yaml` | kc705-cfgd RPC opcodes, status codes, bring-up steps |
| `docs/protocol.md` | Packet header, UDP control protocol, mailbox RPC |
| `docs/ad9378-2_review.md` | Design check against the AD9378-2 datasheet, Talise user guide and the AD9378-2CE01B card schematic |
| `common/include/kc705/` | C headers shared by host and MicroBlaze firmware (regmap/RPC ones are generated) |
| `host/libkc705/` | Transport abstraction (PCIe / UDP / mock), packet codec, sample conversion, RPC client, burst manager |
| `host/soapy/` | SoapySDR module `driver=kc705` |
| `host/sim/` | Software model of the FPGA + firmware, `kc705-sim` UDP device simulator |
| `firmware/kc705-cfgd/` | MicroBlaze config firmware: RPC server core (portable C) + radio backends |
| `tools/kc705ctl/` | Python config tool |
| `fpga/` | FPGA project (Vivado 2023.2, ADI HDL hdl_2023_r2) |
| `scripts/fetch_deps.sh` | Fetch pinned ADI no-OS, XDMA driver, SoapySDR into `third_party/` |

Build, test and usage: `docs/host.md`. Quick start without hardware:

```sh
cmake -S . -B build -G Ninja && ninja -C build && (cd build && ctest)
SOAPY_SDR_PLUGIN_PATH=build SoapySDRUtil --probe="driver=kc705,transport=mock"
```

After editing the YAML files run `tools/regmap/gen_regmap.py .` and commit the generated files.
See `LICENSES.md` before distributing anything that contains the Talise API.
