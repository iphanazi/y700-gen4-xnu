#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# link.sh: task WF, on the build host in an agent's repo/, after tools/build-kernel.sh, drivers/Y700Usb/build.sh and drivers/Y700Wifi/build.sh:
# out/kc-wifi.bin = the software-only Apple kexts and the HID family (as G2's tools/gpu/link.sh, without the graphics family), Y700Usb for
# the live USB log, Y700Wifi and its eight firmware holders Y700WifiFw0..7 (1 MiB of the embedded firmware each). It must be exactly tools/wifi/collection-wifi.txt. Never touches any other collection.
set -euo pipefail; cd "$(dirname "$0")/../.."
for f in out/y700-usb/Y700Usb.json out/y700-wifi/Y700Wifi.json out/y700-wifi/Y700WifiFw7.json; do [ -s "$f" ] || { echo "no $f: build it first"; exit 1; }; done
s() { for f in out/kc.bin out/kc-graphics.bin out/kc-gpuprobe.bin out/kc-gpu.bin; do sha256sum "$f" 2>/dev/null || echo "absent $f"; done; }
before=$(s)
KEEP="com.apple.kec.corecrypto com.apple.kec.pthread com.apple.security.AppleImage4 com.apple.driver.AppleMobileFileIntegrity com.apple.security.sandbox com.apple.security.quarantine com.apple.AppleSystemPolicy com.apple.filesystems.apfs com.apple.filesystems.hfs.kext com.apple.AppleFSCompression.AppleFSCompressionTypeZlib com.apple.AppleFSCompression.AppleFSCompressionTypeDataless com.apple.filesystems.tmpfs com.apple.iokit.IOHIDFamily" \
  OUT_NAME=wifi NATIVE="out/y700-usb/Y700Usb.json $(for n in 0 1 2 3 4 5 6 7; do printf "out/y700-wifi/Y700WifiFw%s.json " $n; done)out/y700-wifi/Y700Wifi.json" LIST=tools/wifi/collection-wifi.txt tools/link-collection.sh
[ "$before" = "$(s)" ] || { echo "another collection changed: refusing"; exit 1; }
ls -la out/kc-wifi.bin; sha256sum out/kc-wifi.bin
