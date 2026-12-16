#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# tests/w1/mkadt-store-test.sh: task W1, on the build host in agents/w1/repo after tools/ufs/link-store.sh desk ro|rw. tools/mkadt.py's pairing of the
# persistent Data store's arguments with the store builds (docs/w1-ufs-data.md section 2): the accepted shapes pass, every listed mistake is refused.
# Emulator target only (no tablet input is used); writes only out/w1/mkadt-test.BIN.
set -u; cd "$(dirname "$0")/../.."; r=tests/run-in-container.sh; bad=0; n=0
D=/y/agents/w1/desk
DATA=y700-ufs-data=0DAA0B20-CF3C-4661-B2D8-AD6C53337EC8,22751232,123871226 LBA=data-store-lba=22751232 V="y700-store-virtio=1 y700-ufs-publish=macos_root"
case1 () {   # WANT(pass|refuse) KC ARGS [desktop]
  local want=$1 kc=$2 args=$3 desk=${4:-desktop} extra=()
  [ "$desk" = desktop ] && extra=(--memory-mib 10240 --virtio 29 --desktop --seed "$D/scratch-data.img" --trust "$D/desktop.tc")
  out=$($r python3 tools/mkadt.py --reference /y/onepluspad-2pro-macos --native /y/UniXNU-native --target qemu --kernel "$kc" "${extra[@]}" \
        "--args=$args" --output out/w1/mkadt-test.BIN 2>&1); rc=$?; n=$((n+1))
  if [ "$want" = pass ] && [ $rc = 0 ]; then echo "ok   pass:   $args"
  elif [ "$want" = refuse ] && [ $rc != 0 ] && grep -q "refused" <<< "$out"; then echo "ok   refuse: $args -> $(grep -o 'refused.*' <<< "$out" | head -1 | cut -c1-110)"
  else echo "FAIL want $want: $kc $args -> rc $rc: $(tail -2 <<< "$out")"; bad=1; fi
}
RW=out/kc-deskstorerw.bin RO=out/kc-deskstorero.bin
case1 pass   $RW "$V data-persist=2 $DATA $LBA"
case1 pass   $RW "$V data-persist=2 $DATA $LBA y700-ufs-store-init=1"
case1 pass   $RW "$V data-persist=2 $DATA $LBA y700-ufs-store-erase=1"
case1 pass   $RW "$V data-persist=1 $DATA $LBA"
case1 pass   $RO "$V data-persist=1 $DATA $LBA"
case1 refuse $RW "$V data-persist=2 $LBA"
case1 refuse $RW "$V data-persist=2 y700-ufs-data=0DAA0B20-CF3C-4661-B2D8-AD6C53337EC9,22751232,123871226 $LBA"
case1 refuse $RW "$V data-persist=2 y700-ufs-data=0DAA0B20-CF3C-4661-B2D8-AD6C53337EC8,22751232,123871225 $LBA"
case1 refuse $RW "$V data-persist=2 $DATA"
case1 refuse $RW "$V data-persist=2 $DATA data-store-lba=22751233"
case1 refuse $RW "$V data-persist=2 data-persist=2 $DATA $LBA"
case1 refuse $RW "$V data-persist=2 $DATA $DATA $LBA"
case1 refuse $RW "$V data-persist=2 $DATA $LBA y700-ufs-store-init=1 y700-ufs-store-erase=1"
case1 refuse $RW "$V data-persist=1 $DATA $LBA y700-ufs-store-init=1"
case1 refuse $RW "$V data-persist=2 $DATA $LBA y700-ufs-store-init=2"
case1 refuse $RW "$V data-persist=2 $DATA $LBA data-store-replace=1"
case1 refuse $RW "$V data-persist=2 $DATA $LBA sheng-data-reset=1"
case1 refuse $RW "$V data-persist=2 $DATA $LBA data-store-flatten=1"
case1 refuse $RW "$V data-persist=0 $DATA"
case1 refuse $RW "$V data-persist=3 $DATA $LBA"
case1 refuse $RW "$V $DATA y700-ufs-wtest=256"
case1 refuse $RO "$V data-persist=2 $DATA $LBA"
case1 refuse $RO "$V data-persist=1 $DATA $LBA y700-ufs-store-erase=1"
case1 refuse $RO "$DATA y700-ufs-wtest=256" none
case1 refuse out/kc.bin "data-persist=1" none
case1 refuse out/kc.bin "$DATA" none
case1 refuse out/kc.bin "y700-ufs-wtest=256" none
case1 refuse $RW "data-persist=2 $DATA $LBA"
case1 refuse $RW "y700-ufs-publish=macos_root data-persist=2 $DATA $LBA"
case1 refuse $RW "$V y700-ufs-publish=macos_data data-persist=2 $DATA $LBA"
case1 refuse $RW "$V y700-ufs=2 data-persist=2 $DATA $LBA"
case1 refuse $RW "$V data-persist=2 $DATA $LBA piano-reset-after=100"
case1 pass   $RW "$V data-persist=2 $DATA $LBA piano-reset-after=420"
case1 refuse $RW "$V $DATA y700-ufs-wtest=256" none
case1 refuse out/kc-ufsstorerw.bin "$V data-persist=2 $DATA $LBA"
case1 pass   out/kc-ufsstorerw.bin "$V $DATA y700-ufs-wtest=256" none
case1 refuse out/kc-ufsstorerw.bin "$V $DATA" none
# W2: y700-data-required=1 only with the write build and data-persist=2, =1 only, once
case1 pass   $RW "$V data-persist=2 $DATA $LBA y700-data-required=1"
case1 refuse $RW "$V data-persist=1 $DATA $LBA y700-data-required=1"
case1 refuse $RW "$V data-persist=2 $DATA $LBA y700-data-required=2"
case1 refuse $RW "$V data-persist=2 $DATA $LBA y700-data-required=1 y700-data-required=1"
case1 refuse $RO "$V data-persist=1 $DATA $LBA y700-data-required=1"
case1 refuse out/kc.bin "y700-data-required=1" none
echo "$n cases"; [ $bad = 0 ] && echo "mkadt-store-test: all passed"; exit $bad
