#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# fastboot-image.sh y700|qemu NAME [extra boot args]: on the build host, a boot image for `fastboot boot` (docs/fastboot.md) from what tools/bundle.sh takes:
# out/kc.bin (KC=), DISK=, DISPLAY_ON=, DISPLAY_IDENTITY=, the boot arguments. bundle.sh makes out/BOOT-TARGET.BIN as always; this adds the loader
# (loader/fastboot.c) and writes out/fastboot/NAME/: boot.img (for fastboot boot), Image (its kernel, for the emulator), BOOT.BIN, SHA256SUMS.
# The disk must go into BOOT.BIN (DISK_APART=0): this loader reads no storage. RAW=1 keeps BOOT.BIN's zero pages (a larger image). The Image may not
# exceed 94 MiB, the largest this tablet's ABL is known to start (LIMIT_MIB= raises it, for the emulator).
# TEXT_OFFSET= (where -kernel puts the image) and SCREEN=BASE,SIZE,WIDTH,HEIGHT,ROW are for emulator tests.
set -euo pipefail; cd "$(dirname "$0")/.."; T=${1:?y700 or qemu}; N=${2:?name}; shift 2
case "$T" in y700|qemu) ;; *) echo "target is y700 or qemu"; exit 1;; esac
case "$N" in *[!A-Za-z0-9._-]*|.*) echo "NAME: letters, digits, . _ -"; exit 1;; esac
[ "${DISK_APART:-0}" = 0 ] || { echo "DISK_APART=1 needs the card: the fastboot loader cannot read it"; exit 1; }
# Desktop images (DESKTOP=1) on the tablet: up to 192 MiB, the largest size ABL is known to start (cores8-pad192 PASS, 2026-12-14;
# cores8-pad256 hung before Linux). Other images keep 94 MiB unless LIMIT_MIB says otherwise; nothing above 192 for the tablet.
if [ -z "${LIMIT_MIB:-}" ] && [ "${DESKTOP:-0}" = 1 ]; then LIMIT_MIB=192; fi
case "${LIMIT_MIB:-}" in ""|[1-9]|[1-9][0-9]|[1-9][0-9][0-9]) ;; *) echo "LIMIT_MIB: a whole number of MiB, 1-999"; exit 1;; esac
if [ "$T" = y700 ] && [ -n "${LIMIT_MIB:-}" ] && [ "$LIMIT_MIB" -gt 192 ]; then echo "LIMIT_MIB above 192: ABL hung at 256 MiB"; exit 1; fi
O=out/fastboot/$N; rm -rf "$O"; mkdir -p "$O"; r=tests/run-in-container.sh
DISK_APART=0 tools/bundle.sh "$T" "$@"
$r bash loader/fastboot-build.sh | tail -1
$r python3 tools/fastboot-image.py image --loader out/fastboot/loader.bin --bundle "out/BOOT-$T.BIN" --target "$T" ${RAW:+--raw} \
  --text-offset "${TEXT_OFFSET:-0}" ${SCREEN:+--screen "$SCREEN"} ${LIMIT_MIB:+--limit-mib "$LIMIT_MIB"} -o "$O/Image"
$r python3 tools/fastboot-image.py bootimg --kernel "$O/Image" -o "$O/boot.img"
cp "out/BOOT-$T.BIN" "$O/BOOT.BIN"
$r python3 tools/fastboot-image.py check "$O/boot.img" --bundle "$O/BOOT.BIN"
(cd "$O" && sha256sum boot.img Image BOOT.BIN > SHA256SUMS && cat SHA256SUMS)
