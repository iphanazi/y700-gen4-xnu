#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# bundle.sh y700|qemu [extra boot args]: out/kc.bin + device tree -> out/BOOT-TARGET.BIN, on the build host.
# DISK=out/root adds the memory root disk (tools/mkramdisk.sh) and starts from it. A disk of more than 400 MiB, which would not fit between the kernel and
# the first hole in the tablet's memory, becomes a file of its own, out/BOOT-TARGET.IMG, which goes onto the card's Linux partition: docs/big-disk.md.
# DISK_APART=1 does that with any disk, DISK_APART=0 with none.
# DISPLAY_ON=1 is for the display driver: the device tree gets /arm-io/gop-display with the framebuffer, and the arguments no -v, which would keep the
# kernel's own text on the screen. The log area gets the log either way. Default (or 0): no display node, -v.
set -euo pipefail; cd "$(dirname "$0")/.."; T=$1; X=${2:-}${DISK:+ rd=md0}
rm -f "out/BOOT-$T."{BIN,IMG}     # first: a failure or a refusal below must not leave the previous bundle to be tested or packaged
case "${DISPLAY_ON:-0}" in 0) V="-v " G=;; 1) V= G=--display;; *) echo "DISPLAY_ON is 0 or 1"; exit 1;; esac
case "${DISPLAY_IDENTITY:-0}" in 0) ;; 1) G="$G --display-identity";; *) echo "DISPLAY_IDENTITY is 0 or 1"; exit 1;; esac   # sRGB, not OLED, no CTRR (tools/mkadt.py, K2)
# UFS=1 (K4): the tablet's tree gets /chosen/y700-ufs from its live device tree, so that Y700Ufs (out/kc-ufs.bin) may read the UFS registers;
# the emulator's never does. Default (or 0): no such property.
U=()                              # mkadt.py's further options, one word each (an array: no word splitting of paths)
case "${UFS:-0}" in 0) ;; 1) [ "$T" != y700 ] || U+=(--ufs /y/inputs/y700-live.dtb);; *) echo "UFS is 0 or 1"; exit 1;; esac
# VIRTIO=N (K4's tests/roblock.sh): the emulator's tree gets virtio-mmio transport N (tools/mkadt.py --virtio); never the tablet's.
[ -z "${VIRTIO:-}" ] || [ "$T" != qemu ] || U+=(--virtio "$VIRTIO")
# GPU=1 (G0): the same for the read-only GPU probe Y700GpuProbe (out/kc-gpuprobe.bin): /chosen/y700-gpu, tablet only. Default (or 0): none.
case "${GPU:-0}" in 0) ;; 1) [ "$T" != y700 ] || U+=(--gpu /y/inputs/y700-live.dtb);; *) echo "GPU is 0 or 1"; exit 1;; esac
# CPUPERF=1 (C1): the same for the CPU performance level driver Y700CpuPerf (out/kc-cpuperf.bin): /chosen/y700-cpuperf, tablet only. Default (or 0): none.
case "${CPUPERF:-0}" in 0) ;; 1) [ "$T" != y700 ] || U+=(--cpuperf /y/inputs/y700-live.dtb);; *) echo "CPUPERF is 0 or 1"; exit 1;; esac
# WIFI=1 (WF): the same for the Wi-Fi driver Y700Wifi (out/kc-wifi.bin): /chosen/y700-wifi, tablet only (tools/wifi/wificheck.py). Default (or 0): none.
case "${WIFI:-0}" in 0) ;; 1) [ "$T" != y700 ] || U+=(--wifi /y/inputs/y700-live.dtb);; *) echo "WIFI is 0 or 1"; exit 1;; esac
# DESKTOP=1 SEED=PATH TRUST=PATH (K4, docs/tablet-desktop.md 3.3): tools/mkadt.py --desktop --seed --trust, the desktop collection (out/kc-deskufs.bin) with a
# Data seed and its trust cache listed as a pair in tools/ufs/desktop-seeds.sha256; paths as the containers see them (/y/... or relative to the repository).
# Never with DISK= (no rd=). mkadt decides on the bytes it embeds; this only refuses early. MEMORY_MIB=N (emulator only): mkadt --memory-mib, as K1's runs.
case "${DESKTOP:-0}" in 0) [ -z "${SEED:-}${TRUST:-}" ] || { echo "SEED= and TRUST= go with DESKTOP=1" >&2; exit 1; };;
  1) [ -z "${DISK:-}" ] && [ -n "${SEED:-}" ] && [ -n "${TRUST:-}" ] || { echo "DESKTOP=1 needs SEED= and TRUST=, and no DISK=" >&2; exit 1; }
     U+=(--desktop --seed "$SEED" --trust "$TRUST");;
  *) echo "DESKTOP is 0 or 1"; exit 1;; esac
[ -z "${MEMORY_MIB:-}" ] || { [ "$T" = qemu ] && [[ "$MEMORY_MIB" =~ ^[0-9]+$ ]] || { echo "MEMORY_MIB is a number, for the emulator only" >&2; exit 1; }; U+=(--memory-mib "$MEMORY_MIB"); }
# A collection with the UFS driver boots only our own memory disk or none: Apple's recovery disks have programs that erase disks (K4). This is
# only the early, readable refusal; tools/mkadt.py decides on the bytes it embeds (tools/ufs/owndisk.py). Other collections are not affected.
KH=${KC:-out/kc.bin}; case "$KH" in /y/*) KH=${Y700_WORK:-$HOME/y700-macos}/${KH#/y/};; esac
if [ -r "$KH" ] && grep -qaF com.y700.driver.Y700Ufs "$KH"; then
  case "${DISK:-}" in ""|out/root|./out/root|"$PWD/out/root") ;;
    *) echo "refused: ${KC:-out/kc.bin} has the UFS driver Y700Ufs, which may only boot with our own disk out/root or none, not $DISK" >&2; exit 1;; esac
fi
A=; if [ -n "${DISK:-}" ]; then   # the containers see the work folder as /y
  B=${Y700_WORK:-$HOME/y700-macos}; case "$DISK" in /y/*) F=$B/${DISK#/y/};; *) F=$DISK;; esac; [ -e "$F.img" ] && F=$F.img || F=$F.hfs
  N=${DISK_APART:-$(($(stat -Lc %s "$F") > 400 << 20))}; case "$N" in 0) ;; 1) A=--disk-apart;; *) echo "DISK_APART is 0 or 1"; exit 1;; esac
fi
[ "$T" = y700 ] && { P=0xaff800000; L=0xaff810000; } || { P=0x7f800000; L=0x7f810000; }
# W3: the default timed reset only when the caller's arguments have none: the kernel takes the last value anyway, and the 2026-12-15 store
# images carried two (60 here, then theirs), which read as two resets and cost 21 of the 1023 bytes.
R="piano-reset-after=60 "; case " $X " in *" piano-reset-after="*) R=;; esac
tests/run-in-container.sh python3 tools/mkadt.py --reference /y/onepluspad-2pro-macos --native /y/UniXNU-native --target "$T" --memory data/y700-memory.json --kernel "${KC:-out/kc.bin}" \
  "--args=${V}pstore-console=$P pstore-console-size=0x10000 log-copies=$L ${R}vm_compression_limit=1572864 $X" --output "out/BOOT-$T.BIN" ${DISK:+--disk "$DISK"} $G $A ${U[@]+"${U[@]}"} | tail -1
# A hard link where that works: 2 GB less to copy. Never change the .IMG, that would change the disk too.
[ -z "$A" ] || ln "$(readlink -f "$F")" "out/BOOT-$T.IMG" 2>/dev/null || cp "$F" "out/BOOT-$T.IMG"
