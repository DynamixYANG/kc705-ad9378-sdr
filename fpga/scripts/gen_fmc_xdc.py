#!/usr/bin/env python3
"""Generate the KC705 FMC HPC pin constraints for the AD9378-2 customer card (AD9378-2CE01B).

The FMC contact of every card signal comes from the card schematic (sheet "FPGA CONNECTIONS",
connector P801), listed in CARD below. The KC705 package pin of each FMC HPC contact comes from
ADI projects/common/kc705/kc705_fmc_hpc.txt (fetched into fpga/ext by fetch_fpga_deps.sh).

Differences from the ADRV9009-W/PCBZ pinout that earlier revisions assumed:
  TEST      D11 LA05_P   (ADRV9009-W: H16 LA11_P)
  GPIO_18   D12 LA05_N   (H17 LA11_N)
  GPIO_14   G30 LA29_P   (G15 LA12_P)
  GPIO_13   G31 LA29_N   (G16 LA12_N)
  GPIO_17   G2  CLK1_M2C_P (C10 LA06_P)
  GPIO_16   G3  CLK1_M2C_N (C11 LA06_N)
Everything else (AD9528 clocks, SPI CS0/CS1, SYNC, SYSREF, enables, lanes) is the same.

  python3 fpga/scripts/gen_fmc_xdc.py            # rewrite fpga/projects/kc705_ad9378/fmc_constr.xdc
  python3 fpga/scripts/gen_fmc_xdc.py --check    # fail if the committed file is stale
  python3 fpga/scripts/gen_fmc_xdc.py --map F    # use another kc705_fmc_hpc.txt
"""
import pathlib
import re
import sys

FPGA = pathlib.Path(__file__).resolve().parents[1]
MAP = FPGA / "ext" / "adi-hdl" / "projects" / "common" / "kc705" / "kc705_fmc_hpc.txt"
OUT = FPGA / "projects" / "kc705_ad9378" / "fmc_constr.xdc"

LVDS = "IOSTANDARD LVDS_25"
LVDS_IN = "IOSTANDARD LVDS_25 DIFF_TERM TRUE"
CMOS = "IOSTANDARD LVCMOS25"

# (port, FMC contact, attributes, card net). Ports are those of projects/kc705_ad9378/system_top.v.
CARD = [
    # AD9528 OUT1 FPGA_REF_CLK -> GBTCLK1 (GBTCLK0 "JESD_REF_CLK" has DNI caps on the card)
    ("ref_clk1_p", "B20", "", "FPGA_REF_CLK+ (AD9528 OUT1)"),
    ("ref_clk1_n", "B21", "", "FPGA_REF_CLK-"),
    # ORx link L=2: SERDOUT0/1
    ("rx_data_p[0]", "A2", "", "SERDOUT0+"),
    ("rx_data_n[0]", "A3", "", "SERDOUT0-"),
    ("rx_data_p[1]", "A6", "", "SERDOUT1+"),
    ("rx_data_n[1]", "A7", "", "SERDOUT1-"),
    # Tx link L=4: tx_data[n] -> SERDIN0, SERDIN3, SERDIN2, SERDIN1 (FPGA lane map {0 3 2 1})
    ("tx_data_p[0]", "A22", "", "SERDIN0+"),
    ("tx_data_n[0]", "A23", "", "SERDIN0-"),
    ("tx_data_p[1]", "A26", "", "SERDIN3+"),
    ("tx_data_n[1]", "A27", "", "SERDIN3-"),
    ("tx_data_p[2]", "C2", "", "SERDIN2+"),
    ("tx_data_n[2]", "C3", "", "SERDIN2-"),
    ("tx_data_p[3]", "A30", "", "SERDIN1+"),
    ("tx_data_n[3]", "A31", "", "SERDIN1-"),
    # JESD SYNC / SYSREF
    ("rx_os_sync_p", "G27", LVDS, "SYNCINB1+ (ORx framer B)"),
    ("rx_os_sync_n", "G28", LVDS, "SYNCINB1-"),
    ("tx_sync_p", "H7", LVDS_IN, "SYNCOUTB0+ (deframer A)"),
    ("tx_sync_n", "H8", LVDS_IN, "SYNCOUTB0-"),
    ("sysref_p", "G6", LVDS_IN, "FPGA_SYSREF+ (AD9528 OUT3)"),
    ("sysref_n", "G7", LVDS_IN, "FPGA_SYSREF-"),
    ("sysref_out_p", "D8", LVDS, "FPGA_SYSREF_OUT+ (R834; card path to J412 is DNI)"),
    ("sysref_out_n", "D9", LVDS, "FPGA_SYSREF_OUT-"),
    # SPI, 4-wire; the card muxes SDO by chip select (U402)
    ("spi_csn_ad9378", "D14", CMOS, "SPI_CS0"),
    ("spi_csn_ad9528", "D15", CMOS, "SPI_CS1"),
    ("spi_clk", "H13", CMOS, "SPI_CLK"),
    ("spi_mosi", "H14", CMOS, "SPI_DIN"),
    ("spi_miso", "G12", CMOS, "SPI_DOUT"),
    # AD9528 control (through U403/U404 level shifters)
    ("ad9528_reset_b", "D26", CMOS, "FMC_CLK_RESETB"),
    ("ad9528_sysref_req", "D27", CMOS, "FMC_SYSREF_REQUEST"),
    # AD9378-2 control
    ("ad9378_tx1_enable", "D17", CMOS, "TX1_ENABLE (ball M6)"),
    ("ad9378_tx2_enable", "C18", CMOS, "TX2_ENABLE (ball M8)"),
    ("ad9378_rx1_enable", "D18", CMOS, "RX1_ENABLE = ORX1_ENABLE (ball M5)"),
    ("ad9378_rx2_enable", "C19", CMOS, "RX2_ENABLE = ORX2_ENABLE (ball M7)"),
    ("ad9378_test", "D11", CMOS, "TEST (1K pull-down on card, keep low)"),
    ("ad9378_reset_b", "H10", CMOS, "RESETB"),
    ("ad9378_gpint", "H11", CMOS, "GP_INTERRUPT"),
    ("ad9378_gpio_00", "H19", CMOS, "GPIO_0"),
    ("ad9378_gpio_01", "H20", CMOS, "GPIO_1"),
    ("ad9378_gpio_02", "G18", CMOS, "GPIO_2"),
    ("ad9378_gpio_03", "G19", CMOS, "GPIO_3"),
    ("ad9378_gpio_04", "H25", CMOS, "GPIO_4"),
    ("ad9378_gpio_05", "H26", CMOS, "GPIO_5"),
    ("ad9378_gpio_06", "C22", CMOS, "GPIO_6"),
    ("ad9378_gpio_07", "C23", CMOS, "GPIO_7"),
    ("ad9378_gpio_08", "G25", CMOS, "GPIO_8"),
    ("ad9378_gpio_09", "H22", CMOS, "GPIO_9"),
    ("ad9378_gpio_10", "H23", CMOS, "GPIO_10"),
    ("ad9378_gpio_11", "G21", CMOS, "GPIO_11"),
    ("ad9378_gpio_12", "G22", CMOS, "GPIO_12"),
    ("ad9378_gpio_13", "G31", CMOS, "GPIO_13"),
    ("ad9378_gpio_14", "G30", CMOS, "GPIO_14"),
    ("ad9378_gpio_15", "G24", CMOS, "GPIO_15"),
    ("ad9378_gpio_16", "G3", CMOS, "GPIO_16"),
    ("ad9378_gpio_17", "G2", CMOS, "GPIO_17"),
    ("ad9378_gpio_18", "D12", CMOS, "GPIO_18"),
]


def norm(pin):
    """'G09' -> 'G9'"""
    m = re.match(r"([A-K])0*(\d+)$", pin)
    return f"{m.group(1)}{m.group(2)}" if m else pin


def load_map(path):
    fmc = {}
    for line in pathlib.Path(path).read_text().splitlines()[1:]:
        f = line.split()
        if len(f) >= 3 and f[2] != "#N/A":
            fmc[norm(f[0])] = (f[2], f[1], f[3] if len(f) > 3 else "")
    return fmc


def render(fmc):
    out = ["# Generated by fpga/scripts/gen_fmc_xdc.py: AD9378-2 customer card (AD9378-2CE01B schematic,",
           "# connector P801) on the KC705 FMC HPC (ADI projects/common/kc705/kc705_fmc_hpc.txt).",
           "# KC705 VADJ and the card's VDD_INTERFACE must both be 2.5 V. Do not edit; change the generator.", ""]
    for port, contact, attrs, net in CARD:
        key = norm(contact)
        if key not in fmc:
            sys.exit(f"no KC705 pin for FMC contact {contact} ({port})")
        pin, name, bank = fmc[key]
        port_s = "{" + port + "}" if "[" in port else port
        out.append(f"set_property -dict {{PACKAGE_PIN {pin}{' ' + attrs if attrs else ''}}} [get_ports {port_s}]"
                   f"  ;## {contact} {name} {bank} {net}".rstrip())
    return "\n".join(out) + "\n"


def main():
    args = sys.argv[1:]
    path = MAP
    if "--map" in args:
        path = pathlib.Path(args[args.index("--map") + 1])
    text = render(load_map(path))
    if "--check" in args:
        if OUT.read_text() != text:
            sys.exit(f"{OUT} is stale; run {sys.argv[0]}")
        return
    OUT.write_text(text)
    print(f"{OUT}: {len(CARD)} ports")


if __name__ == "__main__":
    main()
