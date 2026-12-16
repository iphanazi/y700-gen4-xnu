#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# disk.sh [RUNS]: on the build host, boots the real kernel (out/kc.bin) in the emulator: with the memory root disk on one core, RUNS times on
# eight cores, and without a disk, where it must wait for one. Exits nonzero when a case fails. ARGS= adds boot arguments to every case.
set -u; cd "$(dirname "$0")/.."; bad=0; r="tests/run-in-container.sh"
try() { n=$1 want=$2 opt=$3; rm -f out/klog.txt; $r env X="$opt" bash tests/live-log.sh ${S:-60} >/dev/null 2>&1
  if [ -s out/klog.txt ] && grep -qE "$want" out/klog.txt && ! grep -qE "FAILED|panic\(" out/klog.txt; then echo "ok   $n"; else echo "FAIL $n"; tail -15 out/klog.txt; bad=1; fi; }
pack() { tools/bundle.sh qemu "$*${ARGS:+ $ARGS}" >/dev/null || { echo "FAIL bundle: $*"; exit 1; }; }
$r bash loader/build.sh >/dev/null && $r bash tools/mkramdisk.sh >/dev/null || exit 1
DISK=out/root pack; try "memory disk, one core" "ALL STEPS DONE" ""
DISK=out/root pack "sheng-smp=1"; for i in $(seq ${1:-3}); do try "memory disk, eight cores, run $i" "children ran on CPUs 0 1 2 3 4 5 6 7, 8 in all" "-smp 8"; grep -q "ALL STEPS DONE" out/klog.txt || { echo "FAIL not finished"; bad=1; }; done
pack; try "no disk" "Waiting on .*IOMedia" ""
[ $bad = 0 ] && echo "all passed"; exit $bad
