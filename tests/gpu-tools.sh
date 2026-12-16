#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# gpu-tools.sh: task G1's two read-only tools (docs/gpu-g1.md). Runs anywhere with python3; the firmware cases run only where the
# build host's firmware folders exist (they are never in this repository).
#   1. tools/gpu/fwcheck.py --selftest: made-up GMU/SQE/AQE/ZAP images parse, each broken one is refused for its reason.
#   2. tools/gpu/dtfacts.py on the live tree (LIVE=, default $Y700_WORK/inputs/y700-live.dtb): exit 0; UFS behind the apps SMMU at
#      SID 0x60, the GPU and GMU alone behind 0x3da0000; the chip id line says DIFFERS; 14 GPU levels; and its --selftest (altered
#      copies in memory: two GMU levels, an added CX host interrupt, missing or cut properties, UFS moved behind the GPU SMMU).
#   3. fwcheck on the tablet copy alone: not ready (its SQE/AQE are linux-firmware builds); on reference A's GMU/SQE/AQE plus the
#      tablet's ZAP: ready; the same set with one byte of the ZAP changed: not ready. Everything temporary lives in one private
#      folder made by mktemp and removed on exit.
set -u; cd "$(dirname "$0")/.."; bad=0; W=${Y700_WORK:-$HOME/y700-macos}; LIVE=${LIVE:-$W/inputs/y700-live.dtb}
py() { python3 -I -B "$@"; }
ok() { echo "ok   $1"; }; no() { echo "FAIL $1"; bad=1; }
D=$(mktemp -d) || { echo "FAIL mktemp"; exit 1; }
[ -n "$D" ] && [ -d "$D" ] || { echo "FAIL mktemp gave no folder"; exit 1; }
trap 'rm -rf -- "$D"' EXIT

py tools/gpu/fwcheck.py --selftest | grep -q 'all cases passed' && ok "fwcheck selftest" || no "fwcheck selftest"
py tools/gpu/fwcheck.py --nonsense > /dev/null; [ $? = 2 ] && ok "fwcheck refuses an unknown option" || no "fwcheck option"

if [ -s "$LIVE" ]; then
  py tools/gpu/dtfacts.py "$LIVE" > "$D/dt.txt"; rc=$?
  [ $rc = 0 ] && ok "dtfacts exit 0" || no "dtfacts exit $rc"
  grep -q '/soc@0/ufs@1d84000 *  */soc@0/iommu@15000000 SID 0x60 mask 0x0$' "$D/dt.txt" && ok "UFS behind the apps SMMU, SID 0x60" || no "UFS line"
  grep -q '/soc@0/gmu@3d37000 *  */soc@0/iommu@3da0000 SID 0x5 mask 0x0$' "$D/dt.txt" && ok "GMU behind the GPU SMMU, SID 5" || no "GMU line"
  grep -q 'display (SID 0x800) behind /soc@0/iommu@15000000: yes$' "$D/dt.txt" && ok "GPU SMMU carries only the GPU and GMU" || no "SMMU separation line"
  grep -q '^chip id (compatible).*DIFFERS$' "$D/dt.txt" && ok "chip id differs from the references" || no "chip id line"
  grep -q '^gpu opp-table: 14 levels' "$D/dt.txt" && ok "14 GPU levels" || no "GPU levels"
  grep -q '^sids gpu, lpac / gmu .* same$' "$D/dt.txt" && ok "SIDs same as the references" || no "SID line"
  py tools/gpu/dtfacts.py --selftest "$LIVE" | grep -q 'all cases passed' && ok "dtfacts selftest (altered trees)" || no "dtfacts selftest"
else
  echo "skip dtfacts: no $LIVE"
fi

T=$W/inputs/firmware/y700-gpu-20261213; V=$W/onepluspad-2pro-macos/firmware/vendor/erhai/Adreno830
if [ -d "$T" ] && [ -d "$V" ]; then
  py tools/gpu/fwcheck.py "$T" > "$D/fw1.txt"; rc=$?
  [ $rc = 1 ] && grep -q 'linux-firmware' "$D/fw1.txt" && ok "tablet copy alone: not ready (linux-firmware SQE/AQE)" || no "tablet copy alone (rc $rc)"
  py tools/gpu/fwcheck.py "$T/sm8750/LENOVO/elden" "$V" > "$D/fw2.txt"; rc=$?
  [ $rc = 0 ] && grep -q 'Elden Attestation CA' "$D/fw2.txt" && ok "proposed set: ready, ZAP names the Elden chain" || no "proposed set (rc $rc)"
  F=$D/set; mkdir "$F" || { no "mkdir"; exit 1; }
  cp "$V"/gen80000_gmu.bin "$V"/gen80000_sqe.fw "$V"/gen80000_aqe.fw "$T/sm8750/LENOVO/elden/gen80000_zap.mbn" "$F"/ || { no "copy"; exit 1; }
  chmod u+w "$F"/gen80000_* || { no "chmod"; exit 1; }
  py -c 'import sys; f=open(sys.argv[1], "r+b"); f.seek(0x2000); c=f.read(1)[0]; f.seek(0x2000); f.write(bytes([c ^ 0xff]))' "$F/gen80000_zap.mbn" ||
    { no "byte change"; exit 1; }
  py tools/gpu/fwcheck.py "$F" > "$D/fw3.txt"; rc=$?
  [ $rc = 1 ] && grep -q 'UNKNOWN' "$D/fw3.txt" && ok "one changed ZAP byte: not ready" || no "changed ZAP (rc $rc)"
else
  echo "skip firmware cases: no $T or $V"
fi
[ $bad = 0 ] && echo "all passed"; exit $bad
