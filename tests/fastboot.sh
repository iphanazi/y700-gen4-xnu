#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# fastboot.sh: on the build host, the fastboot path in the emulator (docs/fastboot.md). Builds the disk test's boot image as tools/fastboot-image.sh makes
# it for the tablet (target qemu), takes the kernel back out of boot.img, and starts it with -kernel/-dtb: it must reach tests/disk.sh's "ALL STEPS DONE".
# Then: eight cores with the screen reserved as a splash region, as ABL's tree should; BOOT.BIN whole (RAW=1); an image placed inside the kernel's window
# (it must move itself). And what the loader must refuse, without drawing on the screen: a reserved region in the kernel's memory; the screen covered by
# an unrelated reservation or by /memreserve/; the screen over the loader itself; a truncated reg; #size-cells 0; a damaged or inconsistent payload
# header; a reservation with status "reserved" in the kernel's memory. A disabled reservation must be ignored; a display node gets the checked screen. The emulator's screen (tools/fastboot-image.py) is plain RAM in QEMU's own tree.
# Exits nonzero when a case fails.
set -u; cd "$(dirname "$0")/.."; bad=0; r=tests/run-in-container.sh; S=${S:-50}; O=out/fastboot; FB=0x7e000000
ok() { if grep -qE "$2" out/klog.txt "$O/run.txt" && ! grep -qE "${3:-FAILED|panic\(}" out/klog.txt; then echo "ok   $1"; else echo "FAIL $1"; tail -12 "$O/run.txt"; bad=1; fi; }
img() { local n=$1; shift; DISK=out/root tools/fastboot-image.sh qemu "$n" "$@" > "$O/build-$n.txt" 2>&1 || { echo "FAIL build $n"; tail "$O/build-$n.txt"; exit 1; }
  $r python3 tools/fastboot-image.py check "$O/$n/boot.img" --kernel-out "$O/$n/kernel" >/dev/null || { echo "FAIL check $n"; exit 1; }; }
boot() { $r env X="${X:-}" FBDUMP="${FBDUMP:-}" bash tests/fastboot-boot.sh "$1" "${SECS:-$S}" ${2:-} > "$O/run.txt" 2>&1
  cp out/fblog.txt "$O/fblog-$3.txt" 2>/dev/null; cp out/klog.txt "$O/klog-$3.txt" 2>/dev/null; rm -f "$O/fbdump-$3.bin"; [ ! -e out/fbdump.bin ] || cp out/fbdump.bin "$O/fbdump-$3.bin"; }
# refuse NAME KERNEL DTB WHAT: the loader must say WHAT (a whole line), not start, mark the page Y700FBNO, and draw nothing: the emulator's screen keeps
# no red pixel; with DUMP= (the screen over the loader) the dumped memory must still be the image's first 4 KiB.
refuse() { SECS=8 FBDUMP="${DUMP:-$FB 0x1000}" boot "$2" "$3" "$1"
  if grep -qxF "$4" "$O/fblog-$1.txt" && grep -q "not started" "$O/fblog-$1.txt" && grep -q "Y700FBNO" "$O/fblog-$1.txt" && ! grep -q "entering the kernel" "$O/fblog-$1.txt" &&
     python3 -c "import sys; d = open(sys.argv[1], 'rb').read(); r = open(sys.argv[2], 'rb').read(len(d)) if sys.argv[2] else None
sys.exit(not d or (d != r if r else b'\x00\x00\xff\xff' in d))" "$O/fbdump-$1.bin" "${DUMP:+$2}"; then echo "ok   refused: $1"
  else echo "FAIL not refused as expected: $1 ($4)"; cat "$O/fblog-$1.txt"; bad=1; fi; }
# early NAME DTB WHAT: a tree the loader cannot read fails before the log area is known to be free RAM, so nothing is written there (the page stays
# empty) and nothing is drawn; its text is still in the loader's own buffer, read from the image in memory (QEMU puts it at 0x40200000).
early() { SECS=8 FBDUMP="0x40200000 $(stat -c %s out/fastboot/loader.bin)" boot $O/disk-qemu/kernel "$2" "$1"
  if python3 -c "import sys; d = open(sys.argv[1], 'rb').read(); i = d.find(b'=== Y700 FASTBOOT LOADER v1 ===\nimage 0x'); t = d[i:d.find(b'\0', i)] if i >= 0 else b''
sys.exit((sys.argv[2].encode() + b'\nnot started\n') not in t or b'entering the kernel' in t)" "$O/fbdump-$1.bin" "$3" && grep -q "no loader text" "$O/fblog-$1.txt" && ! grep -q Y700XNU1 "$O/fblog-$1.txt"
  then echo "ok   refused, page left alone: $1"; else echo "FAIL not refused as expected: $1 ($3)"; cat "$O/fblog-$1.txt"; bad=1; fi; }
mkdir -p $O; $r bash tools/mkramdisk.sh >/dev/null || exit 1
# QEMU's own device tree, and variants of it: TEXT goes in at the top level (inside / { }); a line starting /memreserve/ goes before the root.
# QEMU replaces every memory@ node of a tree it is given with its own, so /memory variants cannot reach the loader here. /memory and /reserved-memory
# share the status check (okay()) and the reg check (tuples()), which reserved-memory variants exercise: a disabled reservation, #size-cells 0.
tree() { $r sh -c "{ sed -n '1p' $O/virt.dts; printf '%s\n' \"\$2\" | grep '^/memreserve/' || true; sed '1d' $O/virt.dts; printf '%s\n' \"\$2\" | grep -v '^/memreserve/' | sed 's#^#/ { #; s#\$# };#'; } |
  dtc -q -I dts -O dtb -o $O/\$1 - 2>/dev/null" tree "$1" "$2" || { echo "FAIL device tree $1"; exit 1; }; }
rm=reserved-memory; rc="#address-cells = <2>; #size-cells = <2>; ranges;"
$r sh -c "qemu-system-aarch64 -M virt,gic-version=3,dumpdtb=$O/virt.dtb -cpu max -m 2048 -display none >/dev/null 2>&1; dtc -q -I dtb -O dts -o $O/virt.dts $O/virt.dtb" || { echo "FAIL device tree"; exit 1; }
tree virt-splash.dtb     "$rm { $rc splash_region@7e000000 { reg = <0 $FB 0 0x400000>; no-map; }; };"
tree virt-reserved.dtb   "$rm { $rc blocker@60000000 { reg = <0 0x60000000 0 0x100000>; no-map; }; };"
tree virt-status-res.dtb "$rm { $rc blocker@60000000 { reg = <0 0x60000000 0 0x100000>; status = \"reserved\"; }; };"
tree virt-carveout.dtb   "$rm { $rc carveout@7e000000 { reg = <0 $FB 0 0x400000>; no-map; }; };"
tree virt-splash-and.dtb "$rm { $rc splash_region@7e000000 { reg = <0 $FB 0 0x400000>; no-map; }; carveout@7e100000 { reg = <0 0x7e100000 0 0x1000>; no-map; }; };"
tree virt-memreserve.dtb "/memreserve/ $FB 0x400000;"
tree virt-disabled.dtb   "$rm { $rc blocker@60000000 { reg = <0 0x60000000 0 0x100000>; no-map; status = \"disabled\"; }; };"
tree virt-trunc-res.dtb  "$rm { $rc odd@7f000000 { reg = <0 0x7f000000 0>; }; };"
tree virt-size0.dtb     "$rm { #address-cells = <2>; #size-cells = <0>; ranges; odd@7f000000 { reg = <0 0x7f000000>; }; };"

img disk-qemu;                 boot $O/disk-qemu/kernel $O/virt.dtb one;        ok "memory disk, one core, from boot.img" "ALL STEPS DONE"
grep -q "entering the kernel" $O/fblog-one.txt && grep -q "in plain RAM" $O/fblog-one.txt || { echo "FAIL loader text"; bad=1; }
img disk-qemu-smp "sheng-smp=1"; X="-smp 8" boot $O/disk-qemu-smp/kernel $O/virt-splash.dtb smp; ok "memory disk, eight cores, screen reserved as splash_region" "children ran on CPUs 0 1 2 3 4 5 6 7, 8 in all"
grep -q "is reserved splash_region" $O/fblog-smp.txt && grep -q "ALL STEPS DONE" out/klog.txt || { echo "FAIL eight cores: screen or not finished"; bad=1; }
RAW=1 LIMIT_MIB=128 img disk-qemu-raw; boot $O/disk-qemu-raw/kernel $O/virt.dtb raw; ok "BOOT.BIN whole (RAW=1)" "ALL STEPS DONE"
TEXT_OFFSET=0x10000000 img disk-qemu-low; boot $O/disk-qemu-low/kernel $O/virt.dtb move; ok "image inside the kernel's window: moved" "ALL STEPS DONE"
grep -q "moving this image to" $O/fblog-move.txt || { echo "FAIL the image did not move"; bad=1; }
SECS=8 boot $O/disk-qemu/kernel $O/virt-disabled.dtb disabled
if grep -q ", 0 reserved" $O/fblog-disabled.txt && grep -q "entering the kernel" $O/fblog-disabled.txt; then echo "ok   disabled reservation in the kernel's memory ignored"
else echo "FAIL disabled reservation"; cat $O/fblog-disabled.txt; bad=1; fi
K=$O/disk-qemu/kernel
refuse reserved-in-kernel-memory $K $O/virt-reserved.dtb "kernel memory meets reserved blocker 0x60000000-0x60100000 no-map"
refuse status-reserved-in-kernel-memory $K $O/virt-status-res.dtb "kernel memory meets reserved blocker 0x60000000-0x60100000"
refuse screen-in-carveout        $K $O/virt-carveout.dtb "screen meets reserved carveout 0x7e000000-0x7e400000"
refuse screen-splash-and-other   $K $O/virt-splash-and.dtb "screen meets reserved carveout 0x7e100000-0x7e101000"
refuse screen-in-memreserve      $K $O/virt-memreserve.dtb "screen meets reserved /memreserve/ 0x7e000000-0x7e400000"
early truncated-reserved-reg $O/virt-trunc-res.dtb "a reg property is not a whole number of (address, size) pairs"
early size-cells-zero       $O/virt-size0.dtb "unsupported #address-cells or #size-cells"
# a display node (DISPLAY_ON=1): the emulator tree's has base 0, which the loader fills with the checked screen, its size included
DISPLAY_ON=1 img disk-qemu-display; SECS=8 boot $O/disk-qemu-display/kernel $O/virt.dtb display
if grep -qx "display node 0x7e000000 1280x800 row 5120 size 0x400000" $O/fblog-display.txt && grep -q "entering the kernel" $O/fblog-display.txt; then echo "ok   display node filled with the checked screen"
else echo "FAIL display node"; cat $O/fblog-display.txt; bad=1; fi
# the screen over the loader itself (QEMU puts the image at 0x40200000): refused, and the image not drawn over
SCREEN=0x40200000,0x400000,1280,800,5120 img disk-qemu-overlap
DUMP="0x40200000 0x1000" refuse screen-over-loader $O/disk-qemu-overlap/kernel $O/virt.dtb "the screen meets this image, the bootloader's tree or the log area"
# payload header: one damaged byte (its CRC catches it), and a wrong size signed with a correct header CRC
python3 - $K $O/kernel-damaged $O/kernel-bigsize <<'P'
import struct, sys, zlib
k = bytearray(open(sys.argv[1], 'rb').read()); po = k.index(b'Y7FBPAY1')
d = bytearray(k); d[po + 16] ^= 1; open(sys.argv[2], 'wb').write(d)
b = bytearray(k); struct.pack_into('<Q', b, po + 16, 1 << 40); struct.pack_into('<I', b, po + 76, zlib.crc32(bytes(b[po:po + 76]) + bytes(4))); open(sys.argv[3], 'wb').write(b)
P
refuse payload-header-damaged $O/kernel-damaged $O/virt.dtb "bad payload header (magic or its CRC)"
refuse payload-size-wrong     $O/kernel-bigsize $O/virt.dtb "bad payload header"
[ $bad = 0 ] && echo "all passed"; exit $bad
