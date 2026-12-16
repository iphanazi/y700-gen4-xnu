#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# agent-setup.sh NAME: on the build host, from a copy of this repository, makes agents/NAME, so that several people or agents can build and test at the
# same time: repo/ (filled by Y700_AGENT=NAME tests/sync-to-build-host.sh), xnu/ (the kernel source to edit: one commit for each kernel/NNNN-*.patch on
# top of the reference's), port/ (the reference's worktree with our patches, made from them, do not edit), kc/ (kernel output).
# Run it again, from the agent's own repo/, after a change of kernel/*.patch. It stops when xnu/ or port/ has changes that are not in those patches.
set -euo pipefail; cd "$(dirname "$0")/.."; N=${1:?name}; case "$N" in *[!a-z0-9-]*) echo "only a-z, 0-9 and -"; exit 1;; esac
. tools/where.sh; [ -z "$D" ] || [ "$(basename "$D")" = "$N" ] || { echo "this is the copy of $(basename "$D"), not of $N"; exit 1; }
D=$B/agents/$N; A=$B/onepluspad-2pro-macos; X=$B/y700-xnu; BASE=$(git -C "$X" rev-parse -q --verify 'refs/tags/y700-base^{commit}' || git -C "$X" log --format=%H -1 91d1ccf^)     # the reference's last patch (tools/xnu-source.sh)
sum() { (cd "$D/port" && { git diff; git ls-files -o -z | xargs -0r sha256sum; } | sha256sum); }
mkdir -p "$D/repo/out"
if [ -d "$D/port" ] && [ "$(sum)" != "$(cat "$D/port.sum" 2>/dev/null)" ]; then echo "$D/port was changed by hand: keep your change as a patch, then delete port.sum and port/ yourself"; exit 1; fi
new=$D/xnu.new; [ ! -e "$new" ] || { echo "left over from a failed run, look at it first: $new"; exit 1; }
git clone -q --shared --no-checkout "$X" "$new"; git -C "$new" checkout -q --detach "$BASE"
for f in kernel/[0-9][0-9][0-9][0-9]-*.patch; do case "$f" in */0002-*) continue;; esac
  git -C "$new" -c user.name=y700 -c user.email=y700@local.invalid am -q --keep-cr "$PWD/$f" || { echo "does not apply: $f"; exit 1; }; done
if [ -d "$D/xnu" ]; then
  if [ -n "$(git -C "$D/xnu" status --porcelain)" ] || { [ "$(git -C "$D/xnu" rev-parse 'HEAD^{tree}')" != "$(git -C "$new" rev-parse 'HEAD^{tree}')" ] && [ "$(git -C "$D/xnu" rev-parse HEAD)" != "$(cat "$D/xnu.head" 2>/dev/null)" ]; }; then
    rm -rf "${new:?}"; echo "$D/xnu has changes that are not in kernel/*.patch: save them (git format-patch) first"; exit 1; fi
  rm -rf "${D:?}/xnu"
fi
mv "$new" "$D/xnu"; git -C "$D/xnu" rev-parse HEAD > "$D/xnu.head"
[ ! -d "$D/port" ] || git -C "$A" worktree remove --force "$D/port"
tools/setup-port.sh "$D/port"; sum > "$D/port.sum"; [ -e "$D/repo/out/kc.bin" ] || [ ! -e "$B/repo/out/kc.bin" ] || cp "$B/repo/out/kc.bin" "$D/repo/out/"     # a tested collection to start with
echo "ready: $D"
