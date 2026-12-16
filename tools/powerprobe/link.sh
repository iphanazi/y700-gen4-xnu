#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# link.sh: task P1, on the build host in an agent's repo/, after tools/build-kernel.sh and drivers/Y700PowerProbe/build.sh: out/kc-powerprobe.bin,
# the collection of out/kc.bin (the software-only Apple kexts, tools/link-collection.sh) plus the read-only power and USB-C probe Y700PowerProbe. It must be
# exactly tools/powerprobe/collection-powerprobe.txt. The probe never goes into out/kc.bin or out/kc-graphics.bin: those are never touched here.
# Ported from tools/usbhost/link.sh (task U3). Y700Usb (the live USB log) is not in this collection: the probe's log is the retained log
# (docs/status/p1.md).
set -euo pipefail; cd "$(dirname "$0")/../.."
[ -s out/drivers/Y700PowerProbe.json ] || { echo "no out/drivers/Y700PowerProbe.json: run drivers/Y700PowerProbe/build.sh first"; exit 1; }
s() { for f in out/kc.bin out/kc-graphics.bin; do sha256sum "$f" 2>/dev/null || echo "absent $f"; done; }
before=$(s)
OUT_NAME=powerprobe NATIVE=out/drivers/Y700PowerProbe.json LIST=tools/powerprobe/collection-powerprobe.txt tools/link-collection.sh
[ "$before" = "$(s)" ] || { echo "out/kc.bin or out/kc-graphics.bin changed: refusing"; exit 1; }
ls -la out/kc-powerprobe.bin; sha256sum out/kc-powerprobe.bin
