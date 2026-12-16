#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# to-tablet.sh NAME [DIR]: from the Mac, copies the package DIR on the build host (default ~/y700-macos/pkg/NAME) to the tablet's ~/y700-run/NAME,
# for tools/on-tablet.sh NAME. Nothing is installed or armed, nothing is rebooted. The tablet's Linux partition must keep 1 GiB free after the copy:
# otherwise nothing is copied. The copy goes to ~/y700-run/NAME.part first and is renamed only after its SHA256SUMS check, so a broken copy never
# has the name on-tablet.sh looks for. An existing ~/y700-run/NAME is left alone: remove it first if it is to be replaced.
# SPARE=bytes to keep free (default 1 GiB). BUILD=ssh arguments of the build host (default Y700_BUILD_SSH), TABLET=user@host
# (default Y700_TABLET); both defaults come from tools/local.env (tools/local.env.example).
set -euo pipefail
N=${1:?name of the package}; case "$N" in *[!A-Za-z0-9._-]*|.*|*.part) echo "NAME: only letters, digits, . _ -, not ending in .part"; exit 1;; esac
S=${2:-y700-macos/pkg/$N}; case "$S" in *[!A-Za-z0-9._/-]*) echo "DIR: only letters, digits, . _ - /"; exit 1;; esac; . "$(dirname "$0")/local.sh"
T=${TABLET:-${Y700_TABLET:-}} BUILD=${BUILD:-${Y700_BUILD_SSH:-}}; [ -n "$T" ] || y700_need Y700_TABLET "user@host of the tablet's Linux"
[ -n "$BUILD" ] || y700_need Y700_BUILD_SSH "ssh's arguments for the build host"; read -r -a B <<< "$BUILD"
b() { ssh "${B[@]}" "$@"; }; t() { ssh -o BatchMode=yes -o ConnectTimeout=8 "$T" "$@"; }
b "cd $S && sha256sum --quiet -c SHA256SUMS" || { echo "the package $S on the build host is missing or damaged"; exit 1; }
size=$(b "du -sb $S" | cut -f1); [ "${size:-0}" -gt 0 ] || { echo "cannot measure $S"; exit 1; }; t "mkdir -p ~/y700-run"
t "[ ! -e ~/y700-run/$N ]" || { echo "~/y700-run/$N is on the tablet already; remove it there first if it is to be replaced"; exit 1; }
t "rm -rf ~/y700-run/$N.part"      # only a copy of ours that broke off earlier
avail=$(t "df -B1 --output=avail ~/y700-run | tail -1 | tr -d ' '"); need=$((size + ${SPARE:-1073741824}))
[ "$avail" -ge "$need" ] || { echo "the tablet has $((avail >> 20)) MiB free, this package needs $((need >> 20)) (its size and $((${SPARE:-1073741824} >> 20)) MiB to spare); nothing copied"; exit 1; }
echo "copying $((size >> 20)) MiB to $T:~/y700-run/$N ($((avail >> 20)) MiB free)"
b "tar -C $S -cf - ." | t "mkdir ~/y700-run/$N.part && tar -C ~/y700-run/$N.part -xf -" || { t "rm -rf ~/y700-run/$N.part" || true; echo "the copy broke off; nothing is left on the tablet"; exit 1; }
t "cd ~/y700-run/$N.part && sha256sum --quiet -c SHA256SUMS && sync && mv -T ~/y700-run/$N.part ~/y700-run/$N" || { t "rm -rf ~/y700-run/$N.part" || true; echo "the copy on the tablet does not match; removed"; exit 1; }
echo "ready: tools/on-tablet.sh $N"
