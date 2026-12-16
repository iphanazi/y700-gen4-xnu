#!/bin/bash
# install.sh retain|bite|xnu|speed : arms one test. Files go to /boot/efi/y700/run, plus one block in /boot/grub/custom.cfg.
# Does not touch BOOTAA64.EFI, the Linux kernels or the internal storage. Does not reboot.
# DISK.IMG, a disk too large for BOOT.BIN, stays where it is: the loader reads it by block number, so do not move, change or delete it before the test.
set -euo pipefail
M=${1:-}; case "$M" in retain|bite|xnu|speed) ;; *) echo "usage: install.sh retain|bite|xnu|speed"; exit 1;; esac
cd "$(dirname "$0")"; [ "$(id -u)" = 0 ] || { echo "run with sudo"; exit 1; }
if [ -z "${ESP_DIR:-}" ]; then   # the overrides are for tests/install-test.sh
[ "$(findmnt -no UUID /boot/efi)" = @ESP_UUID@ ] || { echo "unexpected EFI partition, stopping"; exit 1; }
case "$(findmnt -no SOURCE /boot/efi)" in /dev/mmcblk*) ;; *) echo "EFI partition is not the SD card, stopping"; exit 1;; esac; fi
# Disarm an earlier test first: whatever fails below, the next reboot must not start an old payload.
D=${ESP_DIR:-/boot/efi}/y700/run; RESULTS=${RESULTS_DIR:-/var/lib/y700-run}; mkdir -p "$D"; rm -f "$D/go"; sync
sha256sum -c SHA256SUMS    # after disarming: a broken package must not leave the earlier test armed
# plain NAME: refuses NAME when it is there and not a regular file of its own (a symbolic link could lead to a device such as /dev/mmcblk0).
plain() { [ ! -e "$1" ] && [ ! -L "$1" ] || { [ -f "$1" ] && [ ! -L "$1" ]; } || { echo "$1 is a link or not a regular file, stopping"; exit 1; }; }
# disk_map PART: writes DISK.MAP (loader/disk.h) for DISK.IMG on the partition PART, then reads the blocks it names, past the file system and the cache, and compares.
# Ubuntu 26.04 ships uutils dd, which fails on iflag=direct,skip_bytes,count_bytes,fullblock ("IO error: Invalid input"); GNU dd is gnudd there.
DD=$(command -v gnudd || command -v dd)
disk_map() {
  local p=$1 at=0 l s n sum TD T; sync DISK.IMG
  # Written in a fresh folder only root can enter, then renamed: nobody can swap the file for a link meanwhile, and the rename replaces a link named DISK.MAP, never what it points to.
  TD=$(mktemp -d DISK.MAP.XXXXXX) && [ -d "$TD" ] || { echo "cannot make a folder for the map, stopping"; return 1; }; T=$TD/map   # disk_map runs under ||, where set -e is off: every step checks itself
  filefrag -e -b4096 "$(readlink -f DISK.IMG)" | awk -v h="y700-disk 1 $(lsblk -ndo PARTUUID "$p") $(stat -c %s DISK.IMG)" 'BEGIN { print h }
    /unwritten|delalloc|unknown|encoded|encrypted|not_aligned|inline|tail_packed/ { bad = 1 }
    /^ *[0-9]+: / { gsub(/[.:]+/, " "); print $2, $4, $6; n++ } END { exit bad || !n }' > "$T" || { rm -rf "$TD"; echo "DISK.IMG does not lie on the card in plain blocks, stopping"; return 1; }
  chmod 644 "$T" && mv -fT "$T" DISK.MAP && rmdir "$TD" || { rm -rf "$TD"; echo "cannot put the map in place, stopping"; return 1; }
  sum=$({ while read -r l s n; do head -c $(((l - at) * 4096)) /dev/zero; "$DD" if="$p" bs=4M iflag=direct,skip_bytes,count_bytes,fullblock skip=$((s * 4096)) count=$((n * 4096)) status=none; at=$((l + n)); done < <(tail -n +2 DISK.MAP)
    head -c $(($(stat -c %s DISK.IMG) - at * 4096)) /dev/zero; } | sha256sum | cut -d' ' -f1)
  grep -qx "$sum  DISK.IMG" SHA256SUMS || { echo "the blocks of DISK.IMG on $p do not hold the file, stopping"; return 1; }
  echo "DISK.IMG: $(($(wc -l < DISK.MAP) - 1)) extents on $p, read back and right"; }
plain DISK.IMG; plain DISK.MAP; plain BOOT.BIN    # stat must measure what cp copies
if [ "$M" = xnu ] && [ -f DISK.IMG ]; then
  P=${DISK_PART:-$(findmnt -nro SOURCE -T "$(readlink -f DISK.IMG)")}     # DISK_PART: only for the tests
  K=$(lsblk -ndo PKNAME "$(findmnt -no SOURCE /boot/efi)" || true)        # the card
  [ -n "${DISK_PART:-}" ] || { [ "$(findmnt -nro FSTYPE -T "$(readlink -f DISK.IMG)")" = ext4 ] && [ -n "$K" ] && [ "$(lsblk -ndo PKNAME "$P")" = "$K" ]; } ||
    { echo "DISK.IMG must be on the Linux partition of the SD card, not on $P; stopping"; exit 1; }
  disk_map "$P" || { rm -f DISK.MAP; exit 1; }
fi
G=${GRUB_DIR:-/boot/grub}; C=$G/custom.cfg; grep -q 'custom.cfg' "$G/grub.cfg" || { echo "grub.cfg does not load custom.cfg, stopping"; exit 1; }
[ -e "$C.before-probe" ] || cp -a "$C" "$C.before-probe"
# Keep every earlier result before clearing the card: nothing is deleted unless its copy compares equal.
KEEP=(); for f in mode ran done log1.txt log2.txt retained.bin; do [ ! -e "$D/$f" ] || KEEP+=("$f"); done
if [ -e "$D/ran" ] || [ -e "$D/retained.bin" ]; then
  O=$RESULTS/$(date +%Y%m%d-%H%M%S); mkdir -p "$RESULTS"; mkdir "$O"
  for f in "${KEEP[@]}"; do cp "$D/$f" "$O/$f"; cmp "$D/$f" "$O/$f"; done; sync; echo "earlier results kept in $O"
fi
rm -f "$D"/{ran,done,log1.txt,log2.txt,retained.bin,BOOT.BIN,DISK.MAP,run.efi,mode}     # what is copied in below is new, not written through an old name
need=$(($([ "$M" = xnu ] && stat -c %s BOOT.BIN 2>/dev/null || echo 0) + (16 << 20)))    # the results need 9 MiB
free=$(($(stat -fc '%a * %S' "$D"))); [ "$free" -ge "$need" ] || { echo "the small FAT partition has only $((free >> 20)) MiB free, this test needs $((need >> 20)); nothing is armed"; exit 1; }
cp run.efi "$D/"; cmp run.efi "$D/run.efi"
if [ "$M" = xnu ]; then [ -f BOOT.BIN ] || { echo "BOOT.BIN is missing"; exit 1; }; cp BOOT.BIN "$D/"; cmp BOOT.BIN "$D/BOOT.BIN"
  if [ -f DISK.IMG ]; then cp DISK.MAP "$D/"; cmp DISK.MAP "$D/DISK.MAP"; fi; fi
echo "$M" > "$D/mode"
T=$(mktemp); sed -e '/^# >>> y700-probe >>>$/,/^# <<< y700-probe <<<$/d' -e '/^# >>> y700-run >>>$/,/^# <<< y700-run <<<$/d' "$C" > "$T"; cat custom-run.cfg >> "$T"
grub-script-check "$T"; cat "$T" > "$C"; rm -f "$T"
sync; echo armed > "$D/go"; sync
echo "READY: $M. The next reboot runs the test (two short boots), then Linux starts."
