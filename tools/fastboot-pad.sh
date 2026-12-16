#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# fastboot-pad.sh BASE NAME MIB: on the build host, the ABL size test of task M1 (docs/gpu-userland.md 6). BASE is the out/fastboot folder of a boot
# image that already passed on the tablet (boot.img, Image, BOOT.BIN, SHA256SUMS, as tools/fastboot-image.sh wrote them). Writes out/fastboot/NAME/:
# the same Image with zero bytes appended up to MIB MiB (tools/fastboot-image.py pad: payload byte for byte, only image_size changes), its boot.img,
# a copy of BASE's BOOT.BIN, SHA256SUMS and base.txt (what it was made from). The 94 MiB limit is raised to MIB for this image only.
# NAME should start with the base's judge rule (cores8-pad128 for a cores8 image), so tools/fb-tablet.sh judges it the same way.
set -euo pipefail; cd "$(dirname "$0")/.."; B=${1:?BASE folder}; N=${2:?name}; M=${3:?MiB}
case "$N" in *[!A-Za-z0-9._-]*|.*) echo "NAME: letters, digits, . _ -"; exit 1;; esac
case "$M" in ""|*[!0-9]*) echo "MIB: a whole number"; exit 1;; esac
[ "$M" -le 256 ] || { echo "MIB: at most 256 (this is a size test, not a new limit)"; exit 1; }
(cd "$B" && sha256sum --quiet -c SHA256SUMS) || { echo "$B: missing files or SHA256SUMS does not match"; exit 1; }
O=out/fastboot/$N; [ ! -e "$O" ] || { echo "$O exists: move it away first"; exit 1; }; mkdir -p "$O"
python3 -I tools/fastboot-image.py pad "$B/Image" --to-mib "$M" --limit-mib "$M" -o "$O/Image"
python3 -I tools/fastboot-image.py bootimg --kernel "$O/Image" -o "$O/boot.img"
cp "$B/BOOT.BIN" "$O/BOOT.BIN"
python3 -I tools/fastboot-image.py check "$O/boot.img" --bundle "$O/BOOT.BIN"
# The payload must be the base's, byte for byte: the first len(base Image) bytes differ only in image_size (offset 16, 8 bytes).
n=$(stat -c %s "$B/Image"); cmp -s <(head -c 16 "$B/Image") <(head -c 16 "$O/Image") && cmp -s <(tail -c +25 "$B/Image") <(head -c "$n" "$O/Image" | tail -c +25) \
  || { echo "padded Image differs from the base beyond image_size"; exit 1; }
{ echo "base $(cd "$B" && pwd -P)"; cat "$B/SHA256SUMS"; echo "padded to $M MiB with zero bytes (tools/fastboot-image.py pad)"; } > "$O/base.txt"
(cd "$O" && sha256sum boot.img Image BOOT.BIN > SHA256SUMS && cat SHA256SUMS)
