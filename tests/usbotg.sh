#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# usbotg.sh: task U5, on the build host in an agent's repo/, after drivers/Y700UsbOtg/build.sh and tools/usbotg/link.sh. The emulator
# side of the OTG session, which has no Qualcomm hardware: Y700UsbOtg must touch nothing there. Ported from tests/powerprobe.sh (task P1).
#   1. KC=out/kc-usbotg.bin tests/disk.sh 1 (no boot argument): all cases pass; the log says "y700-usbotg not set, nothing touched".
#   2. y700-usbotg=3 with our disk out/root: the probe skips (not the tablet: virtio-gpu, the 62.5 MHz timer, low DRAM or a non-Qualcomm
#      CPU), the boot finishes (ALL STEPS DONE), no panic, no register read.
#   3. y700-usbotg=4 (not 1, 2 or 3): refused before anything else, nothing touched.
# Exits nonzero when a case fails. Leaves out/BOOT-qemu.BIN behind (bundle.sh rebuilds it every time).
set -u; cd "$(dirname "$0")/.."; bad=0; r=tests/run-in-container.sh; K=out/kc-usbotg.bin
ok() { echo "ok   $1"; }; no() { echo "FAIL $1"; bad=1; }
[ -s "$K" ] || { echo "no $K: tools/usbotg/link.sh"; exit 1; }
grep -qaF com.y700.driver.Y700UsbOtg "$K" || { echo "$K has no Y700UsbOtg"; exit 1; }
for f in out/kc.bin out/kc-graphics.bin; do [ ! -e "$f" ] || ! grep -qaF com.y700.driver.Y700UsbOtg "$f" || no "$f must not hold Y700UsbOtg"; done

# 1.
out=$(KC=$K tests/disk.sh 1 2>&1); echo "$out" | sed 's/^/     /'
echo "$out" | grep -q '^all passed$' && ok "disk.sh 1 with $K, session off" || no "disk.sh 1 with $K"
grep -q 'Y700UsbOtg: y700-usbotg not set, nothing touched' out/klog.txt && ! grep -q 'Y700UsbOtg: session armed' out/klog.txt && ok "off: nothing touched" || no "off: log line"

# 2.
KC=$K DISK=out/root tools/bundle.sh qemu "y700-usbotg=3" > /dev/null || no "bundle with y700-usbotg=3"
rm -f out/klog.txt; $r bash tests/live-log.sh ${S:-60} > /dev/null 2>&1
grep -q 'Y700UsbOtg: no tablet hardware, session skipped' out/klog.txt && ok "on, emulator: session skipped" || no "on, emulator: skip line"
grep -q 'ALL STEPS DONE' out/klog.txt && ! grep -qE 'panic\(|FAILED' out/klog.txt && ok "on, emulator: boot finished, no panic" || { no "on, emulator: boot"; tail -15 out/klog.txt; }
! grep -q 'Y700UsbOtg: session armed' out/klog.txt && ok "on, emulator: no register read" || no "on, emulator: the session armeded"
grep 'Y700UsbOtg' out/klog.txt | sed 's/^/     /'

# 3.
KC=$K DISK=out/root tools/bundle.sh qemu "y700-usbotg=4" > /dev/null || no "bundle with y700-usbotg=4"
rm -f out/klog.txt; $r bash tests/live-log.sh ${S:-60} > /dev/null 2>&1
grep -q 'Y700UsbOtg: y700-usbotg=4 is not 1, 2 or 3; nothing touched' out/klog.txt && ok "=4: refused" || no "=4: refusal line"
grep -q 'ALL STEPS DONE' out/klog.txt && ! grep -qE 'panic\(' out/klog.txt && ok "=4: boot finished" || no "=4: boot"

[ $bad = 0 ] && echo "all passed" || echo "some failed"; exit $bad
