#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# apfs.sh: on the build host, boots the real kernel from the 368 MiB APFS memory disk (out/apfs.img, made by tools/mkapfs.sh on a Mac from the same
# ramdisk/init.c) in an emulator with 6 GiB and the tablet's room between the kernel and the first hole: on one core and on eight. Also a
# disk with one wrong byte in the big file, which must be noticed. Exits nonzero when a case fails.
set -u; cd "$(dirname "$0")/.."; bad=0; r="tests/run-in-container.sh"
$r bash loader/build.sh >/dev/null && $r bash tools/mkramdisk.sh >/dev/null && cmp out/root.tc out/apfs.tc || { echo "FAIL out/apfs.img has another test program: run tools/mkapfs.sh"; exit 1; }
try() { n=$1 opt=$2; shift 2; rm -f out/klog.txt; $r env MEM=6144 X="$opt" bash tests/live-log.sh ${S:-100} >/dev/null 2>&1; e=
  for w in "mounted /dev/md0 on / \(apfs, read-only\)" "the APFS root refuses to be written: ok" "collect its exit code 42: ok" "ALL STEPS DONE" "$@"; do grep -qE "$w" out/klog.txt || e="$e; no '$w'"; done
  ! grep -q "panic(" out/klog.txt || e="$e; a panic"; f=$(grep -c FAILED out/klog.txt); [ "$f" = "${FAILS:-0}" ] || e="$e; $f FAILED"
  if [ -z "$e" ]; then echo "ok   $n"; else echo "FAIL $n: $e"; tail -15 out/klog.txt; bad=1; fi; cp out/klog.txt "out/apfs-$(tr -c 'a-z0-9\n' - <<< "$n").txt"; }
pack() { DISK=out/apfs tools/bundle.sh qemu "$@" >/dev/null || { echo "FAIL bundle"; exit 1; }; }
pack; try "apfs, one core" "" "pattern: 256 MiB right" "read the whole pattern: ok"
python3 -I - <<'P' || exit 1
import struct
b = bytearray(open('out/BOOT-qemu.BIN', 'rb').read()); at = b.find(struct.pack('<Q', 9000) * 2048); assert at > 0; b[at + 5000] ^= 1; open('out/BOOT-qemu.BIN', 'wb').write(b)
P
FAILS=1 try "apfs, one wrong bit" "" "pattern: 140 MiB right" "read the whole pattern: FAILED"
pack "sheng-smp=1"; try "apfs, eight cores" "-smp 8" "read the whole pattern: ok" "children ran on CPUs 0 1 2 3 4 5 6 7, 8 in all"
[ $bad = 0 ] && echo "all passed"; exit $bad
