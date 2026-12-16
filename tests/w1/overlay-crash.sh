#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# tests/w1/overlay-crash.sh [RUNS]: on the build host, from an agent's repo/ (or the shared copy). Builds tests/w1/overlay_crash_test.cpp against
# reference A's PersistOverlay.h, read in place from the read-only checkout after its SHA-256 is checked, with the reference's own compile container
# (clang++ 21, no network), and runs it. Writes only out/w1/. See docs/w1-ufs-data.md section 4.
set -euo pipefail; cd "$(dirname "$0")/../.."
B=${Y700_WORK:-$HOME/y700-macos}; A=$B/onepluspad-2pro-macos; H=$A/drivers/common/ramblock/PersistOverlay.h
WANT=f9bf8b39dc34ff542a7d69fc91db98ec9126ee85c060821eabdfe243bb07bc36   # onepluspad-2pro-macos@403128f
[ "$(git -C "$A" rev-parse HEAD)" = 403128f1fb40a38b2d72ed0c21ed60e0a734bbe5 ] || { echo "reference A is not at 403128f"; exit 1; }
[ "$(sha256sum "$H" | cut -c1-64)" = "$WANT" ] || { echo "PersistOverlay.h is not the reviewed version"; exit 1; }
IMG=$(python3 -I -c "import tomllib,sys;print(tomllib.load(open(sys.argv[1],'rb'))['container']['image'])" "$A/pins/kernel-build.lock.toml")
mkdir -p out/w1
docker run --rm --network none -u "$(id -u):$(id -g)" -e HOME=/tmp -v "$A/drivers/common/ramblock:/ref:ro" -v "$PWD:/w" -w /w "$IMG" \
  /usr/lib/llvm-21/bin/clang++ -std=c++17 -O2 -Wall -Wextra -Werror -I /ref tests/w1/overlay_crash_test.cpp -o out/w1/overlay_crash_test
docker run --rm --network none -u "$(id -u):$(id -g)" -v "$PWD:/w" -w /w "$IMG" out/w1/overlay_crash_test "${1:-3000}"
