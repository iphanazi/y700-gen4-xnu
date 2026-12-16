#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Build the reference kernel unmodified; the last log line is the real exit code.
set -uo pipefail; H=$(cd "$(dirname "$0")" && pwd)
B=${Y700_WORK:-$HOME/y700-macos}; R=$B/onepluspad-2pro-macos; O=$B/out/m0-erhai-2
TAG=$(python3 -c "import tomllib;print(tomllib.load(open('$R/pins/kernel-build.lock.toml','rb'))['container']['image'])")
main() {
  mkdir -p "$B/scripts" "$B/out"     # the container's recipe is the reference's own with retried downloads
  [ -s "$B/scripts/Dockerfile.retry" ] || python3 -I "$H/mkdocker.py" "$R/tools/build-support/Dockerfile" "$B/scripts/Dockerfile.retry" || return 91
  if ! docker image inspect "$TAG" >/dev/null 2>&1; then
    ok=; for i in 1 2 3 4 5; do echo "== image try $i $(date '+%F %T')"
      docker build --platform linux/amd64 -t "$TAG" - < "$B/scripts/Dockerfile.retry" && { ok=1; break; }; sleep 60; done
    [ -n "$ok" ] || return 90
  fi
  echo "== kernel $(date '+%F %T')"
  cd "$R" && tools/build kernel --output "$O" --inputs "$B/inputs"
}
mkdir -p "$B/logs"; main 2>&1 | tee "$B/logs/m0-kernel-2.log"; rc=${PIPESTATUS[0]}
echo "REAL_EXIT=$rc $(date '+%F %T')" | tee -a "$B/logs/m0-kernel-2.log"; exit "$rc"
