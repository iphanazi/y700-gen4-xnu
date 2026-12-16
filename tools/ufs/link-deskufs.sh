#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# link-deskufs.sh: task K4, on the build host in an agent's repo/, after tools/build-kernel.sh, tools/build-drivers.sh, drivers/Y700Services/build.sh,
# drivers/Desktop/build.sh and drivers/Y700Ufs/build.sh: out/kc-deskufs.bin, the tablet's desktop collection (docs/tablet-desktop.md 3.1). K1's desktop
# collection (tools/desktop/link.sh) without NativeVirtioBlock and with Y700Ufs: the system volumes come from macos_root through the read-only block layer
# (SHNGROOT windows), the Data volume from the seed (NativeRamBlock, whose UFS store calls answer "no store"). It must be exactly
# tools/ufs/collection-deskufs.txt. It holds a storage driver, so it may boot only the desktop's seed (tools/mkadt.py --desktop), never Apple's
# RestoreRamDisk or BaseSystem. out/kc.bin, out/kc-graphics.bin, out/kc-desktop.bin and out/kc-ufs.bin are never touched.
# USB=1 (desk2): the same with K3's USB live log Y700Usb (drivers/Y700Usb/build.sh first) into out/kc-deskufsusb.bin, exactly
# tools/ufs/collection-deskufs-usb.txt; then out/kc-deskufs.bin is not touched either (and the other way round).
# GPU=1 (with USB=1; G7/G8, desk3): desk2's collection without NativeSoftGpu and with the GPU driver Y700A830 and its firmware
# (drivers/Y700A830/build.sh first) into out/kc-deskgpu.bin, exactly tools/ufs/collection-deskgpu.txt; the other two are not touched.
# TOUCH=1 (with GPU=1 USB=1; desk7t): the same plus K5f's touch driver Y700Touch (drivers/Y700Touch/build.sh first) into
# out/kc-deskgputouch.bin, exactly tools/ufs/collection-deskgputouch.txt; out/kc-deskgpu.bin and the others are not touched.
set -euo pipefail; cd "$(dirname "$0")/../.."
KEEP="com.apple.kec.corecrypto com.apple.kec.pthread com.apple.security.AppleImage4 com.apple.driver.AppleMobileFileIntegrity com.apple.security.sandbox com.apple.security.quarantine com.apple.AppleSystemPolicy com.apple.filesystems.apfs com.apple.filesystems.hfs.kext com.apple.AppleFSCompression.AppleFSCompressionTypeZlib com.apple.AppleFSCompression.AppleFSCompressionTypeDataless com.apple.filesystems.tmpfs com.apple.iokit.IOTimeSyncFamily com.apple.plugin.IOgPTPPlugin com.apple.driver.AppleCredentialManager"
case "${TOUCH:-0}" in 0) ;; 1) [ "${GPU:-0}" = 1 ] || { echo "TOUCH=1 goes with GPU=1 USB=1"; exit 1; };; *) echo "TOUCH is 0 or 1"; exit 1;; esac
case "${GPU:-0}" in 0) SOFT=NativeSoftGpu;; 1) SOFT=; [ "${USB:-0}" = 1 ] || { echo "GPU=1 goes with USB=1"; exit 1; };; *) echo "GPU is 0 or 1"; exit 1;; esac
N=; for n in NativeGopDisplay $SOFT Y700NullEthernet Y700SoftwareAES Y700KeyStore NativeRamBlock Y700Ufs; do [ -s out/drivers/$n.json ] || { echo "no out/drivers/$n.json"; exit 1; }; N="$N out/drivers/$n.json"; done
case "${USB:-0}" in 0) O=deskufs L=tools/ufs/collection-deskufs.txt X="out/kc-deskufsusb.bin out/kc-deskgpu.bin";;
  1) [ -s out/y700-usb/Y700Usb.json ] || { echo "no out/y700-usb/Y700Usb.json: drivers/Y700Usb/build.sh"; exit 1; }
     N="$N out/y700-usb/Y700Usb.json" O=deskufsusb L=tools/ufs/collection-deskufs-usb.txt X="out/kc-deskufs.bin out/kc-deskgpu.bin"
     if [ "${GPU:-0}" = 1 ]; then [ -s out/drivers/Y700A830.json ] || { echo "no out/drivers/Y700A830.json: drivers/Y700A830/build.sh"; exit 1; }
       N="$N out/drivers/Y700A830.json" O=deskgpu L=tools/ufs/collection-deskgpu.txt X="out/kc-deskufs.bin out/kc-deskufsusb.bin out/kc-deskgputouch.bin"
       if [ "${TOUCH:-0}" = 1 ]; then [ -s out/y700-touch/Y700Touch.json ] || { echo "no out/y700-touch/Y700Touch.json: drivers/Y700Touch/build.sh"; exit 1; }
         N="$N out/y700-touch/Y700Touch.json" O=deskgputouch L=tools/ufs/collection-deskgputouch.txt X="out/kc-deskufs.bin out/kc-deskufsusb.bin out/kc-deskgpu.bin"; fi; fi;;
  *) echo "USB is 0 or 1"; exit 1;; esac
s() { for f in out/kc.bin out/kc-graphics.bin out/kc-desktop.bin out/kc-ufs.bin $X; do sha256sum "$f" 2>/dev/null || echo "absent $f"; done; }
before=$(s)
OUT_NAME=$O KEEP="$KEEP" NATIVE="${N# }" LIST=$L tools/link-collection.sh graphics
[ "$before" = "$(s)" ] || { echo "another collection changed: refusing"; exit 1; }
ls -la out/kc-$O.bin; sha256sum out/kc-$O.bin
