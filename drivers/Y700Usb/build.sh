#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# drivers/Y700Usb/build.sh: compile Y700Usb on the build host (after tools/build-kernel.sh).
# Outputs out/y700-usb/Y700Usb.json, out/y700-usb/Y700Usb/*.o (the default build), out/y700-usb/net/Y700Usb.json and
# out/y700-usb/net/Y700Usb/*.o (the same kext with the CDC-NCM network controller and IONetworkingFamily as a library: only for
# collections that have that family, e.g. NET=1 tools/cpuperf/link-desk.sh), and collection list helpers
# out/y700-usb/collection-usb.txt and out/y700-usb/collection-graphics-usb.txt.
# Kept separate from out/drivers/ so tools/build-drivers.sh's pure-software audit on
# out/drivers/*/*.o stays completely independent regardless of build order.
set -euo pipefail
cd "$(dirname "$0")/../.."
O=out/y700-usb
. tools/where.sh
[ -s "$K/builder/out/k27/kernel.macho" ] || { echo "no kernel in $K: run tools/build-kernel.sh first"; exit 1; }
IMG=$(python3 -c "import tomllib;print(tomllib.load(open('$P/pins/kernel-build.lock.toml','rb'))['container']['image'])")
rm -rf "${O:?}/Y700Usb" "$O/Y700Usb.json" "$O/net"
mkdir -p "$O"

(cd "$P" && python3 -I -c 'import runpy, sys, pathlib as l; runpy.run_path("tools/build")["ensure_kernel_sdk"](l.Path(sys.argv[1]), l.Path(sys.argv[2]))' "$K" "$B/inputs") > "$O/kernel-sdk-usb.log" 2>&1 || { tail -20 "$O/kernel-sdk-usb.log"; exit 1; }

docker run --rm --network none -u "$(id -u):$(id -g)" --tmpfs /build:mode=1777,exec \
  -e HOME=/tmp -e PYTHONDONTWRITEBYTECODE=1 -e SOURCE_DATE_EPOCH=1794009600 -e CCACHE_DISABLE=1 \
  -v "$K/builder:/build/builder:ro" \
  -v "$B/out/m0-erhai-2/driver-inputs:/build/driver-inputs:ro" \
  -v "$P:/project:ro" \
  -v "$B:/y:ro" \
  -v "$PWD:/w" \
  -w /build/builder "$IMG" python3 /w/drivers/Y700Usb/compile.py

(cat data/collection.txt; printf '%s\n' \
  'com.apple.iokit.IOHIDEventDriver 2.0.0 (no code)' \
  'com.apple.iokit.IOHIDEventDriverSafeBoot 2.0.0 (no code)' \
  'com.apple.iokit.IOHIDFamily 2.0.0' \
  'com.apple.iokit.IOHIDSystem 2.0.0 (no code)' \
  'com.apple.iokit.IOReportFamily 47' \
  'com.unixnu.driver.Y700Usb 1.0.0') | LC_ALL=C sort -u > "$O/collection-usb.txt"
(cat data/collection-graphics.txt; echo com.unixnu.driver.NativeGopDisplay 1.0.0; echo com.unixnu.driver.NativeSoftGpu 1.0.0; echo com.unixnu.driver.Y700Usb 1.0.0) | LC_ALL=C sort -u > "$O/collection-graphics-usb.txt"
sha256sum "$O"/Y700Usb/*.o "$O"/net/Y700Usb/*.o
echo 'Base+HID KC: KEEP="com.apple.kec.corecrypto com.apple.kec.pthread com.apple.security.AppleImage4 com.apple.driver.AppleMobileFileIntegrity com.apple.security.sandbox com.apple.security.quarantine com.apple.AppleSystemPolicy com.apple.filesystems.apfs com.apple.filesystems.hfs.kext com.apple.AppleFSCompression.AppleFSCompressionTypeZlib com.apple.AppleFSCompression.AppleFSCompressionTypeDataless com.apple.filesystems.tmpfs com.apple.iokit.IOHIDFamily" NATIVE="out/y700-usb/Y700Usb.json" LIST=out/y700-usb/collection-usb.txt tools/link-collection.sh'
echo 'Graphics KC: NATIVE="out/drivers/NativeGopDisplay.json out/drivers/NativeSoftGpu.json out/y700-usb/Y700Usb.json" LIST=out/y700-usb/collection-graphics-usb.txt tools/link-collection.sh graphics'
