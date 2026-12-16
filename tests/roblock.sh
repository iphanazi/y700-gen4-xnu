#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# roblock.sh: task K4, on the build host, after drivers/Y700Ufs/build.sh, tools/ufs/link.sh and (on a Mac) tools/ufs/mkroblock.sh: the read-only
# block layer (drivers/Y700Ufs/Y700RoBlock.cpp) in the emulator, on the virtio transport (Y700RoVirtio.cpp), with out/kc-ufs.bin, the collection
# the tablet gets. QEMU gives out/roblock.img as a read-only virtio disk; the driver finds the GPT partition "y700test" by name and publishes it as
# a write-protected block device; APFS attaches to the IOMedia; process 1 (ramdisk/init.c, init-apfs=1) mounts its volume read-only on /bin, reads
# the 256 MiB /bin/pattern, and checks that a file cannot be created and that the disk cannot be opened for writing. SMP=1: eight cores.
set -u; cd "$(dirname "$0")/.."; r=tests/run-in-container.sh; bad=0
[ -s out/roblock.img ] || { echo "no out/roblock.img: run tools/ufs/mkroblock.sh on a Mac"; exit 1; }
[ -s out/kc-ufs.bin ] || { echo "no out/kc-ufs.bin: drivers/Y700Ufs/build.sh and tools/ufs/link.sh first"; exit 1; }
$r bash loader/build.sh >/dev/null && $r bash tools/mkramdisk.sh >/dev/null || exit 1
smp=; a=; [ "${SMP:-0}" = 1 ] && { smp="-smp 8"; a="sheng-smp=1"; }
# init-rdisk-sha here too: the 300 MiB disk must be refused by its size, before anything of it is read
VIRTIO=29 KC=out/kc-ufs.bin DISK=out/root tools/bundle.sh qemu "y700-roblock-virtio=1 y700-roblock-part=y700test init-apfs=1 init-rdisk-sha=$(printf '0%.0s' {1..64}) $a ${ARGS:-}" >/dev/null || { echo "FAIL bundle"; exit 1; }
Q="-global virtio-mmio.force-legacy=false -drive if=none,id=t,format=raw,readonly=on,file=/w/out/roblock.img -device virtio-blk-device,drive=t,bus=virtio-mmio-bus.29 $smp"
rm -f out/klog.txt out/roblock-klog.txt; $r env X="$Q" bash tests/live-log.sh "${S:-150}" >/dev/null 2>&1
cp out/klog.txt out/roblock-klog.txt && [ -s out/roblock-klog.txt ] || { echo "FAIL no log from this run"; exit 1; }
K=out/roblock-klog.txt; grep -a "Y700RoBlock\|Y700RoVirtio\|apfs\|APFS\|Y700 init: mount\|/bin\|rdisk\|ALL STEPS\|panic(" "$K" | cut -c1-200 | head -60
# Our IOMedia (diskN, from the driver) and the volume APFS made of it (diskMs1, the volume named Y700TEST of tools/ufs/mkroblock.sh): the mount and
# the refusals must be about these, not about any disk.
n=$(sed -n "s/^Y700RoBlock: virtio test disk: read-only y700test, bytes 2097152+314572800 in 4096-byte blocks, registered, IOMedia disk\([0-9][0-9]*\).*/\1/p" "$K" | head -1)
v=$(sed -n "s/.*: \(disk[0-9][0-9]*s[0-9][0-9]*\) mount-complete volume Y700TEST,.*/\1/p" "$K" | head -1)
for w in "GPT entry 2 'y700test' blocks 512..77311 <- this one" "read-only y700test, bytes 2097152\+314572800 in 4096-byte blocks, registered, IOMedia disk[0-9]+" \
         "Y700 init: mount /dev/${v:-X} \(apfs, mount mode [0-9]\) read-only on /bin: ok" "mounted /dev/${v:-X} on /bin \(apfs, read-only\)" \
         "/bin/pattern: 256 MiB right" "read the whole pattern: ok" "the test volume refuses to be written: ok" \
         "open /dev/rdisk${n:-X} for writing: refused, errno (13|30)([^0-9]|$)" "read /dev/rdisk${n:-X}: 314572800 bytes, larger than 64 MiB, not hashed" \
         "ALL STEPS DONE"; do
  grep -qaE -- "$w" "$K" && echo "ok   $w" || { echo "FAIL $w"; bad=1; }; done
! grep -qa "panic(" "$K" || { echo "FAIL a panic"; bad=1; }
f=$(grep -ac "FAILED" "$K"); [ "$f" = 0 ] || { echo "FAIL $f lines with FAILED"; bad=1; }
# Then the tablet's flow (y700-ufs-publish=proinfo, init-rdisk-sha=): a small partition by name, read end to end through /dev/rdiskN by process 1,
# its SHA-256 compared with the one of the same bytes of the image. "spare" holds known bytes; "65" checks that a name of digits stays a name.
for p in "spare 256 511" "65 77312 77375"; do set -- $p
  sha=$(python3 -I -c "import hashlib, sys; f = open('out/roblock.img', 'rb'); f.seek($2 * 4096); print(hashlib.sha256(f.read(($3 - $2 + 1) * 4096)).hexdigest())")
  VIRTIO=29 KC=out/kc-ufs.bin DISK=out/root tools/bundle.sh qemu "y700-roblock-virtio=1 y700-roblock-part=$1 init-rdisk-sha=$sha $a ${ARGS:-}" >/dev/null || { echo "FAIL bundle"; exit 1; }
  rm -f out/klog.txt out/roblock-$1-klog.txt; $r env X="$Q" bash tests/live-log.sh "${S2:-90}" >/dev/null 2>&1
  cp out/klog.txt out/roblock-$1-klog.txt && [ -s out/roblock-$1-klog.txt ] || { echo "FAIL no log from the run of '$1'"; bad=1; continue; }
  K=out/roblock-$1-klog.txt; grep -a "picked entry\|registered, IOMedia\|Y700 init: read /dev" "$K" | cut -c1-200
  n=$(sed -n "s/^Y700RoBlock: virtio test disk: read-only $1, bytes $(($2 * 4096))+$((($3 - $2 + 1) * 4096)) in 4096-byte blocks, registered, IOMedia disk\([0-9][0-9]*\).*/\1/p" "$K" | head -1)
  for w in "picked entry [0-9]+, start $2, size $(($3 - $2 + 1)) blocks of 4096, name '$1'" \
           "Y700 init: read /dev/rdisk${n:-X}: $((($3 - $2 + 1) * 4096)) bytes, sha256 $sha, match" "ALL STEPS DONE"; do
    grep -qaE -- "$w" "$K" && echo "ok   $w" || { echo "FAIL $w"; bad=1; }; done
  ! grep -qa "panic(\|MISMATCH" "$K" || { echo "FAIL a panic or a mismatch ($1)"; bad=1; }
done
[ $bad = 0 ] && echo "all passed"; exit $bad
