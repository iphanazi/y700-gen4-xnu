#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# link.sh: task U5, on the build host in an agent's repo/, after tools/build-kernel.sh, drivers/Y700Usb/build.sh,
# drivers/Y700UsbHostH2/build.sh and drivers/Y700UsbOtg/build.sh: out/kc-usbotg.bin, the collection of out/kc.bin (the software-only Apple kexts) plus Y700Usb (the live USB
# log, which lends the controller through its hand-off) with the HID family it links against, Y700UsbHostH2 and Y700UsbOtg. It must be exactly
# tools/usbotg/collection-usbotg.txt. Never touches out/kc.bin, out/kc-graphics.bin or out/kc-usbhostprobe.bin. Follows tools/usbhost/link-h2.sh
# (task U4) and tools/gpu/link.sh (Y700Usb's KEEP).
set -euo pipefail; cd "$(dirname "$0")/../.."
for f in out/y700-usb/Y700Usb.json out/drivers/Y700UsbHostH2.json out/drivers/Y700UsbOtg.json; do [ -s "$f" ] || { echo "no $f: build it first"; exit 1; }; done
s() { for f in out/kc.bin out/kc-graphics.bin out/kc-usbhostprobe.bin; do sha256sum "$f" 2>/dev/null || echo "absent $f"; done; }
before=$(s)
KEEP="com.apple.kec.corecrypto com.apple.kec.pthread com.apple.security.AppleImage4 com.apple.driver.AppleMobileFileIntegrity com.apple.security.sandbox com.apple.security.quarantine com.apple.AppleSystemPolicy com.apple.filesystems.apfs com.apple.filesystems.hfs.kext com.apple.AppleFSCompression.AppleFSCompressionTypeZlib com.apple.AppleFSCompression.AppleFSCompressionTypeDataless com.apple.filesystems.tmpfs com.apple.iokit.IOHIDFamily" \
  OUT_NAME=usbotg NATIVE="out/y700-usb/Y700Usb.json out/drivers/Y700UsbHostH2.json out/drivers/Y700UsbOtg.json" LIST=tools/usbotg/collection-usbotg.txt tools/link-collection.sh
[ "$before" = "$(s)" ] || { echo "another collection changed: refusing"; exit 1; }
ls -la out/kc-usbotg.bin; sha256sum out/kc-usbotg.bin
