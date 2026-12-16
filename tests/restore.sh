#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# restore.sh: on the build host, boots the real kernel from Apple's restore RAM disk, where launchd's only job at boot is bash instead of the restore program:
# on one core and on eight. A third boot without dyld_flags=8 must stop in Ignition, so the argument is what makes the difference.
# The disk, once, with Apple's two files from inputs/apple-ramdisk/26C5035r (the middle step on a Mac with a copy of out/apple.img):
#   python3 -I tools/apple-image.py unpack 141-22079-021.dmg 141-22079-021.dmg.trustcache out/apple
#   python3 -I tools/apple-image.py bash apple.img bash.delta
#   python3 -I tools/apple-image.py apply out/apple.img bash.delta out/bash
# Never add a storage driver to a kernel that boots this disk. Exits nonzero when a case fails.
set -u; cd "$(dirname "$0")/.."; bad=0; r="tests/run-in-container.sh"; U='^Y700-USER'
[ -s out/bash.img ] || { echo "no out/bash.img: see the top of this script"; exit 1; }
$r bash loader/build.sh >/dev/null || { echo "FAIL loader"; exit 1; }
boot() { DISK=out/bash tools/bundle.sh qemu "$1" >/dev/null || { echo "FAIL bundle"; exit 1; }; rm -f out/klog.txt; $r env MEM=6144 X="$2" bash tests/live-log.sh ${S:-170} >/dev/null 2>&1; }
has() { for w in "$@"; do grep -qE "$w" out/klog.txt || e="$e; no '$w'"; done; }
end() { ! grep -qE "panic\(|restored_external\[|service has crashed|$U BAD" out/klog.txt || e="$e; a panic, a crash or the restore program"; cp out/klog.txt "out/restore-$n.txt"
  if [ -z "$e" ]; then echo "ok   $n"; else echo "FAIL $n: $e"; tail -15 out/klog.txt; bad=1; fi; }
n=one-core e=; boot dyld_flags=8 ""; has "y700: dyld_flags 0x8 for process 1" "^Y700 bash: 42 3" "$U bash 3.* pid [0-9]+ uid 0" "$U ls .*/?bin .*usr" "$U mount /dev/md0 on / \(apfs" "$U cores 8 active 1" "$U end"; end
n=eight-cores e=; boot "dyld_flags=8 sheng-smp=1" "-smp 8"; has "$U bash 3.* uid 0" "$U mount /dev/md0 on / \(apfs" "$U cores 8 active 8" "$U end"; end
n=ignition-stops e=; S=60 boot "" ""; has "libignition: 1:   halt after stage"; ! grep -qE "$U|hello, launchd" out/klog.txt || e="$e; went past Ignition"; end
[ $bad = 0 ] && echo "all passed"; exit $bad
