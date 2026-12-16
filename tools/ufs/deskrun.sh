#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# deskrun.sh NAME "T1 T2 ..." ["more boot args"]: task K4, the tablet's desktop layout in the emulator, so that on the tablet only the transport
# changes (docs/tablet-desktop.md). A copy of K1's tools/desktop/run.sh with these differences: the collection is out/kc-deskufs.bin
# (tools/ufs/link-deskufs.sh: no NativeVirtioBlock, Y700Ufs), one read-only virtio disk laid out like LUN 0 (tools/ufs/mkdeskdisk.py: GPT with 4096-byte
# blocks, macos_root holding reference A's SHNGROOT root.img), which Y700Ufs's virtio transport reads (y700-roblock-virtio=1) and whose macos_root it
# publishes by name (y700-ufs-publish=macos_root) as the OS and SystemOS windows; the seed through tools/mkadt.py --desktop. Keeps, at each time, the
# log area and a screenshot: ../runs/NAME/T.txt, T.ppm, T.png (judge with tools/desktop/judge.py ../runs/NAME).
# NAME: a lower-case letter, then up to 15 letters, digits or dashes. A NAME folder from an earlier run is replaced; anything else of that name is
# refused. Exits nonzero when the emulator gave no screenshot for every time asked. Follows the coordinator's helper agents/g/series.sh; the emulator waits for one of the three slots (tests/run-in-container.sh).
#
# Needs: out/kc-deskufs.bin, out/run.efi (loader/build.sh, done here) and, in DESK (default ../desk): disk.img (tools/ufs/mkdeskdisk.py), scratch-data.img,
# desktop.tc (copies of K1's deskfinal2 seed; their SHA-256 must be on tools/ufs/desktop-seeds.sha256). MEM= memory in MiB (10240), SMP= cores (8).
# SEED=NAME: another seed in DESK instead of scratch-data.img (its pair with desktop.tc must be listed too), e.g. scratch-data-desk2.img (desk2's).
# KC=out/kc-deskufsusb.bin (desk2's collection, with K3's Y700Usb: USB=1 tools/ufs/link-deskufs.sh) instead of out/kc-deskufs.bin, or
# KC=out/kc-deskgpu.bin (G7/G8's: GPU=1 USB=1 tools/ufs/link-deskufs.sh; the emulator has no Adreno, so Y700A830 touches nothing); no other.
set -euo pipefail; cd "$(dirname "$0")/../.."; n=$1; times=$2; more=${3:-}
[[ "$n" =~ ^[a-z][a-z0-9-]{0,15}$ ]] || { echo "run name: ^[a-z][a-z0-9-]{0,15}\$"; exit 1; }
[[ "$times" =~ ^[0-9]+( [0-9]+)*$ ]] || { echo "times: seconds separated by spaces"; exit 1; }
R=../runs/$n; mkdir -p ../runs
if [ -e "$R" ] || [ -L "$R" ]; then [ -d "$R" ] && [ ! -L "$R" ] && [ -f "$R/.k1-run" ] || { echo "$R exists and is not a run folder: refusing"; exit 1; }; fi
MEM=${MEM:-10240}; SMP=${SMP:-8}; DESK=${DESK:-../desk}
W=${Y700_WORK:-$HOME/y700-macos}; W=$(cd "$W" && pwd -P) || exit 1        # the folder tests/run-in-container.sh shows as /y
case "$(pwd -P)" in "$W"/agents/*/repo) A=/y/agents/$(basename "$(dirname "$(pwd -P)")");; *) echo "run in an agent's repo/ under $W"; exit 1;; esac
D=$A/${DESK#../}
SEED=${SEED:-scratch-data.img}; [[ "$SEED" =~ ^[A-Za-z0-9][A-Za-z0-9._-]*$ ]] || { echo "SEED: a file name in $DESK"; exit 1; }
for f in disk.img "$SEED" desktop.tc; do [ -s "$DESK/$f" ] || { echo "no $DESK/$f"; exit 1; }; done
KC=${KC:-out/kc-deskufs.bin}; case "$KC" in out/kc-deskufs.bin|out/kc-deskufsusb.bin|out/kc-deskgpu.bin) ;; *) echo "KC: out/kc-deskufs.bin, out/kc-deskufsusb.bin or out/kc-deskgpu.bin"; exit 1;; esac
[ -s "$KC" ] || { echo "no $KC: tools/ufs/link-deskufs.sh (USB=1 for kc-deskufsusb)"; exit 1; }
tests/run-in-container.sh bash loader/build.sh >/dev/null
ARGS="pstore-console=0x7f800000 pstore-console-size=0x10000 log-copies=0x7f810000 piano-reset-after=3000 vm_compression_limit=1572864"
ARGS="$ARGS sheng-smp=1 dyld_flags=8 exec-log=1 stderr-log=2 native-gop-display-flip=0 native-gop-display-gpu-fence=0"
# reference A tools/build 1321-1363, without its hardware: the owner chain's volumes, no Secure Enclave (acm_fastsim=1), Data in memory
ARGS="$ARGS rootauth=0 union-hide-lower=1 offline-apfs-load=1 acm_fastsim=1 panic_on_crash_disabled=1 data-persist=0 data-volatile-mib=3072 data-volatile-reserve-mib=512"
ARGS="$ARGS k27-deny-exec=/usr/libexec/mobileactivationd,/usr/libexec/watchdogd,/usr/libexec/PerfPowerServices"
ARGS="$ARGS y700-roblock-virtio=1 y700-ufs-publish=macos_root $more"   # K4: the system volumes through the read-only block layer
rm -f out/BOOT-qemu.BIN
tests/run-in-container.sh python3 tools/mkadt.py --reference /y/onepluspad-2pro-macos --native /y/UniXNU-native --target qemu --kernel "$KC" \
  --memory-mib "$MEM" --virtio 29 --display --display-identity --desktop --seed "$D/$SEED" --trust "$D/desktop.tc" "--args=$ARGS" --output out/BOOT-qemu.BIN | tail -1
[ -s out/BOOT-qemu.BIN ] || { echo "no bundle"; exit 1; }
QEMU="-smp $SMP -global virtio-mmio.force-legacy=false -drive if=none,id=lun0,format=raw,readonly=on,file=$D/disk.img -device virtio-blk-device,drive=lun0,bus=virtio-mmio-bus.29"
# QEXTRA unset: QEMU's own fast pointer-authentication algorithm (-cpu max,pauth-impdef=on), which every accepted desktop run used; with
# QEMU's default QARMA5 the arm64e boot is about 9 times slower and no desktop by 1400 s (12-13 m4/m5). QEXTRA="" keeps QARMA5.
QEMU="$QEMU ${QEXTRA--cpu max,pauth-impdef=on}"   # the last -cpu wins over tests/boot.sh's
rm -rf out/s; mkdir -p out/s; rm -rf -- "$R"      # the results of an earlier run of this name must not be judged again
cat > out/desk-boot.sh <<"I"
cd /w; mkfifo out/in 2>/dev/null; rm -rf out/last
( t=0; for s in $1; do sleep $((s-t)); t=$s; printf "stop\npmemsave 0x7f800000 0x800000 \"/w/out/s/$s.bin\"\nscreendump /w/out/s/$s.ppm\ncont\n"; done; sleep 3; echo quit ) > out/in &
sed "s#>/dev/null 2>&1 || echo \"qemu rc=\$?\"#< /w/out/in > /w/out/mon.txt 2>\&1 || echo \"qemu rc=\$?\"#" tests/boot.sh > tests/boot-mon.sh
T=$((${1##* }+60)) QX="-monitor stdio $X" bash tests/boot-mon.sh xnu out/BOOT-qemu.BIN; rm -f tests/boot-mon.sh out/in
for s in $1; do python3 tools/logdec.py out/s/$s.bin > out/s/$s.txt 2>&1; done
# the kernel reset (a panic, or the timed reset): the runner's second boot saved the log area to the card, tests/boot.sh copied it to out/last
[ ! -s out/last/retained.bin ] || python3 tools/logdec.py out/last/retained.bin > out/s/reset.txt 2>&1
I
tests/run-in-container.sh env MEM=$MEM X="$QEMU" bash out/desk-boot.sh "$times" > "out/$n.out" 2>&1 || true
mkdir -- "$R"; : > "$R/.k1-run"; cp out/s/*.txt out/s/*.ppm "out/$n.out" "$R/" 2>/dev/null || true
python3 - "$R" <<"P" || true
import sys, struct, zlib, pathlib
for p in pathlib.Path(sys.argv[1]).glob('*.ppm'):        # PNG beside each PPM, for a quick look
    b = p.read_bytes(); parts = b.split(maxsplit=4); w, h = int(parts[1]), int(parts[2]); px = parts[4]
    raw = b''.join(b'\0' + px[y * w * 3:(y + 1) * w * 3] for y in range(h))
    c = lambda t, d: struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d))
    p.with_suffix('.png').write_bytes(b'\x89PNG\r\n\x1a\n' + c(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) + c(b'IDAT', zlib.compress(raw)) + c(b'IEND', b''))
P
echo "RUN_END $R: $(ls "$R" | tr '\n' ' ')"
for t in $times; do [ -s "$R/$t.ppm" ] || { echo "RUN_FAILED: no screenshot at $t s"; exit 1; }; done
