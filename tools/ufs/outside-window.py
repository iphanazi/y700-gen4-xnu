#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""outside-window.py BASE COPY FIRST LAST: task W1 (docs/w1-ufs-data.md 5.2). COPY must equal BASE byte for byte everywhere outside 4096-byte blocks
FIRST..LAST (the store window), both files the same size. Reads only the allocated extents of either file (SEEK_DATA/SEEK_HOLE): a hole reads as zeros.
Prints WRITES_CONFINED yes/NO and how many bytes inside the window differ from BASE."""
import errno, os, sys
base, copy, first, last = sys.argv[1], sys.argv[2], int(sys.argv[3]), int(sys.argv[4])
lo, hi = first * 4096, (last + 1) * 4096
def extents(fd, size):
    at, out = 0, []
    while at < size:
        try: d = os.lseek(fd, at, os.SEEK_DATA)
        except OSError as e:
            if e.errno == errno.ENXIO: break           # no data after `at`: the end
            raise                                     # anything else is a failure, never "nothing to compare
        h = os.lseek(fd, d, os.SEEK_HOLE); out.append((d, h)); at = h
    return out
a, b = os.open(base, os.O_RDONLY), os.open(copy, os.O_RDONLY)
size = os.fstat(a).st_size
if os.fstat(b).st_size != size: print('WRITES_CONFINED NO: the copy has another size'); sys.exit(1)
spans = sorted(extents(a, size) + extents(b, size)); merged = []
for s, e in spans:
    if merged and s <= merged[-1][1]: merged[-1][1] = max(merged[-1][1], e)
    else: merged.append([s, e])
bad, inside, checked = [], 0, 0
for s, e in merged:
    at = s
    while at < e:
        n = min(e - at, 8 << 20)
        x, y = os.pread(a, n, at), os.pread(b, n, at)
        if len(x) != n or len(y) != n: print(f'WRITES_CONFINED NO: a short read at byte {at}'); sys.exit(1)
        if x != y:
            for off in range(0, n, 4096):
                if x[off:off + 4096] != y[off:off + 4096]:
                    p = at + off
                    if lo <= p < hi: inside += 4096
                    elif len(bad) < 8: bad.append(p // 4096)
                    else: bad.append(None)
        checked += n; at += n
bad_n = len(bad)
if not checked: print('WRITES_CONFINED NO: nothing was compared (the fixture has no data?)'); sys.exit(1)
print(f"WRITES_CONFINED {'NO' if bad else 'yes'}: {checked} allocated bytes compared, {inside} bytes inside the window differ from the fixture"
      + (f"; {bad_n} differing blocks outside, first LBAs {[x for x in bad if x is not None][:8]}" if bad else ''))
sys.exit(1 if bad else 0)
