#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# display-host.sh: task D1, tests/display_host.cpp (dirty segments, hash, stats histogram, row bands) against reference A's NativeGopDisplay
# with drivers/NativeGopDisplay.patch applied. REF= reference A's checkout (default: on the build host the agent's port/ or the shared one).
set -euo pipefail; cd "$(dirname "$0")/.."; H=$(pwd -P)
if [ -z "${REF:-}" ]; then B=$(cd "${Y700_WORK:-$HOME/y700-macos}" 2>/dev/null && pwd -P || true)
  case "$H" in "$B"/agents/*/repo) REF=$(dirname "$H")/port;; *) REF=$B/y700-port;; esac; fi
[ -s "$REF/drivers/soc/display/NativeGopDisplay/NativeGopDisplay.cpp" ] || { echo "no reference A at $REF (set REF=)"; exit 1; }
CXX=${CXX:-$(command -v c++ || command -v clang++ || command -v g++ || true)}
if [ -z "$CXX" ]; then   # the build host has no compiler of its own: the tool container (tests/run-in-container.sh), the work folder at /y
  case "$REF" in "$B"/*) ;; *) echo "no C++ compiler, and $REF is not under $B"; exit 1;; esac
  exec tests/run-in-container.sh env REF="/y/${REF#"$B"/}" bash tests/display-host.sh; fi
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
cp -a "$REF/drivers/soc/display/NativeGopDisplay" "$T/"
(cd "$T" && patch -s -p1 --fuzz=0 --no-backup-if-mismatch -i "$H/drivers/NativeGopDisplay.patch")
"$CXX" -std=c++17 -O2 -Wall -Wextra -Werror -I "$T/NativeGopDisplay" tests/display_host.cpp -o "$T/display_host"
"$T/display_host"
