#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""collection.py [--self-test] KC [LIST]: check a finished collection independently of the linker.
LIST defaults to data/collection.txt; '-' prints the list. Self-test also rejects damaged copies in memory."""
import bisect, hashlib, plistlib, struct, sys
from pathlib import Path

# Pinned mac17j constants inside __text masquerade as instructions. Hash only the ordered (offset, word) exceptions,
# not entire functions or kexts: a changed/new escaping instruction, even in one of these kexts, must fail.
CONSTANTS = {
    'com.apple.kec.Libm': '13fa422a3adea726a8b13f995d7c6000ed51372189d8549a92ffb4971fa0e059',
    'com.apple.AppleFSCompression.AppleFSCompressionTypeZlib': 'c26f96576975fa2c8f4aa35297378a862d66e7e19679eee733829d70e368d11c',
    'com.apple.kec.Compression': '52cc01eac3d5e06cf95987c3c619d52d6f9ab5d51148fccc146ec9d0129e030c',
    'com.apple.driver.DiskImages.UDIFDiskImage': '47dde8a66d85f8d25c46ef1d5c6c6822eb382db47ce5fe68e0dcb769856ceb6f',
    'com.apple.kec.corecrypto': 'bd411fc7f03ed3a1d8dda1460d59b03177d91a118100b16c7cf7f77e15240ccd',
}
def reference(w, pc):
    signed = lambda x, n: (x ^ (1 << (n - 1))) - (1 << (n - 1))
    if w & 0x1f000000 == 0x10000000:
        d = signed((w >> 5 & 0x7ffff) * 4 + (w >> 29 & 3), 21)
        return ((pc & ~4095) + d * 4096, 4096) if w >> 31 else (pc + d, 1)
    if w & 0x7c000000 == 0x14000000: return pc + signed(w & 0x3ffffff, 26) * 4, 1
    if w & 0xff000010 == 0x54000000 or w & 0x7e000000 == 0x34000000 or w & 0x3b000000 == 0x18000000:
        return pc + signed(w >> 5 & 0x7ffff, 19) * 4, 1
    if w & 0x7e000000 == 0x36000000: return pc + signed(w >> 5 & 0x3fff, 14) * 4, 1

def check(b, want):
    u = lambda fmt, at: struct.unpack_from('<' + fmt, b, at)
    def string(at, end):
        zero = b.find(b'\0', at, end); return bytes(b[at:end if zero < 0 else zero]).decode()
    def commands(off):
        assert u('I', off)[0] == 0xfeedfacf, f'bad Mach-O at {off:#x}'
        n, size = u('II', off + 16); p = off + 32
        for _ in range(n):
            c, l = u('II', p); assert l >= 8 and p + l <= off + 32 + size <= len(b), 'bad load command'
            yield c, p, l; p += l
        assert p == off + 32 + size, 'load command size'
    def segments(off):
        return [(string(p + 8, p + 24), *u('4Q', p + 24), p) for c, p, _ in commands(off) if c == 0x19]
    top = segments(0); base = next(a for s, a, *_ in top if s == '__TEXT'); entries = {}
    for c, p, l in commands(0):
        if c == 0x80000035:
            va, off, s = u('2QI', p + 8); name = string(p + s, p + l)
            assert name not in entries, f'duplicate entry {name}'
            entries[name] = (va, off)
    info = next(bytes(b[f:f+n]).split(b'\0')[0] for s, _, _, f, n, _ in top if s == '__PRELINK_INFO')
    pl = {e['CFBundleIdentifier']: e for e in plistlib.loads(info)['_PrelinkInfoDictionary']}
    have = sorted(f'{k} {pl.get(k, {}).get("CFBundleVersion", "-")}{"" if k in entries else " (no code)"}' for k in set(entries) | set(pl))
    if want is not None: assert have == sorted(want), f'list differs: extra {sorted(set(have)-set(want))}; missing {sorted(set(want)-set(have))}'
    parts = {k: segments(off) for k, (_, off) in entries.items()}
    spans = sorted((a, a+n, k + ' ' + s, p) for k, ss in parts.items() for s, a, n, _, _, p in ss if n and s != '__LINKEDIT')
    # __LINKEDIT is deliberately shared by all entries; every other nonempty segment must be disjoint.
    shared = {(a, n, f, z) for ss in parts.values() for s, a, n, f, z, _ in ss if s == '__LINKEDIT'}
    assert len(shared) == 1, 'entries disagree on shared __LINKEDIT'
    a, n, _, _ = next(iter(shared)); owned = sorted(spans + [(a, a+n, 'shared __LINKEDIT', 0)])
    for group in (owned, sorted((a, a+n, s, p) for s, a, n, _, _, p in top if n)):
        for x, y in zip(group, group[1:]): assert x[1] <= y[0], f'overlap: {x[2]} and {y[2]}'
    purpose = dict(__TEXT='__PRELINK_TEXT', __KLD='__TEXT_EXEC', __LASTDATA_CONST='__DATA_CONST',
                   __KLDDATA='__DATA', __BOOTDATA='__DATA', __LINKINFO='__LINKEDIT')
    damage = {'overlap': (spans[1][3] + 24, 'Q', spans[0][0])}
    for k, ss in [('', top), *parts.items()]:
        for s, a, n, f, z, p in ss:
            if not n: continue
            assert a - base == f and z <= n and f + z <= len(b), f'{k} {s}: segment file extent'
            if k:
                assert any(t == purpose.get(s, s) and v <= a and a+n <= v+m and o <= f and f+z <= o+h
                           for t, v, m, o, h, _ in top), f'{k} {s}: wrong top-level container'
            for i in range(u('I', p + 64)[0]):
                q = p + 72 + 80*i; va, size, off = u('2QI', q + 32); flags = u('I', q + 64)[0] & 255
                assert string(q + 16, q + 32) == s and a <= va <= va+size <= a+n, f'{k} {s}: section address'
                assert (off == 0 if flags in (1, 0xc, 0x12) else off == f+va-a and off+size <= f+z), f'{k} {s}: section file offset'
    # The kernel maps kexts only on one side of its own segments (arm_vm_init.c, "fileset has kext"): code before it, data after its markers.
    own_kernel = {s: (a, a+n) for s, a, n, *_ in parts['com.apple.kernel']}
    for k, ss in parts.items():
        for s, a, n, *_ in ss if k != 'com.apple.kernel' else ():
            side = a+n <= own_kernel['__TEXT_EXEC'][0] if s == '__TEXT_EXEC' else a >= own_kernel['__LASTDATA_CONST'][1] if s == '__DATA_CONST' else a >= own_kernel['__PRELINK_DATA'][0] if s == '__DATA' else True
            assert side or not n, f'{k} {s}: where the kernel maps no kexts'
    def symbols(k, where=None, name=b'', whole=False):    # addresses of the defined symbols of one entry, of those in a segment, of those whose name starts so (or is that)
        lo, hi = next(((a, a+n) for s, a, n, *_ in parts[k] if s == where), (0, 1 << 64))
        for sy, n, st, length in [u('4I', p+8) for c, p, _ in commands(entries[k][1]) if c == 2]:
            for i in range(n):
                idx, kind, _, _, x = u('IBBHQ', sy+16*i)
                if not kind & 0xe0 and kind & 14 == 14 and lo <= x < hi and b[st+idx:st+idx+len(name)+whole] == name + b'\0'[:whole]: yield x
    functions = set()                                     # everybody's, for our own drivers
    if any(not k.startswith('com.apple.') for k in entries): functions = {x for k in entries for x in symbols(k, '__TEXT_EXEC', b'_')}   # C and C++ names, not bare labels of tables
    known = set()                                         # where code of a kext may be entered: its symbols and function starts
    for k, (va, off) in entries.items():
        ss = parts[k]; text = next(s for s in ss if s[0] == '__TEXT')
        assert (va, off) == (text[1], text[3]), f'{k}: fileset address'
        if k == 'com.apple.kernel': continue
        known.update(symbols(k)); e = pl[k]; mask = (1 << 64) - 1; km = e['_PrelinkKmodInfo'] & mask
        assert all(e[key] & mask == va for key in ('_PrelinkExecutableLoadAddr', '_PrelinkExecutableSourceAddr')), f'{k}: prelink address'
        assert any(s == '__DATA' and a <= km and km+196 <= a+z for s, a, _, _, z, _ in ss), f'{k}: prelink kmod_info'
        assert u('2Q', km-base+156) == (va, text[2]), f'{k}: kmod_info address/size'
        damage.setdefault('kmod_info', (km-base+156, 'Q', va+4096))
        code = next(s for s in ss if s[0] == '__TEXT_EXEC'); _, addr, size, f, z, _ = code
        own = [(a, a+n) for s, a, n, *_ in ss if n and s != '__LINKEDIT']; exceptions = bytearray()
        for i, (w,) in enumerate(struct.iter_unpack('<I', memoryview(b)[f:f+z])):
            ref = reference(w, addr+4*i)
            # ADRP names a page, not a byte: adjacent kexts share pages, so require intersection with an own segment.
            if ref and not any(a < ref[0]+ref[1] and ref[0] < end for a, end in own):
                # Our own drivers (mkcollection.py --native) are linked at their final place and call the kernel and other kexts directly: the start of a function only.
                if not k.startswith('com.apple.') and w >> 26 in (5, 37) and ref[0] in functions: continue
                exceptions.extend(struct.pack('<II', 4*i, w))
            if w & 0x9f000000 == 0x90000000:
                damage.setdefault('instruction', (f+4*i, 'I', w & 0x9f00001f | 0x40000 << 5))  # ADRP far backwards
        assert (not exceptions and k not in CONSTANTS) or hashlib.sha256(exceptions).hexdigest() == CONSTANTS.get(k), f'{k}: instruction leaves own segments'
        sections = [(u('Q', s[5]+72+80*i+32)[0], u('Q', s[5]+72+80*i+40)[0]) for s in ss for i in range(u('I', s[5]+64)[0])]
        for c, p, _ in commands(off):
            if c == 2:
                sy, count, st, length = u('4I', p+8)
                for i in range(count):
                    idx, kind, sect, _, value = u('IBBHQ', sy+16*i)
                    if not kind & 0xe0 and kind & 14 == 14:
                        assert 0 < sect <= len(sections), f'{k}: symbol section'
                        a, n = sections[sect-1]; assert a <= value <= a+n, f'{k}: symbol value {value:#x}'
                    if string(st+idx, st+length) == '_kmod_info': assert value == km, f'{k}: kmod_info symbol'
            if c == 0x26:
                start, length = u('2I', p+8); value = bits = 0; pc = va
                for byte in b[start:start+length]:
                    value |= (byte & 127) << bits; bits += 7
                    if byte & 128: continue
                    if not value: break
                    pc += value; assert addr <= pc < addr+size, f'{k}: function start {pc:#x}'
                    known.add(pc)
                    value = bits = 0
    # Standard collection has no orphan targets; enforce ownership without a padding/dropped-kext exception.
    lows = [s[0] for s in owned]
    inside = lambda va, n=1: (j := bisect.bisect_right(lows, va)-1) >= 0 and va+n <= owned[j][1]
    # A kext reaches the kernel only at symbols: a pointer left behind when its kext moved would point between them.
    exact = set(symbols('com.apple.kernel')); slots = {}; far = None
    within = lambda va: owned[bisect.bisect_right(lows, va)-1][2].split()      # entry and segment of an address that is inside
    # The kernel's functions that never return: a call to one can end a function of ours.
    noreturn = {x for name in (b'___stack_chk_fail', b'_panic') for x in symbols('com.apple.kernel', name=name, whole=True)}
    called = lambda va: (v := u('I', va-base-4)[0]) >> 26 == 0x25 or v & 0xfe000000 == 0xd6000000 and v >> 21 & 15 in (1, 9)   # after bl, blr, blraa, ...
    def enter(va):                                        # may a pointer to a kext's code lead here?
        w, before = u('I', va-base)[0], u('I', va-base-4)[0]
        if va in known or w & 0xffffff3f == 0xd503241f or w == 0xd503237f: return True      # bti and pacibsp: places made to be jumped to; Zlib's decoder has many
        if within(va)[0].startswith('com.apple.'): return False
        # Our own drivers come without symbols and function starts: after the end of something, be it ret, b, br or brk, or a call that cannot return. After any
        # other call comes the rest of its caller, so that is no start.
        if before >> 26 == 0x25: return reference(before, va-4)[0] in noreturn
        return before >> 26 == 5 or before & 0xfe000000 == 0xd6000000 and not called(va) or before & 0xffe0001f == 0xd4200000
    def continuation(k, found={}):                        # in our driver k, the first place after an ordinary call that is no start: for the self-test
        if k not in found:
            _, a, n, f, z, _ = next(s for s in parts[k] if s[0] == '__TEXT_EXEC')
            found[k] = next((va for va in range(a+4, a+z, 4) if called(va) and not enter(va)), None)
        return found[k]
    negative = lambda w: w >> 20 == (1 << 44) - 1; inner = set()                    # inner: slots of class tables, for the self-test
    for k, ss in parts.items():                           # every slot of these tables holds an address, so each must be in a chain
        if k == 'com.apple.kernel': continue
        km = pl[k]['_PrelinkKmodInfo'] & (1 << 64) - 1; slots[km+180] = 'kmod_info function'      # start, and stop if there is one
        if u('Q', km-base+188)[0]: slots[km+188] = 'kmod_info function'
        tables = set(symbols(k, name=b'__ZTV')); after = sorted(set(symbols(k)))
        # Tables of C++ classes, from their symbol to the next. Before the first function come offsets (to virtual bases, to the start) and an empty word
        # for the class information; the table for a second base starts with small negative offsets and such an empty word. Kexts are built with
        # -fapple-kext, so one empty word ends the table; behind it, up to the next symbol, can come other things (strings, plain C function pointers).
        # An empty word with more of the table behind it, a slot signed like a class table's (key IA, address diversity) or another base's offset, is a hole.
        for s, lo, n, *_ in ss if tables else ():
            for x in (x for x in tables if lo <= x < lo+n):
                end = min([lo+n, *after[(i := bisect.bisect_right(after, x)):i+1]]); started = offsets = False
                for y in range(x+16, end-7, 8):
                    w = u('Q', y-base)[0]
                    if negative(w): offsets = True
                    elif w: slots[y] = 'class table'; inner.add(y); started, offsets = True, False
                    elif offsets: offsets = False                      # the class information of another base's table
                    elif started:                                      # judged by the first word after all the empty ones
                        z = next((z for z in range(y+8, end-7, 8) if u('Q', z-base)[0]), end); w = u('Q', z-base)[0] if z < end else 0
                        assert not negative(w) and not (w >> 63 and not w >> 49 & 3 and w >> 48 & 1), \
                            f'{k}: class table with {"an empty slot" if z == y+8 else "empty slots"} at {y:#x}'
                        break
        for *_, p in ss:
            for q in range(p+72, p+72+80*u('I', p+64)[0], 80):
                if string(q, q+16) in ('__got', '__auth_got', '__auth_ptr', '__mod_init_func', '__mod_term_func'):
                    a, n = u('2Q', q+32); slots.update(dict.fromkeys(range(a, a+n, 8), 'initializer' if b[q+2:q+6] == b'mod_' else 'address table'))
    fix, length = next(u('2I', p+8) for c, p, _ in commands(0) if c == 0x80000034)
    starts = fix + u('I', fix+4)[0]; count = u('I', starts)[0]; assert count == len(top), 'chain segment count'
    for index, (rel,) in enumerate(struct.iter_unpack('<I', b[starts+4:starts+4+4*count])):
        if not rel: continue
        q = starts+rel; size, page, fmt, offset, _, pages = u('IHHQIH', q)
        assert fmt == 8 and offset == top[index][3] and q+size <= fix+length, 'chain header'
        for j in range(pages):
            first = u('H', q+22+2*j)[0]
            if first == 0xffff: continue
            assert first < page, 'unsupported multi-start chain'
            site = offset+j*page+first; last = None
            if base+site in slots: damage.setdefault('not in a chain', (q+22+2*j, 'H', 0xffff))
            while True:
                assert site < offset+(j+1)*page and site+8 <= offset+top[index][4] and inside(base+site, 8), f'chain site {site:#x}'
                word = u('Q', site)[0]; target = base+(word & 0x3fffffff)
                assert not word >> 30 & 3 and inside(target) and 0 <= target-base < len(b), f'chain target {target:#x} at {site:#x}'
                kind = slots.pop(base+site, None); user = within(base+site)[0]; owner, seg = within(target); step = (word >> 51 & 0xfff)*4
                if user != 'com.apple.kernel':
                    code = seg == '__TEXT_EXEC'; signed = word >> 63 and word >> 49 & 3       # keys 0 and 1 sign instructions, 2 and 3 data
                    if word >> 63:
                        assert (signed < 2) == code, f'signed pointer of the wrong kind at {site:#x} to {owner} {seg}'
                        damage.setdefault('signed pointer', (site, 'Q', word ^ 2 << 49))
                    if owner == 'com.apple.kernel':
                        assert target in exact, f'stale pointer {target:#x} at {site:#x}'
                        if target+4 not in exact: damage.setdefault('stale pointer', (site, 'Q', word+4))
                        if code: far = word & 0x3fffffff
                    elif code:
                        assert target % 4 == 0 and enter(target), f'pointer into the middle of code{" (after a call)" if called(target) else ""}, {target:#x} of {owner}, at {site:#x}'
                        if not enter(target+4): damage.setdefault('into the middle of code', (site, 'Q', word+4))
                        if not owner.startswith('com.apple.') and 'after a call' not in damage and (c := continuation(owner)):
                            damage['after a call'] = (site, 'Q', word & ~0x3fffffff | c-base)
                    if kind in ('kmod_info function', 'initializer'):
                        assert code and owner == user, f'{user}: {kind} is elsewhere, {target:#x}'
                        if far: damage.setdefault(f'{kind} is elsewhere', (site, 'Q', word & ~0x3fffffff | far))
                    assert code or kind != 'class table', f'{user}: class table holds {target:#x}, no code'
                    # A fixup left out of its chain: the one before it skips it. For a class table also emptied, while the table goes on.
                    if kind and last and (w := u('Q', last)[0]) and (d := site+step-last if step else 0) >> 2 < 4096:
                        damage.setdefault(f'{kind} not in a chain', (last, 'Q', w & ~(0xfff << 51) | d >> 2 << 51))
                        if kind == 'class table' and {base+site-8, base+site+8} <= inner:      # an empty first slot would look like an offset
                            damage.setdefault('empty slot', [(last, 'Q', w & ~(0xfff << 51) | d >> 2 << 51), (site, 'Q', 0)])
                            # Two in a row: the second's link goes to the one before them as well.
                            if step == 8 and base+site+16 in inner and (n := u('Q', site+8)[0] >> 51 & 0xfff) and (e := site+8+4*n-last) >> 2 < 4096:
                                damage.setdefault('empty slots', [(last, 'Q', w & ~(0xfff << 51) | e >> 2 << 51), (site, 'Q', 0), (site+8, 'Q', 0)])
                damage.setdefault('chain target', (site, 'Q', word & ~0x3fffffff | 0x3fffffff)); last = site
                if not step: break
                site += step
    assert not slots, '; '.join(f'{kind} not in a chain, {list(slots.values()).count(kind)} of them' for kind in sorted(set(slots.values())))
    return have, len(spans), damage, any(not k.startswith('com.apple.') and s == '__TEXT_EXEC' and z for k, ss in parts.items() for s, _, _, _, z, _ in ss)

args = sys.argv[1:]; self_test = args[:1] == ['--self-test']
if self_test: args.pop(0)
if not 1 <= len(args) <= 2: sys.exit(__doc__)
listing = args[1] if len(args) == 2 else Path(__file__).parent.parent / 'data/collection.txt'
want = None if listing == '-' else Path(listing).read_text().splitlines(); b = Path(args[0]).read_bytes()
try:
    have, count, damage, natives = check(b, want)
    if self_test:
        # 'after a call' needs a driver of ours with code
        assert len(damage) == 16 + natives, f'self-test found no place for some damage, only for {sorted(damage)}'
        for label, writes in damage.items():
            broken = bytearray(b)
            for at, fmt, value in writes if isinstance(writes, list) else [writes]: struct.pack_into('<'+fmt, broken, at, value)
            try: check(broken, want)
            except AssertionError as e:
                assert label in str(e), f'{label} failed for an unexpected reason: {e}'
            else: raise AssertionError(f'self-test missed {label}')
        print('ok   self-test rejected: ' + ', '.join(damage))
    print('\n'.join(have) if listing == '-' else f'ok   {len(have)} listed parts, {count} segments; layout, references and metadata checked')
except (AssertionError, ValueError, KeyError, StopIteration, struct.error) as e:
    sys.exit(f'FAIL {e}')
