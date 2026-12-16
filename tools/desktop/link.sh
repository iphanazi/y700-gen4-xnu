#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# link.sh: task K1, on the build host in an agent's repo/, after tools/build-kernel.sh, tools/build-drivers.sh, drivers/Y700Services/build.sh and
# drivers/Desktop/build.sh: the desktop collection out/kc-desktop.bin. That is the graphics collection (tools/link-collection.sh graphics) with E's
# two drivers, K2's three, IOTimeSyncFamily and AppleCredentialManager (K2's desktop list; reference A kernel/config/desktop-kc-keep.txt), and the two
# storage drivers NativeVirtioBlock (read-only virtio disks) and NativeRamBlock (the Data seed). It must be exactly tools/desktop/collection-desktop.txt.
# EMULATOR ONLY, and only for the full system: it holds storage drivers, so it must never boot Apple's RestoreRamDisk or BaseSystem.
set -euo pipefail; cd "$(dirname "$0")/../.."
KEEP="com.apple.kec.corecrypto com.apple.kec.pthread com.apple.security.AppleImage4 com.apple.driver.AppleMobileFileIntegrity com.apple.security.sandbox com.apple.security.quarantine com.apple.AppleSystemPolicy com.apple.filesystems.apfs com.apple.filesystems.hfs.kext com.apple.AppleFSCompression.AppleFSCompressionTypeZlib com.apple.AppleFSCompression.AppleFSCompressionTypeDataless com.apple.filesystems.tmpfs com.apple.iokit.IOTimeSyncFamily com.apple.plugin.IOgPTPPlugin com.apple.driver.AppleCredentialManager"
N=; for n in NativeGopDisplay NativeSoftGpu Y700NullEthernet Y700SoftwareAES Y700KeyStore NativeVirtioBlock NativeRamBlock; do [ -s out/drivers/$n.json ] || { echo "no out/drivers/$n.json"; exit 1; }; N="$N out/drivers/$n.json"; done
# Straight to out/kc-desktop.bin (link-collection.sh OUT_NAME): out/kc-graphics.bin, which the tablet and recovery packages use, is never touched.
G=$(sha256sum out/kc-graphics.bin 2>/dev/null | cut -c1-64 || true)
OUT_NAME=desktop KEEP="$KEEP" NATIVE="${N# }" LIST=tools/desktop/collection-desktop.txt tools/link-collection.sh graphics
[ "$G" = "$(sha256sum out/kc-graphics.bin 2>/dev/null | cut -c1-64 || true)" ] || { echo "out/kc-graphics.bin changed: refusing"; exit 1; }
ls -la out/kc-desktop.bin
