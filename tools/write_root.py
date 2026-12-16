#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Ported from yzddmr6/onepluspad-2pro-macos@2dc0253:image/write_root.py (same file at 403128f). Y700 additions, marked "Y700:": the target must
# also match fixed numbers (disk GUID, partition unique GUID, first block, size in blocks), the image's SHNGROOT v1 header is checked, and without
# --yes-write nothing is written: the default is a dry run that does every check and opens the target read-only.
"""Install root.img on LUN 0's macos_root partition, then verify every written byte (docs/tablet-desktop.md, step G).

  write_root.py IMAGE PARTITION SHA256 --disk-guid G --part-guid G --first-lba N --blocks N [--yes-write]
  write_root.py IMAGE PARTITION SHA256 ... --verify-only        (reads the partition back and compares, writes nothing)
  write_root.py IMAGE FILE SHA256 ... --stand-in [--verify-only] (agents' rehearsal: FILE is a regular file of exactly --blocks * 4096 bytes in
                                                                 place of the partition; never writes, refuses a device)

Needs Python 3.11 or newer (hashlib.file_digest) and util-linux sfdisk with --json. Run as root, by the owner, beside the tablet."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import stat
import subprocess
import sys

APFS = '7c3457ef-0000-11aa-aa11-00306543ecac'
BLOCK = 8 << 20
SECTOR = 4096                                          # Y700: LUN 0 has 4096-byte blocks (docs/root-disk.md:93)


def partition_ok(entry):
    return entry.get('type', '').lower() == APFS and entry.get('name') == 'macos_root'


def check_target(fd, want):
    st = os.fstat(fd)
    if not stat.S_ISBLK(st.st_mode):
        raise ValueError('target must be a block partition')
    major, minor = os.major(st.st_rdev), os.minor(st.st_rdev)
    sys_ = Path(f'/sys/dev/block/{major}:{minor}').resolve(strict=True)
    if not (sys_ / 'partition').is_file():
        raise ValueError('target must be a partition')
    # Y700: the real node (/dev/sda), not /dev/block/MAJ:MIN: sfdisk names partitions after the path it is given, and '/dev/block/8:0p1' does
    # not exist (found on the tablet, 12-13: the stand-in rehearsal skips this check).
    parent = (Path('/dev/block') / (sys_.parent / 'dev').read_text().strip()).resolve(strict=True)
    if not stat.S_ISBLK(os.stat(parent).st_mode):
        raise ValueError(f'parent {parent} is not a block device')
    table = json.loads(subprocess.check_output(['sfdisk', '--json', parent]))['partitiontable']
    if table['label'] != 'gpt' or table['unit'] != 'sectors':
        raise ValueError('expected a GPT partition table')
    if table.get('sectorsize') != SECTOR:                                                   # Y700
        raise ValueError(f'expected {SECTOR}-byte sectors, sfdisk says {table.get("sectorsize")}')
    if table.get('id', '').lower() != want.disk_guid.lower():                              # Y700: the disk itself, not a name
        raise ValueError(f'disk GUID {table.get("id")} is not {want.disk_guid}')
    entry, = (e for e in table['partitions'] if os.stat(e['node']).st_rdev == st.st_rdev)
    if not partition_ok(entry):
        raise ValueError('refusing partition: expected GPT Apple APFS and macos_root')
    if entry.get('uuid', '').lower() != want.part_guid.lower():                            # Y700
        raise ValueError(f'partition unique GUID {entry.get("uuid")} is not {want.part_guid}')
    if (entry['start'], entry['size']) != (want.first_lba, want.blocks):                    # Y700
        raise ValueError(f'partition is {entry["start"]}+{entry["size"]}, expected {want.first_lba}+{want.blocks}')
    for key in ('start', 'size'):                     # sysfs counts 512-byte units
        if entry[key] * table['sectorsize'] != int((sys_ / key).read_text()) * 512:
            raise ValueError('kernel and on-disk partition geometry disagree')
    return entry['size'] * table['sectorsize']


def check_stand_in(fd, want):                         # Y700: rehearsal on a regular file, read-only; the GPT checks need a real disk
    st = os.fstat(fd)
    if not stat.S_ISREG(st.st_mode):
        raise ValueError('--stand-in needs a regular file, never a device')
    if st.st_size != want.blocks * SECTOR:
        raise ValueError(f'stand-in is {st.st_size} bytes, expected --blocks * {SECTOR} = {want.blocks * SECTOR}')
    print(f'STAND-IN {want.partition}: a regular file, not macos_root; the GPT checks of the real run are skipped')
    return st.st_size


def check_image(source, size):                       # Y700: SHNGROOT v1 header as image/assemble_root.py writes it
    head = source.read(4096)
    source.seek(0)
    if head[:8] != b'SHNGROOT' or int.from_bytes(head[8:12], 'little') != 1:
        raise ValueError('missing SHNGROOT v1 manifest')
    if hashlib.sha256(head[:4064]).digest() != head[4064:]:
        raise ValueError('manifest digest differs')
    if int.from_bytes(head[16:24], 'little') != size:
        raise ValueError('manifest image size differs from the file')


def readback(disk, size):
    disk.seek(0)
    remaining = size
    digest = hashlib.sha256()
    while remaining:
        buf = disk.read(min(BLOCK, remaining))
        if not buf:
            raise OSError('short readback')
        digest.update(buf)
        remaining -= len(buf)
    return digest.hexdigest()


def install(image, target, expected, want):
    if want.stand_in and want.yes_write:                 # Y700: the rehearsal never writes, whoever calls this
        raise ValueError('--stand-in never writes: --yes-write refused')
    with image.open('rb') as source:
        st = os.fstat(source.fileno())
        if not stat.S_ISREG(st.st_mode) or st.st_size == 0 or st.st_size % 4096:
            raise ValueError('expected a nonempty, aligned regular image')
        check_image(source, st.st_size)
        if not want.verify_only:
            if hashlib.file_digest(source, 'sha256').hexdigest() != expected:
                raise ValueError('image digest mismatch')
            source.seek(0)
        write = want.yes_write and not want.verify_only and not want.stand_in
        # O_EXCL on a Linux block device: refused while it is mounted or opened exclusively elsewhere. It does not stop ordinary opens
        # by other processes; the procedure's mount and holder checks cover that part.
        fd = os.open(target, (os.O_RDWR if write else os.O_RDONLY) | os.O_EXCL)
        with os.fdopen(fd, 'r+b' if write else 'rb', buffering=0) as disk:
            if (check_stand_in(fd, want) if want.stand_in else check_target(fd, want)) < st.st_size:
                raise ValueError('partition is too small')
            if want.verify_only:
                got = readback(disk, st.st_size)
                print(f'{st.st_size} bytes read back: {got}', 'MATCH' if got == expected else 'DIFFERENT')
                return got == expected
            if not write and want.stand_in:
                print(f'dry run: every check passed; would write {st.st_size} bytes to {target}. Stand-in rehearsal: nothing is ever written.')
                return True
            if not write:
                print(f'dry run: every check passed; would write {st.st_size} bytes to {target}. Add --yes-write to write.')
                return True
            remaining = st.st_size
            while remaining:
                buf = source.read(min(BLOCK, remaining))
                if not buf or disk.write(buf) != len(buf):
                    raise OSError('short image read or partition write')
                remaining -= len(buf)
            os.fsync(fd)
            os.posix_fadvise(fd, 0, st.st_size, os.POSIX_FADV_DONTNEED)
            if readback(disk, st.st_size) != expected:
                raise OSError('partition readback digest mismatch')
            print(f'{st.st_size} bytes verified: {expected}')
            return True


if __name__ == '__main__':
    if sys.version_info < (3, 11):
        sys.exit('needs Python 3.11 or newer')
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter, allow_abbrev=False)
    parser.add_argument('image', type=Path)
    parser.add_argument('partition', type=Path)
    parser.add_argument('sha256')
    parser.add_argument('--disk-guid', required=True)
    parser.add_argument('--part-guid', required=True)
    parser.add_argument('--first-lba', type=int, required=True)
    parser.add_argument('--blocks', type=int, required=True)
    mode = parser.add_mutually_exclusive_group()      # Y700: no abbreviation (allow_abbrev=False), never both
    mode.add_argument('--yes-write', action='store_true', help='really write; without it, a dry run')
    mode.add_argument('--verify-only', action='store_true', help='read the partition back and compare; writes nothing')
    parser.add_argument('--stand-in', action='store_true', help='rehearse on a regular file (never a device); refuses --yes-write')   # Y700
    args = parser.parse_args()
    if args.stand_in and args.yes_write:
        parser.error('--stand-in never writes: --yes-write refused')
    sys.exit(0 if install(args.image, args.partition, args.sha256, args) else 1)
