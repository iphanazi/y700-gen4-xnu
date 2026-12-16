#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Recover the kernel log from retained.bin (16 copies, odd ones inverted). Votes each bit by the decay odds measured on the Y700."""
import math, sys
KEEP_SIZE, OFF, N, SZ, HEAD = 0x800000, 0x10000, 16, 0x7ef00, 0x20000
LEGACY = (0x100000, 0x10000, 16, 0xef00, 0x6000)

def layout(size):
    if size == LEGACY[0]: return LEGACY[1:]
    if size >= OFF + N * SZ: return (OFF, N, SZ, HEAD)
    raise ValueError(f'unexpected retained.bin size: {size:#x}')

def decode(d, p10=.075, p01=.0065):
    off, n, sz, head_len = layout(len(d))
    one = math.log((1 - p10) / p01); zero = math.log(p10 / (1 - p01))   # evidence for a stored 1 from reading 1 / reading 0
    step = one - zero
    weak_diff = 4.0 / step
    out = bytearray(sz); weak = 0
    ev = [d[off + i * sz:off + (i + 1) * sz] for i in range(0, n, 2)]
    od = [d[off + i * sz:off + (i + 1) * sz] for i in range(1, n, 2)]
    # Exact bit-slice LLR sum: with n/2 even and n/2 odd inverted copies, t = (even_ones - odd_ones) * (one - zero).
    # Process 8 bits in parallel using SWAR bit-counters (4-bit lanes per bit position, 8 lanes per 32-bit int).
    # Keep a direct byte lookup table mapping each byte (0..255) to its 8x4-bit unpacked nibble mask.
    lut = [sum(((x >> b) & 1) << (b * 4) for b in range(8)) for x in range(256)]
    for pos in range(sz):
        ec = lut[ev[0][pos]] + lut[ev[1][pos]] + lut[ev[2][pos]] + lut[ev[3][pos]] + lut[ev[4][pos]] + lut[ev[5][pos]] + lut[ev[6][pos]] + lut[ev[7][pos]]
        oc = lut[od[0][pos]] + lut[od[1][pos]] + lut[od[2][pos]] + lut[od[3][pos]] + lut[od[4][pos]] + lut[od[5][pos]] + lut[od[6][pos]] + lut[od[7][pos]]
        v = 0
        for b in range(8):
            diff = ((ec >> (b * 4)) & 0xf) - ((oc >> (b * 4)) & 0xf)
            if diff > 0: v |= 1 << b
            if abs(diff) < weak_diff: weak += 1
        out[pos] = v
    head, ring = bytes(out[:head_len]), bytes(out[head_len:])
    g = ring.find(b'\0' * 8)
    tail = (ring[g:] + ring[:g]) if g >= 0 else ring
    return head.rstrip(b'\0'), tail.strip(b'\0'), weak
if __name__ == '__main__':
    h, t, w = decode(open(sys.argv[1], 'rb').read())
    print(h.decode('latin-1')); 
    if t: print('\n----- latest part of the log -----\n' + t.decode('latin-1'))
    print(f'[{len(h)} + {len(t)} bytes, {w} uncertain bits]', file=sys.stderr)
