#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# drivers/Y700Touch/build.sh: compile Y700Touch on the build host (after tools/build-kernel.sh).
# Outputs out/y700-touch/Y700Touch.json, out/y700-touch/Y700Touch/*.o, and collection list
# out/y700-touch/collection-graphics-touch.txt. Kept separate from out/drivers/ so
# tools/build-drivers.sh's pure-software audit on out/drivers/*/*.o is never affected.
set -euo pipefail
cd "$(dirname "$0")/../.."
O=out/y700-touch

if [ "$(uname)" = Darwin ]; then
  echo "Y700Touch is a statically linked kernel object; run on the Linux build host (after tools/build-kernel.sh)." >&2
  exit 2
fi

. tools/where.sh
[ -s "$K/builder/out/k27/kernel.macho" ] || { echo "no kernel in $K: run tools/build-kernel.sh first"; exit 1; }
IMG=$(python3 -c "import tomllib;print(tomllib.load(open('$P/pins/kernel-build.lock.toml','rb'))['container']['image'])")

rm -rf "${O:?}/Y700Touch" "$O/Y700Touch.json"
mkdir -p "$O"

(cd "$P" && python3 -I -c 'import runpy, sys, pathlib as l; runpy.run_path("tools/build")["ensure_kernel_sdk"](l.Path(sys.argv[1]), l.Path(sys.argv[2]))' "$K" "$B/inputs") > "$O/kernel-sdk-touch.log" 2>&1 || { tail -20 "$O/kernel-sdk-touch.log"; exit 1; }

FW_ENV=()
if [ -n "${Y700_TOUCH_FW:-}" ]; then
  FW_ENV=(-e "Y700_TOUCH_FW=$Y700_TOUCH_FW")
fi

docker run --rm --network none -u "$(id -u):$(id -g)" --tmpfs /build:mode=1777,exec \
  -e HOME=/tmp -e PYTHONDONTWRITEBYTECODE=1 -e SOURCE_DATE_EPOCH=1794009600 -e CCACHE_DISABLE=1 \
  "${FW_ENV[@]}" \
  -v "$K/builder:/build/builder:ro" \
  -v "$B/out/m0-erhai-2/driver-inputs:/build/driver-inputs:ro" \
  -v "$P:/project:ro" \
  -v "$B:/y:ro" \
  -v "$PWD:/w" \
  -w /build/builder "$IMG" python3 /w/drivers/Y700Touch/compile.py

(cat data/collection-graphics.txt; echo com.unixnu.driver.NativeGopDisplay 1.0.0; echo com.unixnu.driver.NativeSoftGpu 1.0.0; echo com.y700.driver.Y700Touch 1.0.0) | LC_ALL=C sort -u > "$O/collection-graphics-touch.txt"
sha256sum "$O"/Y700Touch/*.o
echo 'Link graphics+touch: NATIVE="out/drivers/NativeGopDisplay.json out/drivers/NativeSoftGpu.json out/y700-touch/Y700Touch.json" LIST=out/y700-touch/collection-graphics-touch.txt tools/link-collection.sh graphics'
