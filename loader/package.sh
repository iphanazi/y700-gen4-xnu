#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# package.sh OUTDIR [BOOT.BIN]: the folder install.sh runs from, with its checksum list. Needs out/run.efi (loader/build.sh).
# The disk that tools/bundle.sh left beside BOOT.BIN as a file of its own (the same name with .IMG) goes in as DISK.IMG, unchanged.
# Fills in the UUID of your SD card's EFI partition (Y700_ESP_UUID, tools/local.env.example): install.sh refuses another card, and GRUB looks for it.
set -eu; cd "$(dirname "$0")/.."; . tools/local.sh; O=$1; mkdir -p "$O"; [ -z "$(ls -A "$O")" ] || { echo "$O is not empty"; exit 1; }
cp out/run.efi loader/uninstall.sh "$O/"; for f in custom-run.cfg install.sh; do y700_esp "loader/$f" > "$O/$f"; done; F="run.efi custom-run.cfg"
[ -z "${2:-}" ] || { cp "$2" "$O/BOOT.BIN"; F="$F BOOT.BIN"; D=${2%.BIN}.IMG; [ "$D" = "$2" ] || [ ! -f "$D" ] || { cp "$D" "$O/DISK.IMG"; F="$F DISK.IMG"; }; }
(cd "$O" && { command -v sha256sum >/dev/null && sha256sum $F || shasum -a 256 $F; } > SHA256SUMS && cat SHA256SUMS)
