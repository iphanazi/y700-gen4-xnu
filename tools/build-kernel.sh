#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# build-kernel.sh: on the build host, builds the kernel of this copy's worktree (tools/where.sh: the shared y700-port, or the agent's own port/, as
# tools/setup-port.sh made it). About 3 minutes, one build at a time. The last line is REAL_EXIT, and the exit code is the same.
set -uo pipefail; cd "$(dirname "$0")/.." || exit 1; . tools/where.sh; [ -d "$P/kernel" ] || { echo "no kernel worktree: $P"; exit 1; }
( cd "$P" && rm -rf "${K:?}" && tools/build kernel --output "$K" --inputs "$B/inputs" ) 2>&1 | tee "$L"; r=${PIPESTATUS[0]}; echo "REAL_EXIT=$r" | tee -a "$L"; exit "$r"
