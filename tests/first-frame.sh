#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# DISK=PREFIX first-frame.sh [RUNS=3] [BOOT ARGS]: on the build host, boots the kernel (out/kc.bin) with the disk PREFIX.img/.hfs and .tc on eight cores RUNS times
# and judges each boot with tests/frame.py. All must show WindowServer's first frame; exits nonzero otherwise. First one more boot with
# native-gop-display=0, where the display driver stays away: its screenshot is what was on the screen without WindowServer.
# The rest of the environment goes on to tools/bundle.sh, such as its display switch. S= is how long a boot runs (seconds), MEM= the emulator's memory in MiB.
# exec-log=1 makes the kernel report every process that starts or ends. Each boot leaves out/first-frame-N.ppm, .txt (kernel log), .log1 (loader's log) and .out; N=ref is the first one.
set -u; cd "$(dirname "$0")/.."; N=${1:-3}; A="sheng-smp=1 exec-log=1${2:+ $2}"; bad=0; r="tests/run-in-container.sh"; F=out/first-frame
case "$N" in ""|0*|*[!0-9]*) echo "RUNS must be a number from 1: $N"; exit 1;; esac; [ -n "${DISK:-}" ] || { echo "set DISK to the disk's prefix, such as out/root"; exit 1; }
rm -f $F-*; python3 -I tests/frame.py test > $F-test.txt || { echo "FAIL frame.py does not pass its own tests"; tail -5 $F-test.txt; exit 1; }
$r bash loader/build.sh >/dev/null || { echo "FAIL loader"; exit 1; }
pack() { tools/bundle.sh qemu "$1" >/dev/null && [ -s out/BOOT-qemu.BIN ] || { echo "FAIL bundle: $1"; exit 1; }; }
boot() { rm -rf out/klog.txt out/screen.ppm out/last; $r env MEM=${MEM:-6144} X="-smp 8" bash tests/live-log.sh ${S:-400} > $F-$1.out 2>&1     # nothing of an earlier boot may be judged
  cp out/klog.txt $F-$1.txt; cp out/screen.ppm $F-$1.ppm; cp out/last/log1.txt $F-$1.log1
  n=$(grep -ac "^UEFI firmware" out/last/serial.txt); [ "$n" = 1 ] || { echo "FAIL $1: the firmware started ${n:-0} times, so the screenshot and the log may not belong together"; return 1; }
  n=$(grep -cE "^smp: CPU [1-7] arrived" $F-$1.txt); [ "$n" = 7 ] || { echo "FAIL $1: $n of the 7 other cores arrived"; return 1; }; }
pack "$A native-gop-display=0"; boot ref || bad=1
! grep -q "NativeGopDisplay: start" $F-ref.txt || { echo "FAIL ref: the display driver started in spite of native-gop-display=0"; bad=1; }
[ $bad = 0 ] || exit 1
pack "$A"; sha256sum out/kc.bin out/BOOT-qemu.BIN
for i in $(seq $N); do e=0; boot $i || e=1; python3 -I tests/frame.py $F-$i.ppm $F-$i.txt $F-ref.ppm $F-$i.log1 || e=1
  [ $e = 0 ] && echo "ok   run $i" || { echo "FAIL run $i"; bad=1; }; done
[ $bad = 0 ] && echo "all passed. Now look at $F-1.ppm to $F-$N.ppm: a broken picture can pass too, for example a few stray dots"; exit $bad
