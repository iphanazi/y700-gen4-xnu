#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# usbhostprobe.sh: task U3 H1, on the build host in an agent's repo/, after drivers/Y700UsbHost/build.sh and tools/usbhost/link.sh. The emulator
# side of the read-only USB host probe, which has no DWC3: Y700UsbHost must touch nothing there. Ported from tests/gpuprobe.sh (task G0), parts 1-2.
#   1. KC=out/kc-usbhostprobe.bin tests/disk.sh 1 (no boot argument): all cases pass; the log says "y700-usbhost-probe not set, nothing touched".
#   2. y700-usbhost-probe=1 with our disk out/root: the probe skips (not the tablet: virtio-gpu, the 62.5 MHz timer, low DRAM or a non-Qualcomm
#      CPU), the boot finishes (ALL STEPS DONE), no panic, no register read.
#   3. y700-usbhost-probe=2 (not 1): refused before anything else, nothing touched.
# Exits nonzero when a case fails. Leaves out/BOOT-qemu.BIN behind (bundle.sh rebuilds it every time).
set -u; cd "$(dirname "$0")/.."; bad=0; r=tests/run-in-container.sh; K=out/kc-usbhostprobe.bin
ok() { echo "ok   $1"; }; no() { echo "FAIL $1"; bad=1; }
[ -s "$K" ] || { echo "no $K: tools/usbhost/link.sh"; exit 1; }
grep -qaF com.y700.driver.Y700UsbHost "$K" || { echo "$K has no Y700UsbHost"; exit 1; }
for f in out/kc.bin out/kc-graphics.bin; do [ ! -e "$f" ] || ! grep -qaF com.y700.driver.Y700UsbHost "$f" || no "$f must not hold Y700UsbHost"; done

# 1.
out=$(KC=$K tests/disk.sh 1 2>&1); echo "$out" | sed 's/^/     /'
echo "$out" | grep -q '^all passed$' && ok "disk.sh 1 with $K, probe off" || no "disk.sh 1 with $K"
grep -q 'Y700UsbHost: y700-usbhost-probe not set, nothing touched' out/klog.txt && ! grep -q 'Y700UsbHost: probe start' out/klog.txt && ok "off: nothing touched" || no "off: log line"

# 2.
KC=$K DISK=out/root tools/bundle.sh qemu "y700-usbhost-probe=1" > /dev/null || no "bundle with y700-usbhost-probe=1"
rm -f out/klog.txt; $r bash tests/live-log.sh ${S:-60} > /dev/null 2>&1
grep -q 'Y700UsbHost: no USB hardware, probe skipped' out/klog.txt && ok "on, emulator: probe skipped" || no "on, emulator: skip line"
grep -q 'ALL STEPS DONE' out/klog.txt && ! grep -qE 'panic\(|FAILED' out/klog.txt && ok "on, emulator: boot finished, no panic" || { no "on, emulator: boot"; tail -15 out/klog.txt; }
! grep -q 'Y700UsbHost: probe start' out/klog.txt && ok "on, emulator: no register read" || no "on, emulator: the probe started"
grep 'Y700UsbHost' out/klog.txt | sed 's/^/     /'

# 3.
KC=$K DISK=out/root tools/bundle.sh qemu "y700-usbhost-probe=2" > /dev/null || no "bundle with y700-usbhost-probe=2"
rm -f out/klog.txt; $r bash tests/live-log.sh ${S:-60} > /dev/null 2>&1
grep -q 'Y700UsbHost: y700-usbhost-probe=2 is not 1 (probe); nothing touched' out/klog.txt && ok "=2: refused" || no "=2: refusal line"
grep -q 'ALL STEPS DONE' out/klog.txt && ! grep -qE 'panic\(' out/klog.txt && ok "=2: boot finished" || no "=2: boot"

[ $bad = 0 ] && echo "all passed" || echo "some failed"; exit $bad
