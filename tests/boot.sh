#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# boot.sh MODE [BOOT.BIN]: boots the card's layout with the tablet's own GRUB in the emulator; prints what mattered.
# A disk beside BOOT.BIN as a file of its own (the same name with .IMG, tools/bundle.sh) goes onto the Linux partition, and where it lies there into DISK.MAP,
# as loader/install.sh does it on the tablet. MAP= is a shell command that changes that map (a filter), for tests of wrong ones.
# MEM= is the machine's memory in MiB (2048); with a disk of its own file that is larger than 64 MiB it has at least the 6144, above 2296 MiB the 8192 of mkadt.py.
# RO=1 makes the card read-only. BOOTS=n starts the machine n times (a reset inside one start is followed). EFI= uses another program.
set -eu; cd "$(dirname "$0")/.."; P=run; M=$1; B=${2:-}; G=$(mktemp -d); trap 'rm -rf $G' EXIT
mkdir -p $G/root/boot $G/x; tar -C $G/x -xf ${GRUB_TAR:-/y/grub.tar}; cp -r $G/x/boot/grub $G/root/boot/
ROOT=$(sed -n 's/^search .*--fs-uuid .*--set=root \([0-9a-f-]\{36\}\)$/\1/p' $G/x/boot/grub/early-uuid.cfg)     # where the tablet's GRUB looks for its files
cat > $G/root/boot/grub/grub.cfg <<'C'
set default="0"
terminal_output console
menuentry 'Armbian (stand-in)' { echo "STANDIN LINUX BOOTED"; sleep 2; halt; }
set timeout_style=hidden
set timeout=0
source $prefix/custom.cfg
C
sed s/@ESP_UUID@/1234-ABCD/ loader/custom-run.cfg >> $G/root/boot/grub/custom.cfg
N=200; [ "$M" != speed ] || N=300; [ -z "$B" ] || { n=$(($(stat -c %s "$B") / 1048576 + 60)); [ $n -le $N ] || N=$n; }; C=$((N * 2048))   # the FAT partition: MiB, sectors
truncate -s ${N}M $G/p1; mkfs.vfat -F 32 -i 1234ABCD -n ARMBI_EFI $G/p1 >/dev/null; mmd -i $G/p1 ::EFI ::EFI/BOOT ::y700 ::y700/$P
echo armed > $G/go; echo "$M" > $G/mode; mcopy -i $G/p1 $G/x/boot/efi/EFI/BOOT/BOOTAA64.EFI ::EFI/BOOT/
[ "${EFI:-}" = none ] || mcopy -i $G/p1 ${EFI:-out/$P.efi} ::y700/$P/$P.efi
mcopy -i $G/p1 $G/go $G/mode ::y700/$P/; [ -z "$B" ] || mcopy -i $G/p1 $B ::y700/$P/BOOT.BIN
I=${B%.BIN}.IMG; [ -n "$B" ] && [ -f "$I" ] || I=; Q=100; [ -z "$I" ] || Q=$(($(stat -Lc %s "$I") / 1048576 * 21 / 20 + 120)); GUID=59373030-0000-4000-8000-00000000B002
truncate -s ${Q}M $G/p2; mkfs.ext4 -q -U "$ROOT" -L armbi_root -d $G/root $G/p2
if [ -n "$I" ]; then
  debugfs -w -R "write $I DISK.IMG" $G/p2 >/dev/null 2>&1; echo "y700-disk 1 $GUID $(stat -Lc %s "$I")" > $G/map      # extents of the tree's last level: "0/ 1 2/ 5 0 - 1 34816 - 34817 2"
  debugfs -R "dump_extents -l DISK.IMG" $G/p2 2>/dev/null | sed 's#[/-]# #g' | awk 'NR > 1 && NF >= 9 { print $5, $7, $9 }' >> $G/map; sed -n '1p;$p' $G/map; eval "${MAP:-cat}" < $G/map > $G/map2; mcopy -i $G/p1 $G/map2 ::y700/$P/DISK.MAP
  i=$(($(stat -Lc %s "$I") >> 20)); m=2048; [ $i -lt 64 ] || m=6144; [ $i -lt 2296 ] || m=8192; [ "${MEM:-0}" -ge $m ] || MEM=$m; fi
truncate -s $((N + Q + 10))M $G/disk; printf "label: gpt\nstart=2048,size=$C,type=U\nstart=$((C + 2048)),size=$((Q * 2048)),type=L,uuid=$GUID\n" | sfdisk -q $G/disk
for p in p1:2048 p2:$((C + 2048)); do dd if=$G/${p%:*} of=$G/disk bs=1M oflag=seek_bytes seek=$((${p#*:} * 512)) conv=notrunc,sparse status=none; done; rm $G/p2
ro=; [ -z "${RO:-}" ] || ro=,readonly=on
for i in $(seq ${BOOTS:-1}); do
  timeout ${T:-240} qemu-system-aarch64 -M virt,gic-version=3 -cpu max -m ${MEM:-2048} -bios /usr/share/qemu-efi-aarch64/QEMU_EFI.fd -device ramfb -device virtio-blk-device,drive=d -drive if=none,id=d,format=raw,file=$G/disk$ro -display none -serial file:$G/ser -net none ${QX:-} >/dev/null 2>&1 || echo "qemu rc=$?"
  tr -d '\r' <$G/ser | sed 's/\x1b\[[0-9;=?]*[A-Za-z]//g' | grep -aE "${SHOW:-=== Y700|save |second boot|wrong bits|loader page|entering|KERNEL|HANDOFF|STANDIN|error:|not start|cannot record|bad |done}" | cut -c1-200 | head -${LINES_MAX:-40}
done
mkdir -p out/last; rm -f out/last/*; dd if=$G/disk of=$G/p1o bs=512 skip=2048 count=$C status=none; for f in log1.txt log2.txt retained.bin; do mcopy -n -i $G/p1o ::y700/$P/$f out/last/ 2>/dev/null || true; done; cp $G/ser out/last/serial.txt
