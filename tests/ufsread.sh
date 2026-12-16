#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# ufsread.sh: task K4, on the build host, after drivers/Y700Ufs/build.sh, tools/ufs/link.sh and tools/ufs/mkdeskdisk.py (../desk/disk.img): the read
# path of the tablet's ufsread image in the emulator. out/kc-ufs.bin and our memory disk out/root, the desk disk (GPT like the tablet's LUN 0 with
# reference A's root.img in macos_root) as a read-only virtio disk; the driver publishes macos_root's SHNGROOT windows (SystemOS, then OS); process 1
# reads the first 256 MiB of SystemOS and 1 GiB of OS, each found by its name in machdep.y700_roblock (init-rdisk-mib=SystemOS:256,OS:1024),
# and checks NXSB; each must be the disk the driver logged for that window. DESK= the folder of disk.img (../desk).
set -u; cd "$(dirname "$0")/.."; r=tests/run-in-container.sh; bad=0; DESK=${DESK:-../desk}
W=${Y700_WORK:-$HOME/y700-macos}; W=$(cd "$W" && pwd -P) || exit 1        # the folder tests/run-in-container.sh shows as /y
case "$(pwd -P)" in "$W"/agents/*/repo) A=/y/agents/$(basename "$(dirname "$(pwd -P)")");; *) echo "run in an agent's repo/ under $W"; exit 1;; esac
[[ "$DESK" =~ ^\.\./[A-Za-z0-9._-]+$ ]] && [[ "$DESK" != ../. ]] && [[ "$DESK" != ../.. ]] || { echo "DESK: ../NAME, a folder beside repo/"; exit 1; }
[ -s "$DESK/disk.img" ] && [ -s out/kc-ufs.bin ] || { echo "no $DESK/disk.img or out/kc-ufs.bin"; exit 1; }
$r bash loader/build.sh >/dev/null && $r bash tools/mkramdisk.sh >/dev/null || exit 1
VIRTIO=29 KC=out/kc-ufs.bin DISK=out/root tools/bundle.sh qemu "y700-roblock-virtio=1 y700-ufs-publish=macos_root init-rdisk-mib=SystemOS:256,OS:1024 ${ARGS:-}" >/dev/null || { echo "FAIL bundle"; exit 1; }
Q="-global virtio-mmio.force-legacy=false -drive if=none,id=lun0,format=raw,readonly=on,file=$A/${DESK#../}/disk.img -device virtio-blk-device,drive=lun0,bus=virtio-mmio-bus.29"
rm -f out/klog.txt out/ufsread-klog.txt; $r env X="$Q" bash tests/live-log.sh "${S:-150}" >/dev/null 2>&1
cp out/klog.txt out/ufsread-klog.txt && [ -s out/ufsread-klog.txt ] || { echo "FAIL no log from this run"; exit 1; }
K=out/ufsread-klog.txt; grep -a "^Y700RoBlock: \|^Y700 init: speed" "$K" | cut -c1-200
M='in [1-9][0-9]* ms, ([1-9][0-9]*\.[0-9]|0\.[1-9]) MB/s[[:space:]]*$'     # a time of at least 1 ms and a throughput above 0
sd=$(sed -n 's/^Y700RoBlock: virtio test disk: read-only SystemOS, bytes [0-9]*+17179869184 in 512-byte blocks, registered, IOMedia disk\([0-9]*\)[[:space:]]*$/\1/p' "$K" | head -1)
od=$(sed -n 's/^Y700RoBlock: virtio test disk: read-only OS, bytes [0-9]*+14493417472 in 512-byte blocks, registered, IOMedia disk\([0-9]*\)[[:space:]]*$/\1/p' "$K" | head -1)
[ -n "$sd" ] && [ -n "$od" ] || { echo "FAIL a window was not published"; exit 1; }
for w in "^Y700 init: speed SystemOS /dev/rdisk$sd: size 17179869184 bytes, NXSB yes, read 268435456 bytes $M" \
         "^Y700 init: speed OS /dev/rdisk$od: size 14493417472 bytes, NXSB yes, read 1073741824 bytes $M" \
         "^Y700 init: speed: machdep.y700_roblock is 'SystemOS disk$sd OS disk$od'" "ALL STEPS DONE"; do
  grep -qaE -- "$w" "$K" && echo "ok   $w" || { echo "FAIL $w"; bad=1; }; done
! grep -qa "panic(\|stopped early" "$K" || { echo "FAIL a panic or a short read"; bad=1; }
[ $bad = 0 ] && echo "all passed"; exit $bad
