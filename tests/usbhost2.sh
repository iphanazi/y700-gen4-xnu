#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# usbhost2.sh: task U4 H2, on the build host in an agent's repo/, after drivers/Y700Usb/build.sh, drivers/Y700UsbHostH2/build.sh and
# tools/usbhost/link-h2.sh. The emulator side of the H2 host session, which has no DWC3: Y700UsbHostH2 must touch nothing there, and Y700Usb with
# y700-usb-handoff=1 must stay as it was (it finds no USB hardware either). Ported from tests/usbhostprobe.sh (task U3).
#   1. KC=out/kc-usbhost2.bin tests/disk.sh 1 (no boot argument): all cases pass; "y700-usbhost not set, nothing touched".
#   2. y700-usbhost=2 y700-usb-console=1 y700-usb-cold=0 y700-usb-smmu=0 y700-usb-handoff=1 with our disk out/root: the session skips (not the tablet), the boot finishes
#      (ALL STEPS DONE), no panic, no session thread.
#   3. y700-usbhost=1 (not 2): refused before anything else, nothing touched; and y700-usb-handoff=1 with cold=1, smmu=1, a port and the PMIC
#      asked for: Y700Usb forces all of them off.
# Exits nonzero when a case fails. Leaves out/BOOT-qemu.BIN behind (bundle.sh rebuilds it every time).
set -u; cd "$(dirname "$0")/.."; bad=0; r=tests/run-in-container.sh; K=out/kc-usbhost2.bin; H=Y700UsbHostH2
ok() { echo "ok   $1"; }; no() { echo "FAIL $1"; bad=1; }
[ -s "$K" ] || { echo "no $K: tools/usbhost/link-h2.sh"; exit 1; }
grep -qaF com.y700.driver.Y700UsbHostH2 "$K" || { echo "$K has no Y700UsbHostH2"; exit 1; }
for f in out/kc.bin out/kc-graphics.bin out/kc-usbhostprobe.bin; do [ ! -e "$f" ] || ! grep -qaF com.y700.driver.Y700UsbHostH2 "$f" || no "$f must not hold Y700UsbHostH2"; done

# 1.
out=$(KC=$K tests/disk.sh 1 2>&1); echo "$out" | sed 's/^/     /'
echo "$out" | grep -q '^all passed$' && ok "disk.sh 1 with $K, session off" || no "disk.sh 1 with $K"
grep -q "$H: y700-usbhost not set, nothing touched" out/klog.txt && ! grep -q "$H: session armed" out/klog.txt && ok "off: nothing touched" || no "off: log line"

# 2.
KC=$K DISK=out/root tools/bundle.sh qemu "y700-usb-console=1 y700-usb-cold=0 y700-usb-smmu=0 y700-usb-handoff=1 y700-usbhost=2 y700-usbhost-at=10" > /dev/null || no "bundle with y700-usbhost=2"
rm -f out/klog.txt; $r bash tests/live-log.sh ${S:-60} > /dev/null 2>&1
grep -q "$H: no USB hardware, session skipped" out/klog.txt && ok "on, emulator: session skipped" || no "on, emulator: skip line"
grep -q 'ALL STEPS DONE' out/klog.txt && ! grep -qE 'panic\(|FAILED' out/klog.txt && ok "on, emulator: boot finished, no panic" || { no "on, emulator: boot"; tail -15 out/klog.txt; }
! grep -qE "$H: (session armed|asking Y700Usb|host switch)" out/klog.txt && ok "on, emulator: no session" || no "on, emulator: the session started"
grep -E "$H|Y700Usb" out/klog.txt | head -20 | sed 's/^/     /'

# 3.
KC=$K DISK=out/root tools/bundle.sh qemu "y700-usbhost=1 y700-usb-console=1 y700-usb-handoff=1 y700-usb-cold=1 y700-usb-smmu=1 y700-usb-port=0 y700-usb-pmic-probe=1 y700-usb-pmic-reset=1" > /dev/null || no "bundle with y700-usbhost=1"
rm -f out/klog.txt; $r bash tests/live-log.sh ${S:-60} > /dev/null 2>&1
grep -q "$H: y700-usbhost=1 is not 2 (the H2 session); nothing touched" out/klog.txt && ok "=1: refused" || no "=1: refusal line"
grep -q "Y700Usb: y700-usb-handoff=1: cold=0 smmu=0 port=-1 pmic-probe=0 pmic-reset=0 forced" out/klog.txt &&
  grep -q "Y700Usb: starting (y700-usb-console=1 cold=0 smmu=0 utmi=1 port=-1 replay=1 pmic-probe=0 pmic-reset=0 " out/klog.txt &&
  ok "hand-off boot: clock, SMMU, port and PMIC arguments forced off" || { no "hand-off boot: forced arguments"; grep "Y700Usb: " out/klog.txt | head; }
grep -q 'ALL STEPS DONE' out/klog.txt && ! grep -qE 'panic\(' out/klog.txt && ok "=1: boot finished" || no "=1: boot"

[ $bad = 0 ] && echo "all passed" || echo "some failed"; exit $bad
