#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""mktabletdisk.py OUT ROOT_IMG: task W1 (docs/w1-ufs-data.md 5.2). A sparse file with the tablet's LUN 0 geometry for the emulator: 123,871,232 blocks
of 4096 bytes, a protective MBR, both GPT copies (header at 1, entries at 2; backup entries at 123,871,227, backup header at 123,871,231) with LUN 0's
18 entries as the tablet logged them (tablet-logs/desk7v-usb-live.txt:92-112), the disk GUID and the unique GUIDs of entries 17 and 18 of
drivers/Y700Ufs/Y700UfsDataPlace.h (the other entries' unique GUIDs are made up), and ROOT_IMG copied into macos_root (LBA 10,168,320). So the store
build's partition check passes with its production constants unchanged. Refuses an existing OUT. macos_data stays a hole (reads as zeros)."""
import os, struct, sys, uuid, zlib
from pathlib import Path

BLOCK, BLOCKS = 4096, 123871232
LAST = BLOCKS - 1
DISK = '74CB5D8F-E2DC-C4F9-3A97-F32FE53ADFAA'
APFS = '7C3457EF-0000-11AA-AA11-00306543ECAC'
ROOT_GUID, DATA_GUID = '168CE3E6-0BE3-40A6-8AA2-12094E07DD35', '0DAA0B20-CF3C-4661-B2D8-AD6C53337EC8'
TABLE = [
    ('proinfo', '1DFD76D9-7E4F-434B-9DC6-28F9C983CD91', 6, 773, 0), ('lenovolock', 'CBFB84FE-2179-43E2-BCAF-49C5CD50F79B', 774, 901, 0),
    ('lenovocust', 'AF02CEE5-F4E0-48EA-8009-0147B8979F92', 902, 77701, 0), ('lenovoraw', '5594C694-C871-4B5F-90B1-690A6F68E0F7', 77702, 81797, 0),
    ('ssd', '2C86E742-745E-4FDD-BFD8-B6A7AC638772', 81798, 81799, 0), ('persist', '6C95E238-E343-4BA8-B489-8681ED22AD0B', 81800, 89991, 0),
    ('misc', '82ACC91F-357C-4A68-9C8F-689E1B1A23A1', 89992, 90247, 0), ('keystore', 'DE7D4029-0F5B-41C8-AE7E-F6C023A02B33', 90248, 90375, 0),
    ('frp', '91B72D4D-71E0-4CBF-9B8E-236381CFF17A', 90376, 90503, 0), ('super', '89A12DE1-5E41-4CB3-8B4C-B1441EB5DA38', 90504, 5857671, 0),
    ('vbmeta_system_a', '1344859D-3A6A-4C14-A316-9E696B3A5400', 5857672, 5857687, 0x1004000000000000),
    ('vbmeta_system_b', 'FE3AB853-5B66-4D4A-BF85-8D90AF1C2C4A', 5857688, 5857703, 0x1000000000000000),
    ('metadata', '988A98C9-2910-4123-AAEC-1CF6B1BC28F9', 5857704, 5874087, 0), ('rawdump', '66C9B323-F7FC-48B6-BF96-6F32E335A428', 5874088, 5939623, 0),
    ('pstoredump', '71D24153-E4E2-4275-815C-08E10959803B', 5939624, 5972391, 0), ('userdata', '1B81E7E6-F50D-419B-A739-2AEEF8DA3335', 5972392, 10166695, 0),
    ('macos_root', APFS, 10168320, 22751231, 0), ('macos_data', APFS, 22751232, 123871226, 0),
]

def guid(s): return uuid.UUID(s).bytes_le

def entries():
    out = bytearray(32 * 128)
    for i, (name, kind, first, last, attr) in enumerate(TABLE):
        unique = guid(ROOT_GUID) if name == 'macos_root' else guid(DATA_GUID) if name == 'macos_data' else uuid.uuid5(uuid.NAMESPACE_OID, f'y700-w1-{i}').bytes_le
        e = guid(kind) + unique + struct.pack('<QQQ', first, last, attr) + name.encode('utf-16-le').ljust(72, b'\0')
        out[i * 128:(i + 1) * 128] = e
    return bytes(out)

def header(my, other, at, crc):
    h = bytearray(92)
    struct.pack_into('<8sIIIIQQQQ16sQIII', h, 0, b'EFI PART', 0x00010000, 92, 0, 0, my, other, 6, 123871226, guid(DISK), at, 32, 128, crc)
    struct.pack_into('<I', h, 16, zlib.crc32(bytes(h)))
    return bytes(h).ljust(BLOCK, b'\0')

def main():
    out, root = Path(sys.argv[1]), Path(sys.argv[2])
    if out.exists(): sys.exit(f'{out} exists: refusing')
    e = entries(); crc = zlib.crc32(e)
    mbr = bytearray(BLOCK)
    mbr[446:462] = struct.pack('<BBBBBBBBII', 0, 0, 2, 0, 0xEE, 0xFF, 0xFF, 0xFF, 1, min(0xFFFFFFFF, BLOCKS - 1))
    mbr[510:512] = b'\x55\xaa'
    size = root.stat().st_size
    if size % BLOCK or size > (22751231 - 10168320 + 1) * BLOCK: sys.exit(f'{root}: does not fit macos_root')
    with open(out, 'xb') as f:
        f.truncate(BLOCKS * BLOCK)
        for lba, data in ((0, bytes(mbr)), (1, header(1, LAST, 2, crc)), (2, e), (123871227, e), (LAST, header(LAST, 1, 123871227, crc))):
            f.seek(lba * BLOCK); f.write(data)
        with open(root, 'rb') as r:                       # macos_root: the image, holes kept
            f.seek(10168320 * BLOCK)
            while chunk := r.read(4 << 20):
                if chunk.count(0) == len(chunk): f.seek(len(chunk), os.SEEK_CUR)
                else: f.write(chunk)
    print(f'{out}: {BLOCKS} blocks of {BLOCK}, GPT with {len(TABLE)} entries, entries CRC {crc:08x}, macos_root <- {root} ({size} bytes)')

main()
