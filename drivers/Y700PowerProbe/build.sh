#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Task P1, on the build host after tools/build-kernel.sh: the read-only power and USB-C probe (drivers/Y700PowerProbe/compile.py, which also audits it) as
# out/drivers/Y700PowerProbe.json and its objects, for tools/powerprobe/link.sh, which links it into out/kc-powerprobe.bin only. Ported from drivers/Y700UsbHost/build.sh.
set -euo pipefail; cd "$(dirname "$0")/../.."; O=out/drivers
[ "$(uname)" != Darwin ] || { echo "run this on the build host" >&2; exit 2; }
. tools/where.sh; [ -s "$K/builder/out/k27/kernel.macho" ] || { echo "no kernel in $K: run tools/build-kernel.sh first"; exit 1; }
IMG=$(python3 -c "import tomllib;print(tomllib.load(open('$P/pins/kernel-build.lock.toml','rb'))['container']['image'])")
rm -rf "${O:?}/Y700PowerProbe" "$O/Y700PowerProbe.json"; mkdir -p "$O"
(cd "$P" && python3 -I -c 'import runpy, sys, pathlib as l; runpy.run_path("tools/build")["ensure_kernel_sdk"](l.Path(sys.argv[1]), l.Path(sys.argv[2]))' "$K" "$B/inputs") > "$O/y700powerprobe-sdk.log" 2>&1 || { tail -20 "$O/y700powerprobe-sdk.log"; exit 1; }
docker run --rm --network none -u "$(id -u):$(id -g)" --tmpfs /build:mode=1777,exec -e HOME=/tmp -e PYTHONDONTWRITEBYTECODE=1 -e SOURCE_DATE_EPOCH=1794009600 -e CCACHE_DISABLE=1 \
  -v "$K/builder:/build/builder:ro" -v "$B/out/m0-erhai-2/driver-inputs:/build/driver-inputs:ro" -v "$P:/project:ro" -v "$B:/y:ro" -v "$PWD:/w" -w /build/builder \
  "$IMG" python3 /w/drivers/Y700PowerProbe/compile.py
sha256sum "$O"/Y700PowerProbe/*.o
