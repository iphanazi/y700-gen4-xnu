#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# mkroblock.sh [ssh options] HOST: task K4, on a Mac. Makes the test disk of tests/roblock.sh, a GPT disk with 4096-byte blocks (as the tablet's
# UFS LUN 0) holding three partitions: "spare" (1 MiB of known bytes: SHA-256 of a counter), "y700test", an APFS container made by macOS
# itself (hdiutil, no sudo) whose volume holds /pattern, the 256 MiB file of tools/mkapfs.sh (every 8 bytes of 16 KiB block N are N) and
# nothing else: no program of Apple's, and "65" (256 KiB of zeros; a name that looks like a number, for the boot argument parser).
# Puts it on the build host as out/roblock.img (Y700_AGENT=NAME: that agent's copy). The emulator reads it through a read-only virtio disk.
set -euo pipefail; H=${!#}; O=("${@:1:$#-1}"); R=${Y700_REPO:-y700-macos/${Y700_AGENT:+agents/$Y700_AGENT/}repo}; W=$(mktemp -d)
attached() { hdiutil info | awk -v p="$W/c.dmg" '/^image-path/ { m = index($0, p) } m && /^\/dev/ && !x { print $1; x = 1 }'; }
clean() { local d; d=$(attached) && { [ -z "$d" ] || hdiutil detach -quiet -force "$d"; } && d=$(attached) && [ -z "$d" ] && rm -r "${W:?}" || echo "perhaps still attached, not deleted: $W"; }; trap clean EXIT
lim() { perl -e 'alarm shift; exec @ARGV' "$@"; }              # hdiutil has hung before
mkdir -p "$W/mnt"
lim 60 hdiutil create -quiet -size 300m -fs APFS -volname Y700TEST -layout NONE -type UDIF -o "$W/c.dmg"
lim 60 hdiutil attach -nobrowse -noverify -mountpoint "$W/mnt" "$W/c.dmg" > /dev/null
python3 -I -c "import struct,sys; [sys.stdout.buffer.write(struct.pack('<Q', i) * 2048) for i in range(16384)]" > "$W/mnt/pattern"; sync
lim 60 hdiutil detach -quiet "$(attached)"; [ -z "$(attached)" ]; [ "$(dd if="$W/c.dmg" bs=1 skip=32 count=4 2>/dev/null)" = NXSB ] || { echo "not a bare APFS container"; exit 1; }
python3 -I - "$W/c.dmg" "$W/roblock.img" <<'P'
import hashlib, struct, sys, uuid, zlib
B = 4096; apfs = open(sys.argv[1], 'rb').read(); assert len(apfs) % B == 0
APFS, DATA = uuid.UUID('7C3457EF-0000-11AA-AA11-00306543ECAC'), uuid.UUID('0FC63DAF-8483-4772-8E79-3D69D8477DE4')
spare = (256, 511); part = (512, 512 + len(apfs) // B - 1); num = (part[1] + 1, part[1] + 64); last_usable = num[1] + 256; total = last_usable + 1 + 5   # entries + backup header
entries = bytearray(128 * 128)
for i, (t, (f, l), name) in enumerate([(DATA, spare, 'spare'), (APFS, part, 'y700test'), (DATA, num, '65')]):
    entries[i * 128:(i + 1) * 128] = t.bytes_le + uuid.uuid5(uuid.NAMESPACE_OID, 'y700-roblock-%d' % i).bytes_le + struct.pack('<QQQ', f, l, 0) + name.encode('utf-16-le').ljust(72, b'\0')
def header(me, other, entries_at):
    h = bytearray(struct.pack('<8sIIIIQQQQ16sQIII', b'EFI PART', 0x10000, 92, 0, 0, me, other, 6, last_usable, uuid.uuid5(uuid.NAMESPACE_OID, 'y700-roblock').bytes_le,
                              entries_at, 128, 128, zlib.crc32(entries)))
    struct.pack_into('<I', h, 16, zlib.crc32(h)); return bytes(h).ljust(B, b'\0')
img = bytearray(total * B)
img[446:462] = struct.pack('<8BII', 0, 0, 2, 0, 0xee, 0xff, 0xff, 0xff, 1, min(total * 8 - 1, 0xffffffff)); img[510:512] = b'\x55\xaa'   # protective MBR (512-byte LBAs)
img[B:2 * B] = header(1, total - 1, 2); img[2 * B:2 * B + len(entries)] = entries
img[(total - 5) * B:(total - 5) * B + len(entries)] = entries; img[(total - 1) * B:] = header(total - 1, 1, total - 5)
img[part[0] * B:(part[1] + 1) * B] = apfs
img[spare[0] * B:(spare[1] + 1) * B] = b''.join(hashlib.sha256(b'y700-roblock-spare %d' % i).digest() for i in range((spare[1] - spare[0] + 1) * B // 32))
open(sys.argv[2], 'wb').write(img); print(f'{sys.argv[2]}: {total} blocks of {B}; spare {spare}, y700test {part}, 65 {num}')
P
COPYFILE_DISABLE=1 tar --no-xattrs --no-mac-metadata -C "$W" -czf - roblock.img | ssh ${O[@]+"${O[@]}"} "$H" "cd $R/out && rm -f roblock.img && tar -xzf - && ls -l roblock.img && sha256sum roblock.img"
