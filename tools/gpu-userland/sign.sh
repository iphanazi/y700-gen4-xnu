#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# sign.sh UNSEALED.tar OUTDIR: on the Mac (Command Line Tools), sign NativeAdrenoMetal.bundle ad hoc and print the CDHashes that go into the
# desktop trust cache (tools/desktop/trust.py takes the bundle's two Mach-O files). Reference A seals the bundle with rcodesign 0.29.0
# (onepluspad-2pro-macos@403128f:userland/metal/prepare-bundle.py:33-35); rcodesign is not on the build host, and an ad hoc signature
# from Apple's codesign is what NativeSoftMetal already boots with (tools/build-drivers.sh:17). Nested code first, then the bundle,
# as prepare-bundle.py says ("Sign nested code first so its final CDHash and requirement enter CodeResources").
set -euo pipefail
T=${1:?unsealed tar from build.py link}; O=${2:?output folder}
[ "$(uname -s)" = Darwin ] || { echo "run this on the Mac"; exit 1; }
[ ! -e "$O/NativeAdrenoMetal.bundle" ] || { echo "$O/NativeAdrenoMetal.bundle exists: move it away first"; exit 1; }
mkdir -p "$O"; S=$(mktemp -d "$O/.sign.XXXXXX"); trap 'rm -rf "$S"' EXIT
tar -C "$S" -xf "$T"
B=$S/NativeAdrenoMetal.bundle
for f in "$B/Contents/MacOS/NativeAdrenoMetal" "$B/Contents/MacOS/libvulkan_freedreno.dylib"; do
  [ "$(lipo -archs "$f")" = arm64e ] || { echo "not arm64e: $f"; exit 1; }
done
codesign -f -s - --timestamp=none "$B/Contents/MacOS/libvulkan_freedreno.dylib"
codesign -f -s - --timestamp=none "$B"
codesign --verify --strict --deep "$B"
mv "$B" "$O/NativeAdrenoMetal.bundle"
for f in NativeAdrenoMetal libvulkan_freedreno.dylib; do
  printf '%s %s\n' "$(codesign -dvvv "$O/NativeAdrenoMetal.bundle/Contents/MacOS/$f" 2>&1 | sed -n 's/^CDHash=//p')" "$f"
done
du -sk "$O/NativeAdrenoMetal.bundle"
