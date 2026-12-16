#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# gpu-stage.sh: task G2, on the build host in an agent's repo/, after tools/gpu/link.sh. The emulator side of Y700A830, which has no Adreno:
#   1. KC=out/kc-gpu.bin tests/disk.sh 1 (no boot argument): all cases pass; the log says "y700-gpu-stage not set, nothing touched".
#   2. y700-gpu-stage=2 and =6 with our disk out/root: the bring-up does not start (no /chosen/y700-gpu: "no GPU hardware"), the boot finishes
#      (ALL STEPS DONE), no panic, no "bring-up thread started".
#   3. y700-gpu-stage=7 and =1x: refused as not 2..6; y700-gpu-stage=3 with y700-gpu-probe=1: refused (one at a time).
# Exits nonzero when a case fails.
set -u; cd "$(dirname "$0")/.."; bad=0; r=tests/run-in-container.sh; K=out/kc-gpu.bin
ok() { echo "ok   $1"; }; no() { echo "FAIL $1"; bad=1; }
[ -s "$K" ] || { echo "no $K: tools/gpu/link.sh"; exit 1; }
grep -qaF com.y700.driver.Y700A830 "$K" || { echo "$K has no Y700A830"; exit 1; }
for f in out/kc.bin out/kc-graphics.bin out/kc-gpuprobe.bin; do [ ! -e "$f" ] || ! grep -qaF com.y700.driver.Y700A830 "$f" || no "$f must not hold Y700A830"; done
out=$(KC=$K tests/disk.sh 1 2>&1); echo "$out" | sed 's/^/     /' | tail -5
echo "$out" | grep -q '^all passed$' && ok "disk.sh 1 with $K, no stage" || no "disk.sh 1 with $K"
grep -q 'Y700A830: y700-gpu-stage not set, nothing touched' out/klog.txt && ! grep -q 'bring-up thread' out/klog.txt && ok "no stage: nothing touched" || no "no stage: log line"
boot() { KC=$K DISK=out/root tools/bundle.sh qemu "$1" > /dev/null || { no "bundle $1"; return 1; }; rm -f out/klog.txt; $r bash tests/live-log.sh ${S:-60} > /dev/null 2>&1; }
for st in 2 6; do
  boot "y700-gpu-stage=$st" || continue
  grep -q "Y700A830: no GPU hardware, stage $st skipped (no /chosen/y700-gpu in the device tree)" out/klog.txt && ok "stage $st, emulator: skipped" || no "stage $st: skip line"
  grep -q 'ALL STEPS DONE' out/klog.txt && ! grep -qE 'panic\(|FAILED' out/klog.txt && ok "stage $st, emulator: boot finished, no panic" || { no "stage $st: boot"; tail -15 out/klog.txt; }
  ! grep -q 'bring-up thread started\|Y700A830: stage [0-9]' out/klog.txt && ok "stage $st, emulator: no bring-up" || no "stage $st: the bring-up started"
done
for a in "y700-gpu-stage=7:is not 2..6" "y700-gpu-stage=12:is not 2..6" "y700-gpu-stage=3 y700-gpu-probe=1:one at a time"; do
  boot "${a%%:*}" || continue
  grep -q "Y700A830: .*${a#*:}" out/klog.txt && grep -q 'ALL STEPS DONE' out/klog.txt && ok "refused: ${a%%:*}" || no "refusal ${a%%:*}"
done
grep 'Y700A830' out/klog.txt | sed 's/^/     /'
[ $bad = 0 ] && echo "all passed"; exit $bad
