#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# link.sh: task U3 H1, on the build host in an agent's repo/, after tools/build-kernel.sh and drivers/Y700UsbHost/build.sh: out/kc-usbhostprobe.bin,
# the collection of out/kc.bin (the software-only Apple kexts, tools/link-collection.sh) plus the read-only USB host probe Y700UsbHost. It must be
# exactly tools/usbhost/collection-usbhostprobe.txt. The probe never goes into out/kc.bin or out/kc-graphics.bin: those are never touched here.
# Ported from tools/gpuprobe/link.sh (task G0). Y700Usb (the live USB log) is not in this collection: the probe's log is the retained log
# (docs/status/u3.md, H1).
set -euo pipefail; cd "$(dirname "$0")/../.."
[ -s out/drivers/Y700UsbHost.json ] || { echo "no out/drivers/Y700UsbHost.json: run drivers/Y700UsbHost/build.sh first"; exit 1; }
s() { for f in out/kc.bin out/kc-graphics.bin; do sha256sum "$f" 2>/dev/null || echo "absent $f"; done; }
before=$(s)
OUT_NAME=usbhostprobe NATIVE=out/drivers/Y700UsbHost.json LIST=tools/usbhost/collection-usbhostprobe.txt tools/link-collection.sh
[ "$before" = "$(s)" ] || { echo "out/kc.bin or out/kc-graphics.bin changed: refusing"; exit 1; }
ls -la out/kc-usbhostprobe.bin; sha256sum out/kc-usbhostprobe.bin
