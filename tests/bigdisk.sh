#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# bigdisk.sh: a memory root disk of more than 2 GiB that is not in BOOT.BIN but a file on the card's Linux partition (docs/big-disk.md).
#   bigdisk.sh prog                  on the build host: builds tests/bigdisk.c into out/big.macho and out/big.tc
#   bigdisk.sh make SSH_ARGS HOST    on a Mac, after that: makes the APFS image as tools/mkapfs.sh does and puts it there as out/big.img. MIB= is its size (2251; for
#                                    "real" the same value). Needs that much in $TMPDIR; little goes over the network, as the content compresses to a few MB. Again after a change of bigdisk.c.
#   bigdisk.sh quick                 on the build host: loader and installer only, with a small disk and a stand-in kernel
#   bigdisk.sh real                  on the build host: the rest without quick
#   bigdisk.sh                       on the build host: quick, then the real kernel (out/kc.bin) on one core and on eight, and with one wrong bit
# Exits nonzero when a case fails.
set -u; cd "$(dirname "$0")/.."; bad=0; r="tests/run-in-container.sh"; MIB=${MIB:-2251}; PAT=$((MIB - 151)) BLOCKS=$(((MIB - 151) * 64))     # blocks of 16 KiB
ok() { echo "ok   $1"; }; fail() { echo "FAIL $1"; bad=1; }
# x18 is Apple's: the kernel clears it now and then.
prog() { $r bash -c 'clang --target=aarch64-none-elf -ffixed-x18 -std=gnu11 -O2 -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -Wno-misleading-indentation -ffreestanding -fno-stack-protector -fno-builtin -fno-pic -c tests/bigdisk.c -o out/big.o &&
  ld.lld -T ramdisk/link.ld -o out/big.elf out/big.o && mkdir -p out/big.d && python3 tools/mkramdisk.py out/big.elf out/big.d/big && mv out/big.d/big.tc out/big.d/big.macho out/ && rm -r out/big.d out/big.o'; }

make() { set -e; H=${!#}; O=("${@:1:$#-1}"); R=${Y700_REPO:-y700-macos/${Y700_AGENT:+agents/$Y700_AGENT/}repo}; W=$(mktemp -d)
  attached() { hdiutil info | awk -v p="$W/d.dmg" '/^image-path/ { m = index($0, p) } m && /^\/dev/ && !x { print $1; x = 1 }'; }
  trap 'd=$(attached); [ -z "$d" ] || hdiutil detach -quiet -force "$d"; [ -z "$(attached)" ] && rm -r "${W:?}" || echo "perhaps still attached, not deleted: $W"' EXIT
  mkdir "$W/mnt" "$W/in"; ssh ${O[@]+"${O[@]}"} "$H" "cd $R/out && tar -cf - big.macho" | tar -xf - -C "$W/in"
  hdiutil create -quiet -size ${MIB}m -fs APFS -volname Y700BIG -layout NONE -type UDIF -o "$W/d.dmg"
  hdiutil attach -nobrowse -noverify -mountpoint "$W/mnt" "$W/d.dmg" > /dev/null
  mkdir "$W/mnt/"{sbin,dev}; install -m 755 "$W/in/big.macho" "$W/mnt/sbin/launchd"
  python3 -I -c "import struct,sys; [sys.stdout.buffer.write(struct.pack('<Q', i) * 2048) for i in range($BLOCKS)]" > "$W/mnt/pattern"; sync
  hdiutil detach -quiet "$(attached)"; [ "$(dd if="$W/d.dmg" bs=1 skip=32 count=4 2>/dev/null)" = NXSB ] || { echo "not a bare APFS container"; exit 1; }
  gzip -1 < "$W/d.dmg" | ssh ${O[@]+"${O[@]}"} "$H" "cd $R/out && rm -f big.img && gzip -d > big.part && mv big.part big.img && ls -l big.img"; }

# boot NAME "BAD or empty" WANT...: the loader must accept the card and the fake kernel run, or must refuse; Linux must come back each time
quick() {
  # The loader writes only files on its own FAT partition, through the EFI file protocol (y.h save), never blocks of a disk (docs/big-disk.md).
  ! grep -rqiE 'WriteBlocks|WriteDisk|ce345171|151c8eae|a77b2472' loader/ && [ "$(grep -rlE -e '->[[:space:]]*write[[:space:]]*\(' loader/)" = loader/y.h ] && [ "$(grep -cE -e '->[[:space:]]*write[[:space:]]*\(' loader/y.h)" = 1 ] &&
    ok "loader: no block or disk write, one file write" || fail "loader: no block or disk write, one file write"
  $r bash loader/build.sh >/dev/null && $r bash tools/mkramdisk.sh >/dev/null && $r bash -c 'cd out && clang --target=aarch64-none-elf -c ../tests/fake.S -o fake.o && ld.lld -Ttext=0 -o fake.elf fake.o &&
    llvm-objcopy -O binary fake.elf fake.bin && python3 ../tests/mkfake.py fake.bin fake.macho' && KC=out/fake.macho DISK=out/root DISK_APART=1 tools/bundle.sh qemu >/dev/null || { fail "preparing"; return; }
  cp out/BOOT-qemu.IMG out/quick.IMG; mv out/BOOT-qemu.BIN out/quick.BIN; rm out/BOOT-qemu.IMG                  # a copy: the bundle's is the disk itself
  cp out/quick.IMG out/BOOT-hole.IMG; cp out/quick.BIN out/BOOT-hole.BIN
  # py CODE: out/quick.BIN from the good bundle with CODE run on its bytes b; t(NAME) is where the value of the tree's property starts
  py() { python3 -I -c "import struct; b = bytearray(open('out/BOOT-hole.BIN', 'rb').read())
def t(n): assert b.count(n + bytes(32 - len(n))) == 1; return b.index(n + bytes(32 - len(n))) + 36
$1
open('out/quick.BIN', 'wb').write(b)" || fail "changing the bundle"; }
  q() { n=$1 want=$2; shift 2; o=$($r env SHOW="disk|DISK|read error|window|GOP|picture|HANDOFF|STANDIN" "$@" bash tests/boot.sh xnu out/quick.BIN 2>&1)
    e=; grep -q "STANDIN LINUX BOOTED" <<< "$o" && grep -qE "$want" <<< "$o" || e=1; case "$want" in HANDOFF*) ;; *) ! grep -q HANDOFF <<< "$o" || e=1;; esac; [ -z "$e" ] && ok "$n" || { fail "$n"; echo "$o"; }; }
  q "loader: a disk in pieces with holes" "HANDOFF OK"
  q "loader: a map for a partition that is not there" "not on this card" MAP="sed s/B002/B003/"
  q "loader: blocks behind the partition's end" "card read error" MAP="awk 'NR == 2 { \$2 += 100000000 } 1'"
  q "loader: a map of another place" "the disk is wrong in its piece 0" MAP="awk 'NR == 2 { \$2 += 1 } 1'"
  q "loader: an extent outside the file" "bad extent" MAP="awk 'NR == 2 { \$1 += 1000000 } 1'"
  q "loader: the map of another file" "another size" MAP="sed '1s/[0-9]*\$/4096/'"
  q "loader: a map cut off" "not read to its end|bad extent|DISK.MAP" MAP="head -c 60"
  python3 -I -c "f = open('out/quick.IMG', 'r+b'); f.seek(3000000); b = f.read(1)[0]; f.seek(3000000); f.write(bytes([b ^ 4]))"
  q "loader: one wrong bit" "the disk is wrong in its piece 0"; rm out/quick.IMG
  q "loader: no DISK.MAP" "DISK.MAP 0x"; cp out/BOOT-hole.IMG out/quick.IMG
  # Memory that the emulator's firmware calls free but the tree calls a hole (0x6f700000-0x70000000 here), or the kernel's log.
  py 'd = t(b"y700-disk"); b[d:d+8] = struct.pack("<Q", 0x6f700000)';        q "loader: the disk over a hole" "disk window 0x6f800000-.* not starting"
  py 'd = t(b"y700-disk"); struct.pack_into("<I", b, d - 4, struct.unpack_from("<I", b, d - 4)[0] - 2)';  q "loader: a y700-disk with no whole number of CRCs" "bad y700-disk"   # the tree stays readable: lengths round up to 4
  py 'e = t(b"darwinboot-memory-excluded"); b[e:e+16] = struct.pack("<QQ", 0x50400000, 4096)';  q "loader: the kernel over a hole" "kernel window 0x50000000-.* not starting"
  py 'e = t(b"darwinboot-memory-size"); b[e:e+8] = struct.pack("<Q", 0x100000)';  q "loader: the kernel longer than its memory" "kernel window 0x50000000-.* not starting"
  # What a firmware could report, put into a copy of the loader: the emulator's own is always right.
  cp out/BOOT-hole.BIN out/quick.BIN; for c in 'g->mode->fbsz = 4096' 'g->mode->base = 0' 'g->mode->info = 0' 'g->mode = 0' 'g = 0'; do rm -rf out/lx; mkdir out/lx; cp -r loader out/lx/
    sed -i "s/|| !g ||/|| (($c), !g) ||/" out/lx/loader/xnu.h; grep -qF "(($c), !g)" out/lx/loader/xnu.h && $r bash out/lx/loader/build.sh >/dev/null || fail "loader with $c"
    q "loader: the firmware says $c" "no usable GOP|smaller than its picture" EFI=out/lx/out/run.efi; done; rm -rf out/lx out/BOOT-hole.* out/quick.*
  o=$($r env SHOW="card read|STANDIN" bash tests/boot.sh speed 2>&1); [ "$(grep -c "^card read [0-9]* MB in [0-9]* ms$" out/last/log1.txt)" = 3 ] && grep -q "^card read 256 MB" out/last/log1.txt && grep -q STANDIN <<< "$o" && grep -q "done marker ok" out/last/log2.txt && ok "loader: speed test" || { fail "loader: speed test"; echo "$o"; }
  $r bash -c 'set -u; W=$(mktemp -d /w/out/inst.XXXXXX); export ESP_DIR=$W/esp GRUB_DIR=$W/grub RESULTS_DIR=$W/results DISK_PART=$W/p; mkdir -p $W/bin $ESP_DIR $GRUB_DIR; bad=0; export Y700_LOCAL_ENV=/dev/null Y700_ESP_UUID=1234-ABCD
    t() { if eval "$2"; then echo "ok   installer: $1"; else echo "FAIL installer: $1"; bad=1; fi; }; D=$ESP_DIR/y700/run
    for f in grub-script-check; do printf "#!/bin/sh\nexit 0\n" > $W/bin/$f; done; printf "#!/bin/sh\necho 0\n" > $W/bin/id; printf "#!/bin/sh\necho 59373030-0000-4000-8000-00000000b002\n" > $W/bin/lsblk
    chmod +x $W/bin/*; PATH=$W/bin:$PATH; echo "source custom.cfg" > $GRUB_DIR/grub.cfg; touch $GRUB_DIR/custom.cfg
    head -c 5000 /dev/urandom > $W/b.BIN; { head -c 9000000 /dev/urandom; head -c 40960 /dev/zero; head -c 7000064 /dev/urandom; } > $W/b.IMG; truncate -s 16003072 $W/b.IMG
    bash loader/package.sh $W/pkg $W/b.BIN > /dev/null; t "the package has the disk" "grep -q DISK.IMG $W/pkg/SHA256SUMS && cmp -s $W/b.IMG $W/pkg/DISK.IMG"
    truncate -s 60M $W/p; mkfs.ext4 -q $W/p; debugfs -w -R "write $W/pkg/DISK.IMG DISK.IMG" $W/p > /dev/null 2>&1      # the stand-in partition, and what filefrag would say of it
    debugfs -R "dump_extents -l DISK.IMG" $W/p 2>/dev/null | sed "s#[/-]# #g" | awk "NR > 1 && NF >= 9 { printf \"%4d: %8d..%8d: %10d..%10d: %6d: %s\n\", n++, \$5, \$6, \$7, \$8, \$9, \"last,eof\" }" > $W/ext
    t "the real filefrag is understood (its blocks are not in the stand-in partition)" "bash $W/pkg/install.sh xnu 2>&1 | grep -q \"do not hold the file\""
    printf "#!/bin/sh\necho Filesystem type is: ef53\ncat $W/ext\n" > $W/bin/filefrag; chmod +x $W/bin/filefrag
    t "arms with a map" "bash $W/pkg/install.sh xnu | grep -q \"read back and right\" && cmp -s $W/pkg/DISK.MAP $D/DISK.MAP && [ -e $D/go ]"
    head -c 65536 /dev/urandom > $W/dev; cp $W/dev $W/dev.was; rm $W/pkg/DISK.MAP; ln -s $W/dev $W/pkg/DISK.MAP      # a regular file standing in for /dev/mmcblk0
    t "a link named DISK.MAP is refused, disarms, and what it leads to is unchanged" "! bash $W/pkg/install.sh xnu > /dev/null 2>&1 && cmp -s $W/dev $W/dev.was && [ -L $W/pkg/DISK.MAP ] && [ ! -e $D/go ]"
    rm $W/pkg/DISK.MAP; mv $W/pkg/DISK.IMG $W/img; ln -s $W/img $W/pkg/DISK.IMG
    t "a link named DISK.IMG is refused" "bash $W/pkg/install.sh xnu 2>&1 | grep -q \"DISK.IMG is a link\" && cmp -s $W/dev $W/dev.was && [ ! -e $D/go ]"; rm $W/pkg/DISK.IMG; mv $W/img $W/pkg/DISK.IMG
    t "a speed test needs no kernel and removes it" "bash $W/pkg/install.sh speed > /dev/null && [ ! -e $D/BOOT.BIN ] && [ ! -e $D/DISK.MAP ] && grep -q speed $D/mode"
    sed -i "1s/  *\([0-9]*\)\.\.\( *[0-9]*\): *\([0-9]*\)\.\./ \1..\2: 9\3../" $W/ext; t "a wrong map is noticed and the earlier test is disarmed" "[ -e $D/go ] && ! bash $W/pkg/install.sh xnu > /dev/null 2>&1 && [ ! -e $D/go ]"
    sed -i "s/last,eof/last,unwritten,eof/" $W/ext; t "unwritten blocks are refused" "bash $W/pkg/install.sh xnu 2>&1 | grep -q \"plain blocks\" && [ ! -e $D/go ]"
    printf "#!/bin/sh\necho \"1 * 4096\"\n" > $W/bin/stat; chmod +x $W/bin/stat; rm $W/pkg/DISK.IMG; sed -i /DISK/d $W/pkg/SHA256SUMS
    t "a full FAT partition is refused" "bash $W/pkg/install.sh speed 2>&1 | grep -q \"MiB free\" && [ ! -e $D/go ]"; rm -rf $W; exit $bad' || bad=1; }

real() { [ -s out/big.img ] && cmp -s <($r bash -c 'cat out/big.tc') out/big.tc || { fail "no out/big.img: see the top of this script"; return; }
  crc=$(python3 -I -c "import functools, zlib; f = open('out/big.img', 'rb'); print(functools.reduce(lambda c, b: zlib.crc32(b, c), iter(lambda: f.read(1 << 24), b''), 0))") size=$(stat -c %s out/big.img)
  try() { n=$1 opt=$2; shift 2; rm -f out/klog.txt; $r env MEM=6144 X="$opt" bash tests/live-log.sh ${SECS:-$((90 + MIB / 6))} > out/bigdisk.out 2>&1; e=
    for w in "Added memory device md0.* for $(printf %016X $size)" "mounted /dev/md0 on / \(apfs, read-only\)" "/dev/rmd0: $size bytes, CRC-32 $want_crc," "read the whole device: ok" "ALL STEPS DONE" "$@"; do grep -qE "$w" out/klog.txt || e="$e; no '$w'"; done
    ! grep -q "panic(" out/klog.txt || e="$e; a panic"; f=$(grep -c FAILED out/klog.txt); [ "$f" = "${FAILS:-0}" ] || e="$e; $f FAILED"; grep -aE "^disk " out/last/log1.txt
    [ -z "$e" ] && ok "$n" || { fail "$n: $e"; tail -15 out/klog.txt; }; cp out/klog.txt "out/big-$(tr -c 'a-z0-9\n' - <<< "$n").txt"; grep "Y700 init: /" out/klog.txt; }
  want_crc=$crc; DISK=out/big tools/bundle.sh qemu "piano-reset-after=900" >/dev/null || { fail bundle; return; }
  try "big disk, one core" "" "/pattern: $PAT MiB read by 1 processes" "the whole pattern is right: ok" "pmap: excluded memory 0xb0400000"
  DISK=out/big tools/bundle.sh qemu "piano-reset-after=900 sheng-smp=1" >/dev/null || { fail bundle; return; }
  try "big disk, eight cores" "-smp 8" "/pattern: $PAT MiB read by 8 processes" "the whole pattern is right: ok"
  # One wrong bit in the file that the loader is told is right, as if the image had been made wrong: only the program can notice, and must.
  python3 -I - <<'P' || { fail "wrong bit"; return; }
import shutil, struct
shutil.copyfile('out/big.img', 'out/bigbad.img'); shutil.copyfile('out/big.tc', 'out/bigbad.tc')
with open('out/bigbad.img', 'r+b') as f:
    at = 0; want = struct.pack('<Q', 130000) * 2048
    while (b := f.read(4096)) and b != want[:4096]: at += 4096
    assert b; f.seek(at + 5000); f.write(bytes([want[5000] ^ 1]))
P
  want_crc=$(python3 -I -c "import functools, zlib; f = open('out/bigbad.img', 'rb'); print(functools.reduce(lambda c, b: zlib.crc32(b, c), iter(lambda: f.read(1 << 24), b''), 0))")
  DISK=out/bigbad tools/bundle.sh qemu "piano-reset-after=900 sheng-smp=1" >/dev/null && FAILS=1 try "big disk, one wrong bit" "-smp 8" "block 130000 is wrong" "the whole pattern is right: FAILED"; rm -f out/bigbad.*; }
case "${1:-}" in prog) prog; exit;; make) shift; make "$@"; exit;; quick) quick;; real) $r bash loader/build.sh >/dev/null && real || fail loader;; "") quick; real;; *) sed -n 2,10p "$0"; exit 1;; esac
[ $bad = 0 ] && echo "all passed"; exit $bad
