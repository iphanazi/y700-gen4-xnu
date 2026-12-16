#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# storerun.sh NAME SERIES "T1 T2 ..." ["more boot args"]: task W1 (docs/w1-ufs-data.md 5.2), the persistent Data store in the emulator. A copy of K4's
# tools/ufs/deskrun.sh with these differences: the collection is a store build (KC=out/kc-deskstorerw.bin, the default, or out/kc-deskstorero.bin:
# tools/ufs/link-store.sh desk rw|ro); the one virtio disk is WRITABLE: out/w1/store-SERIES.raw, a sparse copy of the fixture DESK/lun0.raw
# (tools/ufs/mktabletdisk.py: the tablet's LUN 0 geometry and GPT), driven by Y700StoreVirtio through the same gate as the UFS path
# (y700-store-virtio=1); the copy is made on the first run of a SERIES (NEW=1) and kept, so the next run of the same SERIES resumes the store.
# DP= data-persist (default 2), RESET= piano-reset-after (default 3000). After the run the copy must equal the fixture everywhere outside the store
# window, LBA 22,751,232..29,042,880 (tools/ufs/outside-window.py): one line WRITES_CONFINED yes/NO, and the run fails on NO (T1: tests/w1/t1-emu.sh). Logs, screenshots and the judge as deskrun.sh: ../runs/NAME.
set -euo pipefail; cd "$(dirname "$0")/../.."; n=$1; series=$2; times=$3; more=${4:-}
[[ "$series" =~ ^[a-z][a-z0-9]{0,15}$ ]] || { echo "series: ^[a-z][a-z0-9]{0,15}\$"; exit 1; }
[[ "$n" =~ ^[a-z][a-z0-9-]{0,15}$ ]] || { echo "run name: ^[a-z][a-z0-9-]{0,15}\$"; exit 1; }
[[ "$times" =~ ^[0-9]+( [0-9]+)*$ ]] || { echo "times: seconds separated by spaces"; exit 1; }
R=../runs/$n; mkdir -p ../runs
if [ -e "$R" ] || [ -L "$R" ]; then [ -d "$R" ] && [ ! -L "$R" ] && [ -f "$R/.k1-run" ] || { echo "$R exists and is not a run folder: refusing"; exit 1; }; fi
MEM=${MEM:-10240}; SMP=${SMP:-8}; DESK=${DESK:-../desk}
W=${Y700_WORK:-$HOME/y700-macos}; W=$(cd "$W" && pwd -P) || exit 1        # the folder tests/run-in-container.sh shows as /y
case "$(pwd -P)" in "$W"/agents/*/repo) A=/y/agents/$(basename "$(dirname "$(pwd -P)")");; *) echo "run in an agent's repo/ under $W"; exit 1;; esac
D=$A/${DESK#../}
SEED=${SEED:-scratch-data.img}; [[ "$SEED" =~ ^[A-Za-z0-9][A-Za-z0-9._-]*$ ]] || { echo "SEED: a file name in $DESK"; exit 1; }
for f in lun0.raw "$SEED" desktop.tc; do [ -s "$DESK/$f" ] || { echo "no $DESK/$f"; exit 1; }; done
KC=${KC:-out/kc-deskstorerw.bin}; case "$KC" in out/kc-deskstorerw.bin|out/kc-deskstorero.bin) ;; *) echo "KC: out/kc-deskstorerw.bin or out/kc-deskstorero.bin"; exit 1;; esac
[ -s "$KC" ] || { echo "no $KC: tools/ufs/link-store.sh desk rw|ro"; exit 1; }
DP=${DP:-2}; RESET=${RESET:-3000}; [[ "$DP" =~ ^[012]$ && "$RESET" =~ ^[1-9][0-9]*$ ]] || { echo "DP 0..2, RESET seconds"; exit 1; }
OV=out/w1/store-$series.raw; mkdir -p out/w1
if [ ! -e "$OV" ]; then [ "${NEW:-0}" = 1 ] || { echo "no $OV: NEW=1 starts a series"; exit 1; }
  cp --sparse=always "$DESK/lun0.raw" "$OV.new" && mv "$OV.new" "$OV"; fi
tests/run-in-container.sh bash loader/build.sh >/dev/null
ARGS="pstore-console=0x7f800000 pstore-console-size=0x10000 log-copies=0x7f810000 piano-reset-after=$RESET vm_compression_limit=1572864"
ARGS="$ARGS sheng-smp=1 dyld_flags=8 exec-log=1 stderr-log=2 native-gop-display-flip=0 native-gop-display-gpu-fence=0"
# reference A tools/build 1321-1363, without its hardware: the owner chain's volumes, no Secure Enclave (acm_fastsim=1), Data in memory
ARGS="$ARGS rootauth=0 union-hide-lower=1 offline-apfs-load=1 acm_fastsim=1 panic_on_crash_disabled=1 data-persist=$DP data-volatile-mib=3072 data-volatile-reserve-mib=512"
ARGS="$ARGS k27-deny-exec=/usr/libexec/mobileactivationd,/usr/libexec/watchdogd,/usr/libexec/PerfPowerServices"
ARGS="$ARGS y700-store-virtio=1 y700-ufs-publish=macos_root y700-ufs-data=0DAA0B20-CF3C-4661-B2D8-AD6C53337EC8,22751232,123871226 native-ram-trace=1"
[ "$DP" = 0 ] || ARGS="$ARGS data-store-lba=22751232"
ARGS="$ARGS $more"   # W1: the system volumes and the store through Y700StoreVirtio
rm -f out/BOOT-qemu.BIN
tests/run-in-container.sh python3 tools/mkadt.py --reference /y/onepluspad-2pro-macos --native /y/UniXNU-native --target qemu --kernel "$KC" \
  --memory-mib "$MEM" --virtio 29 --display --display-identity --desktop --seed "$D/$SEED" --trust "$D/desktop.tc" "--args=$ARGS" --output out/BOOT-qemu.BIN | tail -1
[ -s out/BOOT-qemu.BIN ] || { echo "no bundle"; exit 1; }
QEMU="-smp $SMP -global virtio-mmio.force-legacy=false -drive if=none,id=lun0,format=raw,cache=writeback,file=/w/$OV -device virtio-blk-device,drive=lun0,bus=virtio-mmio-bus.29"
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
python3 -I tools/ufs/outside-window.py "$DESK/lun0.raw" "$OV" 22751232 29042880 | tee "$R/confined.txt"
echo "RUN_END $R: $(ls "$R" | tr '\n' ' ')"
for t in $times; do [ -s "$R/$t.ppm" ] || { echo "RUN_FAILED: no screenshot at $t s"; exit 1; }; done
