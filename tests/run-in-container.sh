#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Runs a command in the tool container with this repository at /w and the work folder (reference checkouts, inputs) at /y, offline.
# Needs: docker build -t y700-tools:1 - < tests/Dockerfile; Y700_WORK (default ~/y700-macos) with onepluspad-2pro-macos,
# UniXNU-native, inputs/, and grub.tar: boot/efi/EFI/BOOT/BOOTAA64.EFI, boot/grub/{arm64-efi,early-uuid.cfg,custom.cfg} of the tablet.
R=$(cd "$(dirname "$0")/.." && pwd); Y=${Y700_WORK:-$HOME/y700-macos}
case "$*" in *live-log.sh*|*boot.sh*|*tests/all.sh*)           # an emulator needs up to 8 GiB: at most three at a time on this machine, the rest wait here
  command -v flock > /dev/null || { echo "flock is missing"; exit 1; }
  while :; do for i in 1 2 3; do exec 9> "$Y/.emulator-$i.lock" || exit 1; flock -n 9 && break 2; done; sleep 3; done;; esac
exec docker run --rm --network none -u "$(id -u):$(id -g)" -v "$R:/w" -v "$Y:/y:ro" -w /w -e PROJECT_REVISION=403128f1fb40a38b2d72ed0c21ed60e0a734bbe5 -e PYTHONDONTWRITEBYTECODE=1 ${IMAGE:-y700-tools:1} "$@"
