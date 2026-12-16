#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""mkdeskdisk.py ROOT_IMG OUT: task K4, on the build host. The emulator's stand-in for the tablet's LUN 0 after docs/tablet-desktop.md's layout: a
sparse GPT disk with 4096-byte blocks and a 32-entry list, `macos_root` (48 GiB, Apple APFS type, at block 2048) holding ROOT_IMG (reference A's
SHNGROOT root image, tools/desktop/assemble_root.py) at its start, and `macos_data` (4 GiB, Apple APFS type, left empty). ROOT_IMG is only read;
its holes stay holes. OUT must not exist. tools/ufs/deskrun.sh gives OUT to QEMU as a read-only virtio disk."""
import hashlib, os, struct, sys, uuid, zlib
B, MIB = 4096, 1 << 20
src, out = sys.argv[1], sys.argv[2]
if os.path.exists(out): sys.exit(f'{out} exists')
APFS = uuid.UUID('7C3457EF-0000-11AA-AA11-00306543ECAC')
size = os.stat(src).st_size
root = (2048, 2048 + (48 << 30) // B - 1); data = (root[1] + 1, root[1] + (4 << 30) // B)
if size > (root[1] - root[0] + 1) * B: sys.exit('the root image does not fit macos_root')
ARRAY = 16384 // B                                                          # UEFI: each entry array area is at least 16 KiB (4 blocks), the 32 entries at its start
last_usable = data[1]; total = last_usable + 1 + ARRAY + 1                 # backup entry area + backup header
entries = bytearray(32 * 128)
for i, ((f, l), name) in enumerate([(root, 'macos_root'), (data, 'macos_data')]):
    entries[i * 128:(i + 1) * 128] = APFS.bytes_le + uuid.uuid5(uuid.NAMESPACE_OID, 'y700-desk-%d' % i).bytes_le + struct.pack('<QQQ', f, l, 0) + name.encode('utf-16-le').ljust(72, b'\0')
def header(me, other, at):
    h = bytearray(struct.pack('<8sIIIIQQQQ16sQIII', b'EFI PART', 0x10000, 92, 0, 0, me, other, 2 + ARRAY, last_usable, uuid.uuid5(uuid.NAMESPACE_OID, 'y700-desk').bytes_le,
                              at, 32, 128, zlib.crc32(entries)))
    struct.pack_into('<I', h, 16, zlib.crc32(h)); return bytes(h).ljust(B, b'\0')
fd = os.open(out, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
try:
    os.ftruncate(fd, total * B)
    mbr = bytearray(512); mbr[446:462] = struct.pack('<8BII', 0, 0, 2, 0, 0xee, 0xff, 0xff, 0xff, 1, min(total - 1, 0xffffffff)); mbr[510:512] = b'\x55\xaa'
    os.pwrite(fd, bytes(mbr), 0); os.pwrite(fd, header(1, total - 1, 2), B); os.pwrite(fd, bytes(entries), 2 * B)
    os.pwrite(fd, bytes(entries), (total - 1 - ARRAY) * B); os.pwrite(fd, header(total - 1, 1, total - 1 - ARRAY), (total - 1) * B)
    digest, zero, at = hashlib.sha256(), bytes(8 * MIB), 0
    with open(src, 'rb') as f:
        while chunk := f.read(8 * MIB):
            digest.update(chunk)
            if chunk != zero[:len(chunk)]: os.pwrite(fd, chunk, root[0] * B + at)
            at += len(chunk)
    os.fsync(fd)
finally:
    os.close(fd)
print(f'{out}: {total} blocks of {B}; macos_root {root}, macos_data {data}; root image {size} bytes, sha256 {digest.hexdigest()}')
