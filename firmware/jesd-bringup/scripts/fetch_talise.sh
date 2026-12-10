#!/usr/bin/env bash
# Fetch the ADI Talise API (no-OS, AD9378-AD9379 API license), the ADRV9008-2 / AD9378-2 Tx ARM
# firmware and the stream image (ADI Linux firmware, ADI Talise firmware license) into ext/.
# These files are not part of this repository; see LICENSES.md.
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd)
ext="$here/ext"
NOOS_REF=2602aeabb1f6b9024f740bead66d528b4bb69997
LINUX_REF=cefb21f2c9fafa72c560800106e14931bec22096
PROFILE=tx_bw400_ir491p52_rx_bw200_or245p76_orx_bw400_or491p52_dc245p76

mkdir -p "$ext"
if [ ! -d "$ext/no-OS/.git" ]; then
	git clone -q --filter=blob:none --no-checkout https://github.com/analogdevicesinc/no-OS.git "$ext/no-OS"
fi
git -C "$ext/no-OS" sparse-checkout set drivers/rf-transceiver/talise/api \
	projects/adrv9009/src/devices/adi_hal "projects/adrv9009/profiles/$PROFILE"
git -C "$ext/no-OS" checkout -q "$NOOS_REF"

mkdir -p "$ext/fw"
for f in TaliseTxArmFirmware.bin TaliseStream.bin TALISE_FIRMWARE_SOFTWARE_LICENSE_AGREEMENT.txt; do
	[ -s "$ext/fw/$f" ] || curl -fsSL -o "$ext/fw/$f" \
		"https://raw.githubusercontent.com/analogdevicesinc/linux/$LINUX_REF/firmware/adrv9009/$f"
done
ls -l "$ext/fw"
