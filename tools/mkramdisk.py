#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Memory root disk for the kernel test: an HFS+ volume with ramdisk/init.c as /sbin/launchd and /bin/child, and the trust cache that lets
AMFI run it. Writes OUT.hfs and OUT.tc. In the tool container; nothing in the result comes from Apple.
  mkramdisk.py init.elf OUT"""
import hashlib, struct, sys, uuid
from pathlib import Path
up = lambda v, a: (v + a - 1) & ~(a - 1)

def macho(elf, ident):                                        # static ELF with two PT_LOADs -> signed static Mach-O, and its code hash
    entry, phoff = struct.unpack_from('<QQ', elf, 24); n = struct.unpack_from('<H', elf, 56)[0]; seg = []
    for i in range(n):
        t, _, off, va, _, fs, ms, _ = struct.unpack_from('<IIQQQQQQ', elf, phoff + 56 * i)
        if t == 1: seg.append((va, elf[off:off + fs], ms))
    (tva, text, _), (dva, data, dms) = seg; base = 1 << 32; assert tva == base + 4096 and not dva % 0x4000
    tsz = up(4096 + len(text), 0x4000); assert base + tsz == dva; dsz = up(len(data), 0x4000); link = tsz + dsz
    body = (bytes(4096) + text).ljust(tsz, b'\0') + data.ljust(dsz, b'\0'); slots = link // 4096; name = ident.encode() + b'\0'
    hoff = 88 + len(name); cdlen = hoff + 32 * slots; blob = 20 + cdlen; dmem = up(dms, 0x4000)
    S = lambda nm, va, vs, fo, fs, pr: struct.pack('<II16sQQQQIIII', 0x19, 72, nm, va, vs, fo, fs, pr, pr, 0, 0)
    regs = [0] * 34; regs[32] = entry                         # x0-x28, fp, lr, sp, pc, cpsr
    cmds = [S(b'__PAGEZERO', 0, base, 0, 0, 0), S(b'__TEXT', base, tsz, 0, tsz, 5), S(b'__DATA', dva, dmem, tsz, dsz, 3),
            S(b'__LINKEDIT', dva + dmem, up(blob, 0x4000), link, blob, 1), struct.pack('<6I', 0x32, 24, 1, 11 << 16, 11 << 16, 0),
            struct.pack('<II16s', 0x1b, 24, uuid.uuid5(uuid.NAMESPACE_OID, hashlib.sha256(text + data).hexdigest()).bytes),
            struct.pack('<4I', 5, 288, 6, 68) + struct.pack('<34Q', *regs), struct.pack('<4I', 0x1d, 16, link, blob)]
    c = b''.join(cmds); h = struct.pack('<8I', 0xfeedfacf, 0x100000c, 0, 2, len(cmds), len(c), 1, 0) + c; assert len(h) <= 4096
    body = h + body[len(h):]
    cd = struct.pack('>9I4B4I4Q', 0xfade0c02, cdlen, 0x20400, 2, hoff, 88, 0, slots, link, 32, 2, 0, 12, 0, 0, 0, 0, 0, 0, tsz, 1) + name
    cd += b''.join(hashlib.sha256(body[i:i + 4096]).digest() for i in range(0, link, 4096)); assert len(cd) == cdlen
    return body + struct.pack('>5I', 0xfade0cc0, blob, 1, 0, 20) + cd, hashlib.sha256(cd).digest()[:20]

def trust(hashes):                                            # the kernel's external layout: count, offsets, then one version 1 module
    h = sorted(set(hashes)); return struct.pack('<II', 1, 8) + struct.pack('<I16sI', 1, uuid.uuid5(uuid.NAMESPACE_OID, b''.join(h).hex()).bytes, len(h)) + b''.join(x + b'\2\0' for x in h)

def hfs(tree, blocks, label):                                 # tree: {'dir': {'file': bytes}}; one catalog leaf is enough
    B = 4096; img = bytearray(blocks * B); when = 2082844800 + 1796860800; nxt = 1
    def take(n):
        nonlocal nxt; a = nxt; nxt += n; return a
    def fork(size, start, n, clump=0): return struct.pack('>QII', size, clump, n) + struct.pack('>II', start, n) + bytes(56) if n else bytes(80)
    bm, ext, cat = take(1), take(4), take(32)
    key = lambda parent, s: (parent, s.lower(), struct.pack('>HIH', 6 + 2 * len(s), parent, len(s)) + s.encode('utf-16-be'))
    bsd = lambda mode: struct.pack('>IIBBHI', 0, 0, 0, 0, mode, 1); recs = []; ids = 16
    def folder(parent, s, i, kids):
        recs.append((key(parent, s), struct.pack('>HHII5I', 1, 0, kids, i, when, when, when, when, 0) + bsd(0o40755) + bytes(40)))
        recs.append((key(i, ''), struct.pack('>HHIH', 3, 0, parent, len(s)) + s.encode('utf-16-be')))
    folder(1, label, 2, len(tree)); files = 0
    for dn, fl in tree.items():
        di = ids; ids += 1; folder(2, dn, di, len(fl))
        for fn, data in fl.items():
            fi = ids; ids += 1; files += 1; n = up(len(data), B) // B; at = take(n); img[at * B:at * B + len(data)] = data
            recs.append((key(di, fn), struct.pack('>HHII5I', 2, 2, 0, fi, when, when, when, when, 0) + bsd(0o100755) + bytes(40) + fork(len(data), at, n) + bytes(80)))
            recs.append((key(fi, ''), struct.pack('>HHIH', 4, 0, di, len(fn)) + fn.encode('utf-16-be')))
    recs.sort(key=lambda r: r[0][:2]); leaf = bytearray(B); o = 14; off = []
    for (_, _, k), v in recs: r = k + v; r += bytes(len(r) % 2); off.append(o); leaf[o:o + len(r)] = r; o += len(r)
    off.append(o); assert o < B - 2 * len(off); struct.pack_into('>IIbBHH', leaf, 0, 0, 0, -1, 1, len(recs), 0)
    for i, x in enumerate(off): struct.pack_into('>H', leaf, B - 2 - 2 * i, x)
    def header(nodes, used, depth, root, count, maxkey, compare, attr):
        n = bytearray(B); struct.pack_into('>IIbBHH', n, 0, 0, 0, 1, 0, 3, 0)
        struct.pack_into('>HIIIIHHIIHIBBI', n, 14, depth, root, count, root, root, B, maxkey, nodes, nodes - used, 0, nodes * B, 0, compare, attr)
        n[248] = 0xff00 >> used & 255
        for i, x in enumerate((14, 120, 248, B - 8)): struct.pack_into('>H', n, B - 2 - 2 * i, x)
        return n
    img[ext * B:ext * B + B] = header(4, 1, 0, 0, 0, 10, 0, 2); img[cat * B:cat * B + 2 * B] = header(32, 2, 1, 1, len(recs), 516, 0xcf, 6) + leaf
    for i in [*range(nxt), blocks - 1]: img[bm * B + i // 8] |= 128 >> i % 8
    vh = struct.pack('>HHI4sI4I', 0x482b, 4, 0x100, b'10.0', 0, when, when, 0, when) + struct.pack('>IIIIIIIIIIQ', files, len(tree), B, blocks, blocks - nxt - 1, nxt, B, B, ids, 1, 1)
    vh += bytes(24) + hashlib.sha256(label.encode()).digest()[:8] + fork(B, bm, 1, B) + fork(4 * B, ext, 4, 4 * B) + fork(32 * B, cat, 32, 32 * B) + bytes(160); assert len(vh) == 512
    img[1024:1536] = vh; img[-1024:-512] = vh; return bytes(img)

if __name__ == '__main__':
    exe, cdhash = macho(Path(sys.argv[1]).read_bytes(), 'y700.init'); out = Path(sys.argv[2])
    out.with_suffix('.hfs').write_bytes(hfs({'bin': {'child': exe}, 'dev': {}, 'sbin': {'launchd': exe}}, 1024, 'Y700RAM')); out.with_suffix('.tc').write_bytes(trust([cdhash]))
    out.with_suffix('.macho').write_bytes(exe); print(out.with_suffix('.hfs'), 'program', len(exe), 'code hash', cdhash.hex())
