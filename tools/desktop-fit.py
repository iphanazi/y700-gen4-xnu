#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""desktop-fit.py: dry-run size check for the tablet desktop (docs/tablet-desktop.md). Reads files only; writes nothing, ever.

  desktop-fit.py --bundle BOOT.BIN [--loader out/fastboot/loader.bin]
  desktop-fit.py --kc KC --seed SEED --trust TC [--tree-bytes N] [--loader LOADER]
  desktop-fit.py --partition-plan            (prints the LUN 0 layout of docs/tablet-desktop.md, from the saved table's numbers)

With --bundle it reads the bundle header (tools/mkadt.py: <4I1024s> sizes, then kernel, tree, seed, trust). Without it, it lays out a virtual
BOOT.BIN from the parts in the same order, with a tree of --tree-bytes non-zero bytes (default 131072, larger than any tree measured so far).
It prints:
  - BOOT.BIN bytes, against the 768 MiB that loader/xnu.h:84 accepts;
  - the fastboot Image bytes as tools/fastboot-image.py `image` makes it (loader + header page + zero-page bitmap + the non-zero pages),
    against 94 MiB (the largest raw kernel this tablet's ABL has been seen to start, an observation, not a known limit: docs/fastboot.md:19-20) and 768 MiB (fastboot max-download-size, as the coordinator reported it);
  - the kernel window as loader/xnu.h:96-97 and loader/fastboot.c:329-330 compute it (kernel span + args + tree + seed + trust + span/64,
    rounded to 2 MiB), against the 759 MiB from 0x880000000 to the first hole (data/y700-memory.json).
Nothing here talks to a device."""
import argparse, struct, sys
from pathlib import Path

PAGE, MIB = 4096, 1 << 20
ABL_KNOWN = 94 * MIB          # docs/fastboot.md:19-20 (TAY, observed); tools/fastboot-image.py LIMIT
MAX_DOWNLOAD = 768 * MIB      # fastboot getvar max-download-size, as reported by the coordinator
LOADER_LIMIT = 768 * MIB      # loader/xnu.h:84
BASE, FIRST_HOLE = 0x880000000, 0x8af700000   # data/y700-memory.json: granted [0x880000000, 0x8af700000)
SPAN = 0xc00000000 - 0x880000000              # docs/root-disk.md:41-42: 1/64 of 14 GiB = 224 MiB for the kernel's first tables

def up(n, a): return (n + a - 1) // a * a

def macho_span(k):
    """Highest vmaddr+vmsize less the lowest vmaddr of the LC_SEGMENT_64 commands with a size (loader/xnu.h macho() takes kbase..kend the same way)."""
    if k[:4] != b'\xcf\xfa\xed\xfe': return None
    ncmds = struct.unpack_from('<I', k, 16)[0]; at = 32; lo, hi = None, 0
    for _ in range(ncmds):
        cmd, size = struct.unpack_from('<II', k, at)
        if cmd == 0x19:
            name = k[at + 8:at + 24].split(b'\0')[0]; vm, vs = struct.unpack_from('<QQ', k, at + 24)
            if vs and name != b'__PAGEZERO': lo = vm if lo is None else min(lo, vm); hi = max(hi, vm + vs)
        at += size
    return None if lo is None else (lo, hi - lo)

class Stream:
    """Counts the non-zero 4 KiB pages of a byte stream given in pieces, as tools/fastboot-image.py does on the whole BOOT.BIN."""
    def __init__(self): self.buf, self.n, self.nonzero = b'', 0, 0
    def feed(self, b):
        b = self.buf + b; whole = len(b) // PAGE * PAGE
        for i in range(0, whole, PAGE):
            if b[i:i + PAGE].count(0) != PAGE: self.nonzero += 1
        self.n += len(b) - len(self.buf); self.buf = b[whole:]
    def feed_file(self, path, length=None):
        with open(path, 'rb') as f:
            left = length if length is not None else Path(path).stat().st_size
            while left:
                c = f.read(min(left, 16 * MIB))
                if not c: sys.exit(f'{path}: short read')
                self.feed(c); left -= len(c)
    def end(self):
        if self.buf and self.buf.count(0) != len(self.buf): self.nonzero += 1
        if self.buf: self.n_pages = self.n // PAGE + 1
        else: self.n_pages = self.n // PAGE
        return self.nonzero

def mib(n): return f'{n:,} bytes ({n / MIB:.1f} MiB)'

def verdict(label, n, limit, limit_name):
    print(f'  {label}: {mib(n)}  {"fits" if n <= limit else "DOES NOT FIT"} {limit_name} ({limit // MIB} MiB)')

def partition_plan():
    # docs/root-disk.md:93-95 (from the saved table of 2026-12-10): LUN 0 = 123,871,232 blocks of 4096; userdata (16) = 5972392..123871226.
    first, last, total = 5972392, 123871226, 123871232
    align = 2048                                   # 8 MiB in 4 KiB blocks (reference A board.toml alignment_bytes)
    keep_user = 16 * 1024 ** 3 // PAGE             # 16 GiB, reference A's android_gib minimum
    user_last = first + keep_user - 1
    root_first = up(user_last + 1, align); root_blocks = 48 * 1024 ** 3 // PAGE   # reference A v0.7.3 macos_root_gib = 48
    root_last = root_first + root_blocks - 1
    data_first = root_last + 1; data_last = last
    print('LUN 0 plan (4096-byte blocks; only entry 16 shrinks, entries 17 and 18 are new; numbers from the saved table, re-check on the live one):')
    for n, a, z, name, t in [(16, first, user_last, 'userdata', 'unchanged type/GUID/attributes'),
                             (17, root_first, root_last, 'macos_root', '7C3457EF-0000-11AA-AA11-00306543ECAC'),
                             (18, data_first, data_last, 'macos_data', '7C3457EF-0000-11AA-AA11-00306543ECAC (reserved, not written yet)')]:
        print(f'  {n:2}  {a:10} .. {z:10}  {mib((z - a + 1) * PAGE):34}  {name:11} {t}')
    print(f'  gap {user_last + 1}..{root_first - 1} ({root_first - user_last - 1} blocks) for alignment; last usable block {last}, backup GPT at {total - 5}..{total - 1}')

def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--bundle', type=Path); p.add_argument('--kc', type=Path); p.add_argument('--seed', type=Path); p.add_argument('--trust', type=Path)
    p.add_argument('--tree-bytes', type=int, default=131072); p.add_argument('--loader', type=Path)
    p.add_argument('--loader-bytes', type=int, default=679936, help='size of out/fastboot/loader.bin when --loader is not given (measured 2026-12-13)')
    p.add_argument('--partition-plan', action='store_true')
    a = p.parse_args()
    if a.partition_plan: partition_plan(); return
    s = Stream()
    if a.bundle:
        with open(a.bundle, 'rb') as f: head = f.read(1040)
        k, t, sd, tr = struct.unpack_from('<4I', head)
        total = 1040 + k + t + sd + tr
        if total != a.bundle.stat().st_size: sys.exit('not a BOOT.BIN: header sizes do not add up')
        with open(a.bundle, 'rb') as f: f.seek(1040); kb = f.read(min(k, 1 << 20))
        s.feed_file(a.bundle)
    else:
        if not (a.kc and a.seed and a.trust): sys.exit('give --bundle, or --kc, --seed and --trust')
        k, t = a.kc.stat().st_size, a.tree_bytes
        sd = up(a.seed.stat().st_size, PAGE); tr = a.trust.stat().st_size      # tools/mkadt.py:186 pads the seed to whole pages
        total = 1040 + k + t + sd + tr
        with open(a.kc, 'rb') as f: kb = f.read(1 << 20)
        # the 1040-byte header has the four sizes and the arguments: non-zero, as in a real bundle (stand-in bytes)
        s.feed(struct.pack('<4I', k, t, sd, tr).ljust(1040, b'\xff'))
        s.feed_file(a.kc); s.feed(b'\xff' * t); s.feed_file(a.seed); s.feed(bytes(sd - a.seed.stat().st_size)); s.feed_file(a.trust)
    nonzero = s.end(); npages = up(total, PAGE) // PAGE
    loader = a.loader.stat().st_size if a.loader else a.loader_bytes
    image = up(loader + PAGE + up((npages + 7) // 8, PAGE) + nonzero * PAGE, PAGE)   # tools/fastboot-image.py image()
    bootimg = PAGE + image                                                             # tools/fastboot-image.py bootimg()
    print(f'parts: kernel collection {mib(k)}, tree {t:,}, seed {mib(sd)}, trust cache {tr:,}')
    verdict('BOOT.BIN', total, LOADER_LIMIT, 'the loader limit')
    print(f'  BOOT.BIN pages: {nonzero:,} of {npages:,} non-zero ({100 * (npages - nonzero) / npages:.0f}% zero, left out by the fastboot image)')
    verdict('fastboot Image', image, ABL_KNOWN, 'the largest raw kernel ABL has been seen to start (observation, not a limit)')
    verdict('boot.img', bootimg, MAX_DOWNLOAD, 'fastboot max-download-size')
    ks = macho_span(kb)
    if ks is None: print('  kernel window: kernel collection is not a 64-bit Mach-O, not computed'); return
    kbase, ks = ks; pa = BASE + (kbase & (2 * MIB - 1))           # loader/xnu.h:95 slide
    args = up(pa + ks, 0x4000); tree = args + 4096; disk = up(tree + t, PAGE); top = up(disk + sd + tr, 0x4000)
    room = up(top + SPAN // 64 - BASE, 2 * MIB)
    print(f'  kernel span {mib(ks)}; first tables {mib(SPAN // 64)}')
    verdict('kernel window', room, FIRST_HOLE - BASE, 'room from 0x880000000 to the first hole')

if __name__ == '__main__':
    main()
