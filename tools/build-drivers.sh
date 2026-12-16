#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# build-drivers.sh: the framebuffer display driver and the software GPU. No arguments; it builds what can be built on the machine it runs on.
# On the build host, after tools/build-kernel.sh and before tools/link-collection.sh: the kexts NativeGopDisplay and NativeSoftGpu (drivers/compile.py), as
# out/drivers/NAME.json and the objects it names, for the collection linker's --native. Nothing else of the reference's drivers is compiled.
# On a Mac with the command line tools: out/drivers/NativeSoftMetal.bundle, the Metal plug-in that Apple's programs load, signed ad hoc. The build host cannot
# link it: its linkers do not know arm64e's signed pointers.
set -euo pipefail; cd "$(dirname "$0")/.."; O=out/drivers
if [ "$(uname)" = Darwin ]; then
  SDK=$(xcrun --sdk macosx --show-sdk-path); P=drivers/NativeSoftMetal; B=$O/NativeSoftMetal.bundle/Contents; rm -rf "$O/NativeSoftMetal.bundle"; mkdir -p "$B/MacOS"
  grep -q "$(shasum -a 256 $P/NativeSoftMetalPlugin.mm | cut -c1-64)" drivers/ORIGIN.toml || { echo "$P is not the version in drivers/ORIGIN.toml"; exit 1; }
  patch -s -F0 -o $O/NativeSoftMetalPlugin.mm $P/NativeSoftMetalPlugin.mm drivers/NativeSoftMetal.patch
  xcrun clang++ -target arm64e-apple-macos14.0 -isysroot "$SDK" -fobjc-arc -O2 -std=c++17 -Wall -Wextra -Werror -Wno-unused-parameter -c $O/NativeSoftMetalPlugin.mm -o $O/NativeSoftMetalPlugin.o
  xcrun ld -arch arm64e -platform_version macos 14.0 "$(xcrun --sdk macosx --show-sdk-version)" -syslibroot "$SDK" -F $P/frameworks -bundle -dead_strip -o "$B/MacOS/NativeSoftMetal" $O/NativeSoftMetalPlugin.o \
    -framework Foundation -framework Metal -framework IOKit -framework CoreFoundation -framework IOGPU -lobjc -lc++ -lSystem
  python3 -c 'import plistlib, sys; open(sys.argv[1], "wb").write(plistlib.dumps(dict(CFBundleIdentifier="com.unixnu.NativeSoftMetal", CFBundleExecutable="NativeSoftMetal", CFBundlePackageType="BNDL",
    CFBundleName="NativeSoftMetal", CFBundleVersion="1", CFBundleShortVersionString="1", NSPrincipalClass="NativeSoftMetalDevice", CFBundleSupportedPlatforms=["MacOSX"], LSMinimumSystemVersion="14.0")))' "$B/Info.plist"
  codesign -f -s - "$B/MacOS/NativeSoftMetal"; codesign -v "$B/MacOS/NativeSoftMetal"; codesign -dvvv "$B/MacOS/NativeSoftMetal" 2>&1 | grep '^CDHash='; echo "$O/NativeSoftMetal.bundle"; exit
fi
. tools/where.sh; [ -s "$K/builder/out/k27/kernel.macho" ] || { echo "no kernel in $K: run tools/build-kernel.sh first"; exit 1; }
IMG=$(python3 -c "import tomllib;print(tomllib.load(open('$P/pins/kernel-build.lock.toml','rb'))['container']['image'])")
for n in NativeGopDisplay NativeSoftGpu; do rm -rf "${O:?}/$n" "$O/$n.json"; done; mkdir -p $O      # a failure must not leave old drivers to be linked
# A kernel from the reference's cache comes without the headers and the recorded compile commands; this fetches them from the same cache entry (15 s, once).
(cd "$P" && python3 -I -c 'import runpy, sys, pathlib as l; runpy.run_path("tools/build")["ensure_kernel_sdk"](l.Path(sys.argv[1]), l.Path(sys.argv[2]))' "$K" "$B/inputs") > $O/kernel-sdk.log 2>&1 || { tail -20 $O/kernel-sdk.log; exit 1; }
# /build is where the kernel was built, and the compile commands recorded there name that path.
docker run --rm --network none -u "$(id -u):$(id -g)" --tmpfs /build:mode=1777,exec -e HOME=/tmp -e PYTHONDONTWRITEBYTECODE=1 -e SOURCE_DATE_EPOCH=1794009600 -e CCACHE_DISABLE=1 -v "$K/builder:/build/builder:ro" \
  -v "$B/out/m0-erhai-2/driver-inputs:/build/driver-inputs:ro" -v "$P:/project:ro" -v "$B:/y:ro" -v "$PWD:/w" -w /build/builder "$IMG" python3 /w/drivers/compile.py
# What a collection with both must hold, for link-collection.sh's LIST.
(cat data/collection-graphics.txt; echo com.unixnu.driver.NativeGopDisplay 1.0.0; echo com.unixnu.driver.NativeSoftGpu 1.0.0) | LC_ALL=C sort > $O/collection.txt
sha256sum $O/*/Native*.o; echo 'now: NATIVE="out/drivers/NativeGopDisplay.json out/drivers/NativeSoftGpu.json" LIST=out/drivers/collection.txt tools/link-collection.sh graphics'
