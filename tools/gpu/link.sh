#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# link.sh: task G2, on the build host in an agent's repo/, after tools/build-kernel.sh, drivers/Y700GpuProbe/build.sh, drivers/Y700Usb/build.sh
# and drivers/Y700A830/build.sh: out/kc-gpu.bin, G0's collection (out/kc-gpuprobe.bin's: the software-only Apple kexts and the read-only
# probe) plus Y700A830 and Y700Usb (the live USB log) with the HID family main's Y700Usb links against (drivers/Y700Usb/build.sh, K5b). It must be exactly tools/gpu/collection-gpu.txt. Never touches out/kc.bin,
# out/kc-graphics.bin or out/kc-gpuprobe.bin. Follows tools/gpuprobe/link.sh.
set -euo pipefail; cd "$(dirname "$0")/../.."
for f in out/drivers/Y700A830.json out/drivers/Y700GpuProbe.json out/y700-usb/Y700Usb.json; do [ -s "$f" ] || { echo "no $f: build it first"; exit 1; }; done
s() { for f in out/kc.bin out/kc-graphics.bin out/kc-gpuprobe.bin; do sha256sum "$f" 2>/dev/null || echo "absent $f"; done; }
before=$(s)
KEEP="com.apple.kec.corecrypto com.apple.kec.pthread com.apple.security.AppleImage4 com.apple.driver.AppleMobileFileIntegrity com.apple.security.sandbox com.apple.security.quarantine com.apple.AppleSystemPolicy com.apple.filesystems.apfs com.apple.filesystems.hfs.kext com.apple.AppleFSCompression.AppleFSCompressionTypeZlib com.apple.AppleFSCompression.AppleFSCompressionTypeDataless com.apple.filesystems.tmpfs com.apple.iokit.IOHIDFamily com.apple.iokit.IOGraphicsFamily" \
  OUT_NAME=gpu NATIVE="out/drivers/Y700A830.json out/drivers/Y700GpuProbe.json out/y700-usb/Y700Usb.json" LIST=tools/gpu/collection-gpu.txt tools/link-collection.sh
[ "$before" = "$(s)" ] || { echo "another collection changed: refusing"; exit 1; }
ls -la out/kc-gpu.bin; sha256sum out/kc-gpu.bin
