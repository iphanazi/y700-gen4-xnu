# SPDX-License-Identifier: BSD-2-Clause-Patent
# where.sh: sourced on the build host from the repository's folder. Sets B (work folder), D, P (kernel worktree), K (kernel output), L (build log) from the
# place of this copy: B/agents/NAME/repo has everything of its own in B/agents/NAME, any other copy uses the shared tree. An agent's copy never
# falls back to the shared tree. Then waits for the lock that setup, build and link share, so that none sees the other's half-made folders.
B=${Y700_WORK:-$HOME/y700-macos}; B=$(cd "$B" && pwd -P); H=$(pwd -P)
case "$H" in "$B"/agents/*/repo) D=$(dirname "$H"); P=$D/port; K=$D/kc; L=$D/kc.log;; "$B"/agents/*) echo "not an agent's repo/: $H"; exit 1;; *) D=; P=$B/y700-port; K=$B/out/y700-kc; L=$B/logs/y700-kc.log;; esac
exec 8> "$B/.kernel-build.lock" && flock 8 || { echo "no lock: $B/.kernel-build.lock"; exit 1; }
