#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# smp.sh [RUNS]: on the build host, boots the real kernel (out/kc.bin) with the memory root disk in the emulator (eight cores) for each step of
# smp-mask=, RUNS times, then with a core that does not come up. Exits nonzero when a case fails.
set -u; cd "$(dirname "$0")/.."; bad=0; r="tests/run-in-container.sh"
pack() { DISK=out/root tools/bundle.sh qemu "sheng-smp=1 $1" >/dev/null || { echo "FAIL bundle: $1"; exit 1; }; }
try() { n=$1 cpus=$2 want=$3 smp=${4:-8} parked=${5:-0};   # $6: how many cores the boot arguments ask for
  rm -f out/klog.txt; $r env X="-smp $smp" bash tests/live-log.sh ${S:-40} >/dev/null 2>&1; c=$(wc -w <<< "$cpus")
  up=$(echo $(grep -aoE "^smp: CPU [0-9] arrived" out/klog.txt | cut -d' ' -f3)); e=
  [ "0${up:+ $up}" = "$cpus" ] || e="arrived: $up"
  for w in "ALL STEPS DONE" "ms for the cores, $((c + parked)) of ${6:-$c} active" "CPUs 8 configured, $((c + parked)) active" "children ran on CPUs $cpus, $c in all" "$want"; do grep -qE "$w" out/klog.txt || e="$e; no '$w'"; done
  ! grep -qE "FAILED|panic\(" out/klog.txt || e="$e; a failure or panic"
  if [ -z "$e" ]; then echo "ok   $n"; else echo "FAIL $n: $e"; grep -E "^smp:|^ArmCpu|panic" out/klog.txt; tail -5 out/klog.txt; bad=1; fi; cp out/klog.txt "out/smp-$(tr -c 'a-z0-9\n' - <<< "$n").txt"; }
$r bash loader/build.sh >/dev/null && $r bash tools/mkramdisk.sh >/dev/null || exit 1
for i in $(seq ${1:-3}); do
  pack smp-mask=0x3;  try "two cores, run $i" "0 1" "CPU 7 stays off"
  pack smp-mask=0x43; try "one core of the second cluster, run $i" "0 1 6" "CPU 5 stays off"
  pack smp-mask=0x3f; try "six cores, run $i" "0 1 2 3 4 5" "CPU 6 stays off"
  pack smp-mask=0xff; try "eight cores, run $i" "0 1 2 3 4 5 6 7" "CPU 7 arrived"
done
pack ""; try "core 4 missing, CPU_ON refuses" "0 1 2 3" "CPU 4 is STUCK after 0 ms: in the kernel no" 4 0 8
python3 -I tests/stuck.py out/BOOT-qemu.BIN vector 4 && try "core 4 stops before the kernel" "0 1 2 3" "CPU 4 is STUCK after 5000 ms: in the kernel no" 8 0 8 || bad=1
pack ""; python3 -I tests/stuck.py out/BOOT-qemu.BIN gic 4 && try "core 4 parked without its interrupt controller" "0 1 2 3" "CPU 4 is STUCK after 5000 ms: in the kernel yes, ArmCpu step 5 fail 2" 8 1 8 || bad=1   # XNU counts a parked core as active
pack ""; python3 -I tests/stuck.py out/BOOT-qemu.BIN call 1 && rm -f out/klog.txt && { $r env X="-smp 8" bash tests/live-log.sh ${S:-40} >/dev/null 2>&1
  l=$(grep "^smp:" out/klog.txt | tail -1); [ "$l" = "smp: CPU 1 (MPIDR 0x1): calling CPU_ON" ] && echo "ok   CPU_ON never returns" || { echo "FAIL CPU_ON never returns: $l"; bad=1; }; } || bad=1
i=0; for w in "start a child: FAILED, errno 35" "a child ended by itself: FAILED" "a child did not end in time: FAILED" "init-break=: FAILED, errno 22" "init-break=: FAILED, errno 22"; do   # the test program must report these
  i=$((i + 1)); v=$i; [ $i = 4 ] && v=3x; [ $i = 5 ] && v=4294967296; pack "smp-mask=0x3 init-break=$v"; rm -f out/klog.txt; $r env X="-smp 8" bash tests/live-log.sh ${S:-40} >/dev/null 2>&1
  grep -q "$w" out/klog.txt && grep -q "ALL STEPS DONE" out/klog.txt && echo "ok   reported: $w" || { echo "FAIL not reported: $w"; grep "Y700 init" out/klog.txt | tail -8; bad=1; }; done
for a in piano-reset-to=bootloader piano-boot-guard=60 piano-rtc=1 piano-sleep=1 piano-reset-cause-sdam=0x6e; do
  DISK= tools/bundle.sh y700 $a 2>&1 | grep -q "write to the PMIC" && [ ! -e out/BOOT-y700.BIN ] && echo "ok   refused, writes to the PMIC: $a" || { echo "FAIL accepted: $a"; bad=1; }; done
[ $bad = 0 ] && echo "all passed"; exit $bad
