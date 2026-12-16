#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Y700_AGENT=NAME sync-to-build-host.sh SSH_ARGS...: copies the working tree (without reference/ and out/) to the build host and replaces everything there
# except out/. Edit here, never there. NAME is an agent of tools/agent-setup.sh, and this tree must then be on its branch task/NAME; the copy that
# everybody shares (~/y700-macos/repo) has to be asked for by Y700_AGENT=shared, from a branch that is nobody's task.
# tools/local.env and tools/ufs/desktop-seeds.local.sha256 go along, git or not: loader/package.sh and tools/mkadt.py need them there. A build host that gets
# no tools/local.env this way uses its own ~/.config/y700-macos/local.env. tools/oss/private-strings.txt never leaves this machine.
set -eu; cd "$(dirname "$0")/.."; A=${Y700_AGENT:-}; G=$(git branch --show-current)
case "$A" in "") echo "set Y700_AGENT to your task's name (or shared)"; exit 1;; *[!a-z0-9-]*) echo "Y700_AGENT: only a-z, 0-9 and -"; exit 1;;
  shared) case "$G" in task/*) echo "branch $G belongs to a task, not to the shared copy"; exit 1;; esac; R=y700-macos/repo;;
  *) [ "$G" = "task/$A" ] || { echo "this tree is on branch '$G', not on task/$A"; exit 1; }; R=y700-macos/agents/$A/repo
     ssh "$@" "[ -d ~/y700-macos/agents/$A/port ]" || { echo "no agent folder $A on the build host: run tools/agent-setup.sh $A there first"; exit 1; };; esac
COPYFILE_DISABLE=1 tar --no-xattrs -cf - --exclude .git --exclude reference --exclude out --exclude private-strings.txt . | ssh "$@" "mkdir -p ~/$R/out && cd ~/$R && find . -mindepth 1 -maxdepth 1 ! -name out -exec rm -rf {} + && tar xf -"
