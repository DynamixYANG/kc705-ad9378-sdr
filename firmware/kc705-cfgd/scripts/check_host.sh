#!/usr/bin/env bash
# Compile and link kc705-cfgd (Talise backend, MicroBlaze main) with the host gcc, as a check without
# Vitis: catches type errors against the real Talise API and missing symbols. The binary does not run
# on the host (it dereferences the MicroBlaze register addresses). Needs jesd-bringup ext/ and build/gen/.
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd)
root=$(cd "$here/../.." && pwd)
jb="$root/firmware/jesd-bringup"
api="$jb/ext/no-OS/drivers/rf-transceiver/talise/api"
hal="$jb/ext/no-OS/projects/adrv9009/src/devices/adi_hal"
[ -d "$api" ] && [ -f "$jb/build/gen/talise_config.c" ] || { echo "run $jb/scripts/fetch_talise.sh and gen_sources.py first"; exit 1; }
out=$(mktemp -d)
inc=(-I"$root/common/include" -I"$jb/src" -I"$jb/build/gen" -I"$api" -I"$hal")
for f in "$here"/src/{main,rpc_server,use_case,radio_talise}.c "$jb"/src/{board,spi,ad9528,jesd,talise_hal_kc705}.c; do
	gcc -std=gnu99 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-int-to-pointer-cast "${inc[@]}" -c "$f" -o "$out/$(basename "$f" .c).o"
done
for f in "$api"/*.c "$jb"/build/gen/*.c; do
	gcc -std=gnu99 -w "${inc[@]}" -c "$f" -o "$out/api_$(basename "$f" .c).o"
done
gcc -o "$out/kc705_cfgd_host_check" "$out"/*.o
echo "OK: kc705-cfgd compiles and links against the Talise API ($out)"
