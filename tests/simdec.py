# SPDX-License-Identifier: BSD-2-Clause-Patent
# Put a known log through the decay measured on the tablet (per page and direction) and decode it.
# usage: simdec.py DUMP [v1]   (a retained.bin of a retain run; see an.py for v1)
import os, random, struct, sys
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '../tools'))
import logdec
V1 = len(sys.argv) > 2 and sys.argv[2] == 'v1'
d = open(sys.argv[1], 'rb').read(); w = struct.unpack('<%dI' % (len(d)//4), d)
pages = len(d) >> 12
def pat(i): v = (i*2654435761+0x59373030)&0xffffffff; return v^(v>>15)
rate = []
for p in range(pages):
    q = (p or 1) if V1 else min(p, pages - 2); u = n = o = 0
    for i in range(q*1024, q*1024+1024): e = pat(i); x = w[i]^e; u += bin(x&~e&0xffffffff).count('1'); n += bin(x&e).count('1'); o += bin(e).count('1')
    rate.append((n/o, u/(32768-o)))
print('worst page 1->0 %.1f%%' % (100*max(r[0] for r in rate)))
random.seed(1)
def run(text, scale):
    c = bytearray(logdec.SZ); pos = 0
    for b in text:
        c[pos] = b; pos += 1
        if pos == logdec.SZ: pos = logdec.HEAD
        if pos >= logdec.HEAD: c[logdec.HEAD + (pos - logdec.HEAD + 7) % (logdec.SZ - logdec.HEAD)] = 0
    m = bytearray(logdec.KEEP_SIZE)
    for i in range(logdec.N): m[logdec.OFF+i*logdec.SZ:logdec.OFF+(i+1)*logdec.SZ] = bytes(x ^ 255 for x in c) if i & 1 else c
    for a in range(logdec.OFF, logdec.OFF + logdec.N * logdec.SZ):
        r10, r01 = rate[(a >> 12) % len(rate)]; b = m[a]
        for k in range(8):
            if random.random() < scale * (r10 if b >> k & 1 else r01): m[a] ^= 1 << k
    h, t, weak = logdec.decode(bytes(m)); full = text
    want = full[:logdec.HEAD] if len(full) > logdec.HEAD else full
    bad = sum(x != y for x, y in zip(h.ljust(len(want), b'\0'), want)); tl = full[-len(t):] if t else b''
    print('scale', scale, 'log', len(text), 'head wrong bytes', bad, 'tail', len(t), 'wrong', sum(x != y for x, y in zip(t, tl)), 'uncertain', weak)
line = ''.join('kernel line %06d: Darwin Kernel Version, something to read\n' % i for i in range(12000)).encode()
for sc in (1, 3, 5):
    for sz in (20000, 150000, 600000): run(line[:sz], sc)
