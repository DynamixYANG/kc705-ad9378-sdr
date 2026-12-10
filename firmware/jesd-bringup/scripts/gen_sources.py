#!/usr/bin/env python3
"""Generate build/gen/: the AD9378-2 Talise profile (patched from the no-OS ADRV9009 profile) and
C arrays of the ARM and stream images. Run after fetch_talise.sh."""
import pathlib, sys

root = pathlib.Path(__file__).resolve().parent.parent
ext = root / "ext"
gen = root / "build" / "gen"
gen.mkdir(parents=True, exist_ok=True)
prof = ext / "no-OS/projects/adrv9009/profiles/tx_bw400_ir491p52_rx_bw200_or245p76_orx_bw400_or491p52_dc245p76"

src = (prof / "talise_config.c").read_text()

def sub(old, new, count=1, nth=None):
    global src
    n = src.count(old)
    if nth is None:
        if n != count:
            sys.exit(f"profile patch: expected {count}x {old!r}, found {n}")
        src = src.replace(old, new)
    else:
        idx = -1
        for _ in range(nth):
            idx = src.index(old, idx + 1)
        src = src[:idx] + new + src[idx + len(old):]

# AD9378-2: no Rx path (framer A unused)
sub(".rxChannels = TAL_RX1RX2,", ".rxChannels = TAL_RXOFF,")
sub(".M = 4,                            /* number of ADCs", ".M = 0,                            /* number of ADCs")
sub(".serializerLanesEnabled = 0x03,", ".serializerLanesEnabled = 0x00,")
# ORx framer B on SERDOUT0/1 (card routing), one ORx input at a time
sub(".serializerLanesEnabled = 0x0C,", ".serializerLanesEnabled = 0x03,")
sub(".obsRxChannelsEnable = TAL_ORX1ORX2,", ".obsRxChannelsEnable = TAL_ORX1,")
(gen / "talise_config.c").write_text(src)
(gen / "talise_config.h").write_text((prof / "talise_config.h").read_text())

def carray(binfile, name, out):
    data = (ext / "fw" / binfile).read_bytes()
    lines = [", ".join(f"0x{b:02x}" for b in data[i:i + 16]) for i in range(0, len(data), 16)]
    (gen / out).write_text(
        f"/* generated from {binfile} ({len(data)} bytes) by scripts/gen_sources.py */\n"
        f"#include <stdint.h>\nconst uint32_t {name}_size = {len(data)};\n"
        f"uint8_t {name}[] = {{\n" + ",\n".join(lines) + "\n};\n")
    print(f"{out}: {len(data)} bytes")

carray("TaliseTxArmFirmware.bin", "armBinary", "arm_binary.c")
carray("TaliseStream.bin", "streamBinary", "stream_binary.c")
