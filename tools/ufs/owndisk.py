#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""owndisk.py: task K4. Is a memory disk our own, by its bytes? A collection with the UFS driver Y700Ufs may boot only our own disk or none
(Apple's recovery disks have programs that erase disks). Our own disk is what tools/mkramdisk.py makes from out/init.elf (ramdisk/init.c):
mkramdisk.py is deterministic, so the guard makes it again in memory and compares, byte for byte, the HFS image and the trust cache that are
being embedded. Then every trusted program is ours, and the disk holds nothing else.
  owndisk.py bundle BOOT.BIN [ELF]   exit 0 when the bundle's disk is our own or absent (tools/all-packages.sh: the bytes really in the bundle)
  import: refusal(hfs, tc, elf) -> None or why (tools/mkadt.py: the bytes it embeds)
Files are read once each, refusing symbolic links, files with more than one hard link and files larger than 16 MiB (checked first)."""
import os, runpy, stat, struct, sys
from pathlib import Path
HERE = Path(__file__).resolve().parent

LIMIT = 16 << 20      # our disk is 4 MiB, its trust cache 54 bytes, out/init.elf some 34 KiB: anything above 16 MiB is not ours

def read_once(path, limit=LIMIT):
    """The bytes of path, read through one descriptor; a link (symbolic or a second hard link), or a file larger than limit (checked on the
    same descriptor, before reading), is refused. limit=None: no size limit (our own BOOT.BIN)."""
    fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW)
    try:
        st = os.fstat(fd)
        if not stat.S_ISREG(st.st_mode) or st.st_nlink != 1: raise ValueError(f'{path}: not a regular file with exactly one link')
        if limit is not None and st.st_size > limit: raise ValueError(f'{path}: {st.st_size} bytes, larger than {limit} bytes: not our own memory disk, not read')
        with os.fdopen(fd, 'rb', closefd=False) as f: data = f.read(st.st_size + 1)
        if len(data) != st.st_size: raise ValueError(f'{path}: changed while it was read')
        return data
    finally:
        os.close(fd)

def expected(elf):
    m = runpy.run_path(str(HERE.parent / 'mkramdisk.py'))               # run_name is not __main__: only the definitions
    exe, cdhash = m['macho'](elf, 'y700.init')
    return m['hfs']({'bin': {'child': exe}, 'dev': {}, 'sbin': {'launchd': exe}}, 1024, 'Y700RAM'), m['trust']([cdhash])

def refusal(hfs, tc, elf):
    try:
        want_hfs, want_tc = expected(elf)
    except Exception as e:                                               # not an ELF mkramdisk.py can take
        return f'out/init.elf does not make a memory disk: {e}'
    if tc != want_tc: return 'its trust cache is not the one tools/mkramdisk.py makes from out/init.elf'
    if hfs != want_hfs: return 'its image is not the one tools/mkramdisk.py makes from out/init.elf'
    return None

if __name__ == '__main__':
    if len(sys.argv) not in (3, 4) or sys.argv[1] != 'bundle': sys.exit(__doc__)
    b = read_once(sys.argv[2], None); n = struct.unpack_from('<4I', b); at = 1040
    if at + sum(n) != len(b): sys.exit(f'{sys.argv[2]}: not a bundle')
    disk = b[at + n[0] + n[1]:at + n[0] + n[1] + n[2]]; tc = b[at + n[0] + n[1] + n[2]:at + sum(n)]
    if not disk and not tc: sys.exit(0)
    why = refusal(disk, tc, read_once(sys.argv[3] if len(sys.argv) == 4 else 'out/init.elf'))
    if why: sys.exit(f'not our own disk: {why}')
