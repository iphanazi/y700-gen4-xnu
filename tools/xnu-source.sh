#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# xnu-source.sh XNU: on the build host, makes $Y700_WORK/y700-xnu, the kernel source that tools/agent-setup.sh clones: Apple's xnu-12377.121.6 from XNU (your
# clone of apple-oss-distributions/xnu) with the patch series of onepluspad-2pro-macos 403128f, one commit a patch, the last one tagged y700-base.
# Needs $Y700_WORK/onepluspad-2pro-macos at that commit. Only for changing the kernel: tools/build-kernel.sh lets the reference fetch its own source.
set -euo pipefail; B=${Y700_WORK:-$HOME/y700-macos}; S=${1:?a clone of https://github.com/apple-oss-distributions/xnu}; X=$B/y700-xnu
A=$B/onepluspad-2pro-macos; P=$A/kernel/patches/xnu-12377.121.6; C=ac9718fb1af618d5ce8678d0dc6e8a58f252216f TREE=d40e43821a1b554b5982877b32d79c409115fedf
[ ! -e "$X" ] || { echo "$X exists already"; exit 1; }
[ "$(git -C "$A" rev-parse --short=7 HEAD)" = 403128f ] || { echo "$A is not at 403128f"; exit 1; }
git -C "$S" cat-file -e "$C^{commit}" || { echo "$S has not the commit $C (tag xnu-12377.121.6)"; exit 1; }
git clone -q --no-checkout "$S" "$X.new"; git -C "$X.new" checkout -q -b y700 "$C"; n=0
while read -r p; do case "$p" in ""|"#"*) continue;; esac
  git -C "$X.new" -c user.name=y700 -c user.email=y700@local.invalid am -q --keep-cr "$P/$p" || { echo "does not apply: $p ($X.new is left for a look)"; exit 1; }; n=$((n + 1)); done < "$P/series"
[ "$(git -C "$X.new" rev-parse 'HEAD^{tree}')" = "$TREE" ] || { echo "$n patches applied, but the result is not the tree this port was made on ($X.new is left for a look)"; exit 1; }
git -C "$X.new" tag y700-base; mv "$X.new" "$X"; echo "ready: $X, $n patches"
