#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Task WF, on the build host after tools/build-kernel.sh: Y700Wifi (drivers/Y700Wifi/compile.py, which also
# checks and audits it) as out/y700-wifi/Y700Wifi.json and its objects, for tools/wifi/link.sh. FW= is the firmware folder (default
# $B/inputs/firmware/y700-wifi-20261213), mounted read only; every file must match data/y700-wifi-board.toml. It goes into the objects only.
set -euo pipefail; cd "$(dirname "$0")/../.."; O=out/y700-wifi
[ "$(uname)" != Darwin ] || { echo "run this on the build host" >&2; exit 2; }
. tools/where.sh; [ -s "$K/builder/out/k27/kernel.macho" ] || { echo "no kernel in $K: run tools/build-kernel.sh first"; exit 1; }
FW=${FW:-$B/inputs/firmware/y700-wifi-20261213}; [ -d "$FW" ] || { echo "no firmware folder $FW"; exit 1; }
IMG=$(python3 -c "import tomllib;print(tomllib.load(open('$P/pins/kernel-build.lock.toml','rb'))['container']['image'])")
rm -rf "${O:?}"; mkdir -p "$O"
(cd "$P" && python3 -I -c 'import runpy, sys, pathlib as l; runpy.run_path("tools/build")["ensure_kernel_sdk"](l.Path(sys.argv[1]), l.Path(sys.argv[2]))' "$K" "$B/inputs") > "$O/sdk.log" 2>&1 || { tail -20 "$O/sdk.log"; exit 1; }
docker run --rm --network none -u "$(id -u):$(id -g)" --tmpfs /build:mode=1777,exec -e HOME=/tmp -e PYTHONDONTWRITEBYTECODE=1 -e SOURCE_DATE_EPOCH=1794009600 -e CCACHE_DISABLE=1 \
  -v "$K/builder:/build/builder:ro" -v "$B/out/m0-erhai-2/driver-inputs:/build/driver-inputs:ro" -v "$P:/project:ro" -v "$B:/y:ro" -v "$FW:/fw:ro" -v "$PWD:/w" -w /build/builder \
  "$IMG" python3 /w/drivers/Y700Wifi/compile.py
sha256sum "$O"/Y700Wifi/*.o | sha256sum | sed 's/-$/(all objects)/'
