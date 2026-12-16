#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# powerprobe.sh: task P1, on the build host in an agent's repo/, after drivers/Y700PowerProbe/build.sh and tools/powerprobe/link.sh. The emulator
# side of the read-only power and USB-C probe, which has no Qualcomm hardware: Y700PowerProbe must touch nothing there. Ported from tests/usbhostprobe.sh (task U3).
#   1. KC=out/kc-powerprobe.bin tests/disk.sh 1 (no boot argument): all cases pass; the log says "y700-power-probe not set, nothing touched".
#   2. y700-power-probe=2 with our disk out/root: the probe skips (not the tablet: virtio-gpu, the 62.5 MHz timer, low DRAM or a non-Qualcomm
#      CPU), the boot finishes (ALL STEPS DONE), no panic, no register read.
#   3. y700-power-probe=3 (not 1 or 2): refused before anything else, nothing touched.
# Exits nonzero when a case fails. Leaves out/BOOT-qemu.BIN behind (bundle.sh rebuilds it every time).
set -u; cd "$(dirname "$0")/.."; bad=0; r=tests/run-in-container.sh; K=out/kc-powerprobe.bin
ok() { echo "ok   $1"; }; no() { echo "FAIL $1"; bad=1; }
[ -s "$K" ] || { echo "no $K: tools/powerprobe/link.sh"; exit 1; }
grep -qaF com.y700.driver.Y700PowerProbe "$K" || { echo "$K has no Y700PowerProbe"; exit 1; }
for f in out/kc.bin out/kc-graphics.bin; do [ ! -e "$f" ] || ! grep -qaF com.y700.driver.Y700PowerProbe "$f" || no "$f must not hold Y700PowerProbe"; done

# 1.
out=$(KC=$K tests/disk.sh 1 2>&1); echo "$out" | sed 's/^/     /'
echo "$out" | grep -q '^all passed$' && ok "disk.sh 1 with $K, probe off" || no "disk.sh 1 with $K"
grep -q 'Y700PowerProbe: y700-power-probe not set, nothing touched' out/klog.txt && ! grep -q 'Y700PowerProbe: probe start' out/klog.txt && ok "off: nothing touched" || no "off: log line"

# 2.
KC=$K DISK=out/root tools/bundle.sh qemu "y700-power-probe=2" > /dev/null || no "bundle with y700-power-probe=2"
rm -f out/klog.txt; $r bash tests/live-log.sh ${S:-60} > /dev/null 2>&1
grep -q 'Y700PowerProbe: no tablet hardware, probe skipped' out/klog.txt && ok "on, emulator: probe skipped" || no "on, emulator: skip line"
grep -q 'ALL STEPS DONE' out/klog.txt && ! grep -qE 'panic\(|FAILED' out/klog.txt && ok "on, emulator: boot finished, no panic" || { no "on, emulator: boot"; tail -15 out/klog.txt; }
! grep -q 'Y700PowerProbe: probe start' out/klog.txt && ok "on, emulator: no register read" || no "on, emulator: the probe started"
grep 'Y700PowerProbe' out/klog.txt | sed 's/^/     /'

# 3.
KC=$K DISK=out/root tools/bundle.sh qemu "y700-power-probe=3" > /dev/null || no "bundle with y700-power-probe=3"
rm -f out/klog.txt; $r bash tests/live-log.sh ${S:-60} > /dev/null 2>&1
grep -q 'Y700PowerProbe: y700-power-probe=3 is not 1 or 2; nothing touched' out/klog.txt && ok "=3: refused" || no "=3: refusal line"
grep -q 'ALL STEPS DONE' out/klog.txt && ! grep -qE 'panic\(' out/klog.txt && ok "=3: boot finished" || no "=3: boot"

[ $bad = 0 ] && echo "all passed" || echo "some failed"; exit $bad
