#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# setup-port.sh [DIR]: on the build host, makes the Y700 worktree of the reference (default $Y700_WORK/y700-port) with every kernel/NNNN-*.patch
# at the end of its patch series, in the order of their numbers. 0002 is not applied: it is only for a kernel that boots without a collection.
set -eu; cd "$(dirname "$0")/.."; R=$PWD; B=${Y700_WORK:-$HOME/y700-macos}; D=${1:-$B/y700-port}
git -C "$B/onepluspad-2pro-macos" worktree add -q --detach "$D" 403128f; P=$D/kernel/patches/xnu-12377.121.6
for f in "$R"/kernel/[0-9][0-9][0-9][0-9]-*.patch; do case "$f" in */0002-*) continue;; esac; n=local/$(basename "$f"); cp "$f" "$P/$n"; cp "$f.license" "$P/$n.license"; echo "$n" >> "$P/series"; done; tail -5 "$P/series"
