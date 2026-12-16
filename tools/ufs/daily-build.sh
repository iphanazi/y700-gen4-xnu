#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# daily-build.sh: task W4 (docs/status/w4.md), on the build host in an agent's repo/ (agents/NAME/repo, mode 700 above it). Rebuilds, from
# this tree, the kernel and EVERY driver of the daily collection, then links the collection out/kc-wifistorerw.bin (tools/ufs/link-store.sh
# wifi rw) and records its provenance in out/daily/stamp.json (tools/ufs/daily-fresh.py record): per member the objects' sha256, the source
# commit and the tree's fingerprint. Our image scripts refuse a collection whose stamp does not match the tree
# and the objects as they are (daily-fresh.py check). Why: w3-daily's tree was a copy of w2's, and its collection was linked from the
# Y700Wifi/Y700WifiNet objects m2h's tree had built: no WF10 (HT/VHT/HE), no WF11 (WPA3): the tablet joined at legacy 54 Mbit/s.
#   SRC_COMMIT=<40 hex>  the commit this tree was laid over from (git archive), required.
#   WIFI_FROM=<40 hex>   only for the w4-daily-wf10 tree (agents/w4f): drivers/Y700Wifi and drivers/Y700WifiNet were laid over from that
#                        commit (WF10's e083ab1: m2j's Wi-Fi, no WF11 capability bits 52/75); recorded in the stamp.
#   DATA=ram             (RC1, docs/status/rc1.md) the RAM-data-disk desktop collection instead: out/kc-deskwifinofw.bin, exactly
#                        tools/wifi/collection-deskwifi-nofw.txt (FW=0 tools/wifi/link-desk.sh), with the read-only Y700Ufs and the plain
#                        NativeRamBlock: no store and no UFS write code in the kernel. Its stamp is of kind wifi-ram. Default: DATA=store.
# Takes about 15 minutes; one build at a time per tree (tools/where.sh's lock is taken by each step).
set -euo pipefail; umask 077; cd "$(dirname "$0")/../.."; B=$(cd "${Y700_WORK:-$HOME/y700-macos}" && pwd -P); R=$(pwd -P)
case "$R" in "$B"/agents/*/repo) ;; *) echo "run in an agent's repo/ ($B/agents/NAME/repo), not $R"; exit 1;; esac
D=$(dirname "$R"); [ "$(stat -c %a "$D")" = 700 ] || { echo "$D must be mode 700"; exit 1; }
[[ "${SRC_COMMIT:-}" =~ ^[0-9a-f]{40}$ ]] || { echo "SRC_COMMIT=<the 40-digit commit this tree was laid over from> is required"; exit 1; }
[ -z "${WIFI_FROM:-}" ] || [[ "$WIFI_FROM" =~ ^[0-9a-f]{40}$ ]] || { echo "WIFI_FROM: a 40-digit commit"; exit 1; }
for d in out out/daily out/drivers out/y700-usb out/y700-touch out/y700-wifi out/y700-wifi-net; do [ ! -L "$d" ] || { echo "$d is a symbolic link: refused"; exit 1; }; done
F=tools/ufs/daily-fresh.py
case "${DATA:-store}" in
  store) K=out/kc-wifistorerw.bin L=tools/ufs/collection-deskwifi-nofw-storerw.txt KIND=wifi-rw UFS=store-rw LINK="tools/ufs/link-store.sh wifi rw";;
  ram) K=out/kc-deskwifinofw.bin L=tools/wifi/collection-deskwifi-nofw.txt KIND=wifi-ram UFS=plain LINK="FW=0 tools/wifi/link-desk.sh";;
  *) echo "DATA is store or ram"; exit 1;; esac
python3 -I $F port-check . "$D/port"
fp=$(python3 -I $F fingerprint .); start=$(date +%s)
mkdir -p out/daily; rm -f out/daily/stamp.json "$K"      # first: a failed build must leave nothing an image could be made from
echo "daily-build: tree $fp, commit $SRC_COMMIT${WIFI_FROM:+, Wi-Fi from $WIFI_FROM}, start $(date -u +%FT%TZ)"
step() { local n=$1; shift; echo "== $n"; if ! env "$@" > "out/daily/$n.log" 2>&1; then tail -30 "out/daily/$n.log"; echo "daily-build: $n failed"; exit 1; fi; tail -2 "out/daily/$n.log"; }
step kernel tools/build-kernel.sh
step gop-softgpu tools/build-drivers.sh
step services drivers/Y700Services/build.sh
step usb drivers/Y700Usb/build.sh
step touch drivers/Y700Touch/build.sh
step a830 drivers/Y700A830/build.sh
step cpuperf drivers/Y700CpuPerf/build.sh
step wifi drivers/Y700Wifi/build.sh
step wifinet drivers/Y700WifiNet/build.sh
step "ufs-$UFS" FLAVOUR="$UFS" drivers/Y700Ufs/build.sh
step desktop drivers/Desktop/build.sh
# shellcheck disable=SC2086 # LINK is words
step link $LINK
[ "$(python3 -I $F fingerprint .)" = "$fp" ] || { echo "daily-build: the tree changed during the build: refused"; rm -f "$K"; exit 1; }
python3 -I $F record . --stamp out/daily/stamp.json --start "$start" --commit "$SRC_COMMIT" --fingerprint "$fp" --kind "$KIND" --collection "$K" \
  --list "$L" --kernel-dir "$D/kc" --work "$B" ${WIFI_FROM:+--wifi-from "$WIFI_FROM"}
find out/ -type f -perm /077 -exec chmod go-rwx {} + 2> /dev/null || true
python3 -I $F check . --stamp out/daily/stamp.json --collection "$K" --list "$L" --kernel-dir "$D/kc" --work "$B" --commit "$SRC_COMMIT"
