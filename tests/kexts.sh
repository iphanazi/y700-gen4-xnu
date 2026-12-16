#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# kexts.sh [graphics]: on the build host, boots the collection of tools/link-collection.sh [graphics] in the emulator with ramdisk/kexts.c as process 1, on one core
# and on eight. It must mount a tmpfs and use it, the kernel's log must say that every kext of the list that has code has started, and the I/O registry
# must hold the service objects that the kexts below make. KC and LIST override the collection and its list, ONE=1 leaves out
# the eight cores. Exits nonzero when something is missing.
set -u; cd "$(dirname "$0")/.."; r="tests/run-in-container.sh"; bad=0; N=${1:+-$1}; export KC=${KC:-out/kc$N.bin}; LIST=${LIST:-data/collection$N.txt}
P=; while read -r k c; do ! grep -q "^$k " "$LIST" || P=$P,$c; done <<'C'
com.apple.filesystems.hfs.kext com_apple_filesystems_hfs
com.apple.filesystems.apfs com_apple_filesystems_apfs
com.apple.iokit.IOSurface IOSurfaceRoot
com.apple.iokit.IOGraphicsFamily IODisplayWrangler
com.apple.iokit.IOReportFamily IOReportHub
com.apple.iokit.IOHIDFamily IOHIDSystem
com.apple.iokit.IOHIDFamily IOHIDResource
com.apple.driver.AppleDiskImages2 AppleDiskImagesController
com.apple.filesystems.lifs com_apple_filesystems_lifs
C
$r bash -c 'bash loader/build.sh && clang --target=aarch64-none-elf -std=gnu11 -O2 -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -Wno-misleading-indentation -ffreestanding -fno-stack-protector \
  -fno-builtin -fno-pic -c ramdisk/kexts.c -o out/kexts.o && ld.lld -T ramdisk/link.ld -o out/kexts.elf out/kexts.o && python3 tools/mkramdisk.py out/kexts.elf out/kexts' > /dev/null || { echo "FAIL build"; exit 1; }
run() { n=$1 opt=$2; shift 2; rm -f out/klog.txt; DISK=out/kexts tools/bundle.sh qemu "kextlog=0x2c kext-paths=${P#,} $*" > /dev/null && $r env MEM=${MEM:-2048} X="$opt" bash tests/live-log.sh ${S:-60} > /dev/null 2>&1; e=
  perl -0pi -e 's/\n+----- latest part of the log -----\n//' out/klog.txt      # the second part goes on where the first ends, often within a line
  grep -q "ALL KEXT STEPS DONE" out/klog.txt || e="the steps did not finish; "; ! grep -qE "FAILED|panic\(" out/klog.txt || e="${e}a failure or a panic; "
  while read -r k v; do grep -qF "Kext $k is now started." out/klog.txt || e="${e}not started: $k; "; done < <(grep -vE "no code|com.apple.kernel" "$LIST")
  cp out/klog.txt "out/kexts-$n.txt"; if [ -z "$e" ]; then echo "ok   $n"; else echo "FAIL $n: $e"; tail -${L:-15} out/klog.txt; bad=1; fi; }
run one-core ""; [ -n "${ONE:-}" ] || run eight-cores "-smp 8" sheng-smp=1
[ $bad = 0 ] && echo "all passed"; exit $bad
