#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# tests/w1/t1-emu.sh: task W1 (docs/w1-ufs-data.md 5.3 T1), on the build host in agents/w1/repo, while no other emulator run of this repo uses out/.
# T1's write test in the emulator: the T1 collection (out/kc-ufsstorerw.bin, tools/ufs/link-store.sh ufs rw) with our own memory disk, booted with a
# fresh sparse copy of the tablet-geometry fixture (../desk/lun0.raw) as the writable virtio LUN 0 (Y700StoreVirtio, through the same gate) and
# y700-ufs-wtest=256. Pass: the partition check says "the same", "T1 write test: PASS", "zeroed again: yes", and the copy equals the fixture
# everywhere (nothing outside LBA 22,751,232..22,751,487 differs, and inside it the zeros are back). Then the same once more over a region holding
# foreign bytes (the copy's block 22,751,300 set to 0xA5): the test must stop with nothing written.
set -u; cd "$(dirname "$0")/../.."; r=tests/run-in-container.sh; bad=0
ARGS="y700-store-virtio=1 y700-ufs-publish=macos_root y700-ufs-data=0DAA0B20-CF3C-4661-B2D8-AD6C53337EC8,22751232,123871226 y700-ufs-wtest=256 piano-reset-after=600"
$r bash loader/build.sh >/dev/null && $r bash tools/mkramdisk.sh >/dev/null || exit 1
KC=out/kc-ufsstorerw.bin DISK=out/root VIRTIO=29 tools/bundle.sh qemu "$ARGS" >/dev/null || { echo "FAIL bundle"; exit 1; }
one () {   # NAME EXPECT...: a fresh copy (with PREP applied), a boot, the log lines, the comparison
  local n=$1; shift; local d=out/w1/t1-$n.raw
  rm -f "$d"; cp --sparse=always ../desk/lun0.raw "$d"
  [ -z "${PREP:-}" ] || python3 -I -c "$PREP" "$d"
  $r env X="-smp 4 -global virtio-mmio.force-legacy=false -drive if=none,id=lun0,format=raw,cache=writeback,file=/w/$d -device virtio-blk-device,drive=lun0,bus=virtio-mmio-bus.29" \
    bash tests/live-log.sh ${S:-150} > /dev/null 2>&1
  cp out/klog.txt "out/w1/t1-$n.log"
  grep "Y700UfsStore\|Y700StoreVirtio" "out/w1/t1-$n.log" | cut -c1-200
  for want in "$@"; do grep -q "$want" "out/w1/t1-$n.log" || { echo "FAIL $n: no line '$want'"; bad=1; }; done
  if grep -q "panic(" "out/w1/t1-$n.log"; then echo "FAIL $n: panic"; bad=1; fi
  python3 -I tools/ufs/outside-window.py ../desk/lun0.raw "$d" 22751232 22751487 | tee "out/w1/t1-$n.confined"
  grep -q "WRITES_CONFINED yes" "out/w1/t1-$n.confined" || bad=1
  [ "${PREP:-}" ] || grep -q " 0 bytes inside the window differ" "out/w1/t1-$n.confined" || { echo "FAIL $n: the window is not back to zeros"; bad=1; }
  rm -f "$d"
}
one pass "Data partition: the same" "T1: pass 1: 256 blocks written" "T1: pass 2: block 22751232 written with FUA" "T1: zeroed again: yes" "T1 write test: PASS"
PREP='import os,sys; f=os.open(sys.argv[1],os.O_WRONLY); os.pwrite(f,b"\xa5"*4096,22751300*4096); os.close(f)' \
  one foreign "Data partition: the same" "T1 write test: the region holds something else (nothing written)"
[ $bad = 0 ] && echo "t1-emu: all passed"; exit $bad
