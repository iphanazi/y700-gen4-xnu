#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# stop.sh: on the build host, the real kernel (out/kc.bin) stops on purpose in the emulator (reset-test=) and the saved log must say how it ended.
# The emulator has no Gunyah watchdog, so the hang must end with the kernel's own reset after 90 s. Exits nonzero when a case fails.
set -u; cd "$(dirname "$0")/.."; bad=0; r="tests/run-in-container.sh"
try() { mode=$1 t=$2 log=$3 saved=$4 opt=${5:-}; tools/bundle.sh qemu "reset-test=$mode ${6:-}" >/dev/null || { echo "FAIL bundle"; exit 1; }
  rm -rf out/last out/klog.txt; $r env X="$opt" bash tests/live-log.sh $t >/dev/null 2>&1
  if grep -qE "$log" out/klog.txt && grep -qE "$saved" out/last/log2.txt; then echo "ok   $mode $opt"; else echo "FAIL $mode $opt"; tail -15 out/klog.txt; cat out/last/log2.txt; bad=1; fi; }
$r bash loader/build.sh >/dev/null || exit 1
try hang 170 "every CPU stops now" "stopped .* 90$"
try hang 170 "every CPU stops now" "stopped .* 90$" "-smp 8" "sheng-smp=1"
try panic 90 "a deliberate panic" "stopped .* 0$"
[ $bad = 0 ] && echo "all passed"; exit $bad
