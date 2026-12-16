#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# link-h2.sh: task U4 H2, on the build host in an agent's repo/, after tools/build-kernel.sh, drivers/Y700Usb/build.sh and
# drivers/Y700UsbHostH2/build.sh: out/kc-usbhost2.bin, the collection of out/kc.bin (the software-only Apple kexts) plus Y700Usb (the live USB
# log, which lends the controller through its hand-off) with the HID family it links against, and Y700UsbHostH2. It must be exactly
# tools/usbhost/collection-usbhost2.txt. Never touches out/kc.bin, out/kc-graphics.bin or out/kc-usbhostprobe.bin. Follows tools/usbhost/link.sh
# (task U3) and tools/gpu/link.sh (Y700Usb's KEEP).
set -euo pipefail; cd "$(dirname "$0")/../.."
for f in out/y700-usb/Y700Usb.json out/drivers/Y700UsbHostH2.json; do [ -s "$f" ] || { echo "no $f: build it first"; exit 1; }; done
s() { for f in out/kc.bin out/kc-graphics.bin out/kc-usbhostprobe.bin; do sha256sum "$f" 2>/dev/null || echo "absent $f"; done; }
before=$(s)
KEEP="com.apple.kec.corecrypto com.apple.kec.pthread com.apple.security.AppleImage4 com.apple.driver.AppleMobileFileIntegrity com.apple.security.sandbox com.apple.security.quarantine com.apple.AppleSystemPolicy com.apple.filesystems.apfs com.apple.filesystems.hfs.kext com.apple.AppleFSCompression.AppleFSCompressionTypeZlib com.apple.AppleFSCompression.AppleFSCompressionTypeDataless com.apple.filesystems.tmpfs com.apple.iokit.IOHIDFamily" \
  OUT_NAME=usbhost2 NATIVE="out/y700-usb/Y700Usb.json out/drivers/Y700UsbHostH2.json" LIST=tools/usbhost/collection-usbhost2.txt tools/link-collection.sh
[ "$before" = "$(s)" ] || { echo "another collection changed: refusing"; exit 1; }
ls -la out/kc-usbhost2.bin; sha256sum out/kc-usbhost2.bin
