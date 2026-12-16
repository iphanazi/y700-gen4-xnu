#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Link the Y700's kernel with software-only Apple kernel extensions from the reference's pinned macOS collection.

The reference's collection.py does the same with its board drivers; this has none of them, so without --native nothing in the result touches the
tablet's hardware beyond what the kernel itself does. Runs in the reference's build container. ENV: none.
mkcollection.py --self-test only runs the self-test of scan_code; every link runs it first as well."""
import argparse, inspect, json, os, struct, subprocess, sys, tempfile, tomllib
from pathlib import Path
def scan_code(image, off, size, old, roots, ends):
    """The checks on code that moves as one block from address OLD: SIZE bytes at OFF in IMAGE, nothing outside them; ROOTS its function starts, ENDS those and
    its sections' limits. Returns the indices of its adrp instructions, the only words that must change. Raises ValueError for anything that might not work
    at the new place."""
    words = [w for w, in struct.iter_unpack('<I', image[off:off + size])]; n = len(words); size = 4 * n
    sext = lambda x, bits: x - (1 << bits) if x >> (bits - 1) else x
    def target(w, pc):                                   # where a pc-relative branch, adr or literal load leads
        if w & 0x7c000000 == 0x14000000: return pc + sext(w & 0x3ffffff, 26) * 4
        if w & 0xff000010 == 0x54000000 or w & 0x7e000000 == 0x34000000 or w & 0x3b000000 == 0x18000000: return pc + sext(w >> 5 & 0x7ffff, 19) * 4
        if w & 0x7e000000 == 0x36000000: return pc + sext(w >> 5 & 0x3fff, 14) * 4
        if w & 0x9f000000 == 0x10000000: return pc + sext((w >> 5 & 0x7ffff) * 4 + (w >> 29 & 3), 21)
    indirect = lambda w: w & 0xfe000000 == 0xd6000000            # br, blr, ret, eret and their arm64e forms (braa, blraa, retaa, ...)
    call = lambda w: w & 0xfc000000 == 0x94000000 or indirect(w) and w >> 21 & 15 in (1, 9)
    jump = lambda w: indirect(w) and w >> 21 & 15 in (0, 8)      # br, braa, brab, braaz, brabz
    branch = lambda w: w & 0x7c000000 == 0x14000000 or w & 0xff000010 == 0x54000000 or w & 0x7c000000 == 0x34000000 or indirect(w)
    # After these nothing runs on: b, a b.cond that always branches, br/ret/eret, brk, hlt, udf.
    final = lambda w: (w & 0xfc000000 == 0x14000000 or w & 0xff00001e == 0x5400000e or indirect(w) and not call(w) or w & 0xffe0001f in (0xd4200000, 0xd4400000)
                       or w >> 16 == 0)
    def written(w):
        # The general registers an instruction may change, implicit ones included; None for one not modelled here, which counts as changing all of them.
        # Too many only refuses more.
        rt, rn, rt2, rs = w & 31, w >> 5 & 31, w >> 10 & 31, w >> 16 & 31
        if w & 0x1c000000 == 0x10000000 or w & 0x0e000000 in (0x0a000000, 0x0e000000): return {rt}   # data processing (immediate, register, SIMD/FP): Rd
        if w & 0x1c000000 == 0x14000000:                 # branches, exceptions, system
            if call(w): return {*range(19), 30}          # the link register, and what a callee may change
            if branch(w) or w & 0xffe0001f in (0xd4200000, 0xd4400000): return set()
            if w & 0xfffff01f == 0xd503201f:             # hints: pacia1716 and the like change x17; paciasp, autibsp, xpaclri and the like x30
                h = w >> 5 & 127; return {17} if h in (8, 10, 12, 14) else {30} if h == 7 or 24 <= h <= 31 else set()
            if w & 0xffc00000 == 0xd5000000: return {rt} if w >> 21 & 1 else set()      # other system instructions: mrs and sysl write, the rest do not
            return None
        if w & 0x0a000000 == 0x08000000:                 # loads and stores
            vector, load = w >> 26 & 1, w >> 22 & 3 != 0
            if w & 0x3f000000 == 0x08000000: return {rt, rt2, rs, rs + 1 & 31}                     # exclusive, compare-and-swap
            if w & 0x3b000000 == 0x18000000: return set() if vector else {rt}                       # literal
            if w & 0x3a000000 == 0x28000000: return ({rt, rt2} if w >> 22 & 1 and not vector else set()) | ({rn} if w >> 23 & 1 else set())   # pair, writeback
            if w & 0x3b000000 == 0x39000000: return {rt} if load and not vector else set()           # unsigned offset
            if w & 0x3b000000 == 0x38000000:
                k = w >> 10 & 3
                if w >> 21 & 1: return (set() if not load or vector else {rt}) if k == 2 else {rt, rn}   # register offset; atomics, ldraa (writeback)
                return ({rt} if load and not vector else set()) | ({rn} if k & 1 else set())        # unscaled, unprivileged, pre/post-indexed
            return None
        return None
    def writes(w, r): return (x := written(w)) is None or r in x
    joins, data = set(roots), set()                      # where control can arrive other than from the word before; literals, which are data
    for i, w in enumerate(words):
        pc = old + 4 * i; t = target(w, pc)
        if t is not None and not old <= t < old + size: raise ValueError(f'branch/adr/ldr-literal leaves segment at {pc:#x}')
        if t is not None and branch(w): joins.add(t)
        if w & 0x3b000000 == 0x18000000:
            data.update(range(t, t + ((4, 8, 4, 0) if not w >> 26 & 1 else (4, 8, 16, 0))[w >> 30], 4))
    # Instructions are what control reaches from a function start, following branches and calls. Cases of a jump table are not reached this way.
    reached = bytearray(n); todo = [(r - old) // 4 for r in roots if old <= r < old + size and not (r - old) % 4]
    while todo:
        i = todo.pop()
        while 0 <= i < n and not reached[i]:
            reached[i] = 1; w = words[i]; t = target(w, old + 4 * i)
            if t is not None and branch(w): todo.append((t - old) // 4)
            if final(w): break
            i += 1
    def define(j, r):                                    # the word that last set register r before word j, when control can only come straight down to j
        for k in range(j - 1, max(j - 9, -1), -1):       # a conditional branch on the way may leave, but nothing else can arrive; a call changes registers
            if old + 4 * (k + 1) in joins or call(words[k]) or final(words[k]): return None, 0
            if writes(words[k], r): return k, words[k]
        return None, 0
    def table(j):
        # A jump table in __TEXT stays behind, so only one kind is safe: entries that count from an adr in this code (adr x10, L; ldrsw/ldrh/ldrb x11, [table, index];
        # add x10, x10, x11 [lsl #2]; br x10). The adr and every case move together, so the distances stay right wherever the table itself is.
        # The adr must be the operand that is not shifted: a shifted one would multiply the move.
        k, add = define(j, words[j] >> 5 & 31)
        if k is None or add & 0xffe00000 != 0x8b000000 or add >> 10 & 63 not in (0, 2) or add >> 5 & 31 == add >> 16 & 31: return False
        _, base = define(k, add >> 5 & 31); _, offset = define(k, add >> 16 & 31)
        return base & 0x9f00001f == 0x10000000 | add >> 5 & 31 and offset & 0xffe00c1f in (x | add >> 16 & 31 for x in (0xb8a00800, 0x78600800, 0x38600800))
    def loaded(j):
        # An arm64e jump to a signed pointer that was just loaded from memory (__auth_stubs, calls through a class table): the pointer is a fixup and moves with its target.
        _, w = define(j, words[j] >> 5 & 31)
        return words[j] >> 11 & 1 and w & 0x3b000000 == 0x39000000 and w >> 22 & 3 == 1 and w >> 30 == 3 and not w >> 26 & 1
    adrps = []
    for i, w in enumerate(words):
        pc = old + 4 * i
        if jump(w) and not table(i) and not loaded(i): raise ValueError(f'jump at {pc:#x} with a table of an unknown kind or a computed address')
        if w & 0x9f000000 != 0x90000000: continue
        # Data can look like an adrp and must not be changed. A real one is reached as code and has its register completed by an add or a load before anything
        # else changes it, control goes elsewhere or the next function begins.
        if not reached[i] or pc in data: raise ValueError(f'the word at {pc:#x} looks like an adrp but is not reached as code: data?')
        r = w & 31
        if r == 31: raise ValueError(f'adrp at {pc:#x} writes register 31, which its user would read as sp')
        for j in range(i + 1, n + 1):
            v = words[j] if j < n else 0
            if j == n or old + 4 * j in ends or branch(v) or final(v): raise ValueError(f'adrp at {pc:#x}: nothing completes it before control leaves')
            if v >> 5 & 31 == r and (v & 0xffc00000 == 0x91000000 or v & 0x3b000000 == 0x39000000): break
            if writes(v, r): raise ValueError(f'adrp at {pc:#x}: its register changes before anything completes it')
        adrps.append(i)
    return adrps

def move_collisions(kc, kernel, image, keep):
    # Called after dropped segments are cleared, before the kernel is copied: reclaimed space cannot erase a moved kext.
    kernels = [(s['va'] - NEW_BASE + kc.base, s['va'] - NEW_BASE + kc.base + s['size']) for s in kernel.segments
               if s['size'] and s['name'] not in ('__LINKEDIT', '__LINKINFO')]
    linkinfo = next(s['va'] for s in kc.macho('com.apple.kernel')['segments'] if s['name'] == '__LINKINFO')
    kernels.append((linkinfo, linkinfo + kernel.segment('__LINKINFO')['size']))
    kept = [(n, s) for n in sorted(keep) for s in kc.macho(n)['segments'] if s['size'] and s['name'] != '__LINKEDIT']
    moves = [(n, s) for n, s in kept if any(s['va'] < hi and lo < s['va'] + s['size'] for lo, hi in kernels)]
    if not moves: return
    used = kernels + [(s['va'], s['va'] + s['size']) for _, s in kept]
    data = bytearray(kc.data); mapping = []
    def patch(fmt, at, *values):
        struct.pack_into(fmt, data, at, *values); struct.pack_into(fmt, image, at, *values)
    for name, seg in moves:
        fail = lambda why: SystemExit(f'{name} {seg["name"]}: {why}')
        if seg['name'] != '__TEXT_EXEC' or seg['size'] != seg['filesize']: raise fail('only file-backed __TEXT_EXEC moves are supported')
        old, size, off = seg['va'], seg['size'], seg['fileoff']; macho = kc.macho(name)
        if size % 4 or any(s['fileoff'] != off + s['va'] - old for s in seg['sections']): raise fail('non-contiguous code sections')
        top = next(s for s in kc.segments if s['name'] == '__TEXT_EXEC')
        if off != old - kc.base or top['fileoff'] != top['va'] - kc.base: raise fail('non-flat collection')
        # Only the part before the kernel's own code is mapped executable for kexts (segPLKTEXTEXECB in arm_vm_init.c), so free room after it is of no use.
        end = kernel.segment('__TEXT_EXEC')['va'] - NEW_BASE + kc.base
        new = top['va'] + ((old - top['va']) & 0xfff)  # Keep low 12 bits: add/ldr page offsets need no change, even on shared pages.
        while new + size <= min(end, top['va'] + top['filesize']):
            at = new - kc.base
            if not any(new < hi and lo < new + size for lo, hi in used) and not any(image[at:at + size]): break
            new += 0x1000
        else: raise fail('no free range before the kernel in top-level __TEXT_EXEC')
        # Unwind tables hold offsets from __TEXT to functions, which would all have to change.
        if any(s['name'] in ('__unwind_info', '__eh_frame') for m in macho['segments'] for s in m['sections']): raise fail('has unwind tables')
        raw = next((raw for cmd, raw in parse_commands(memoryview(data)[macho['header_at']:]) if cmd == LC_FUNCTION_STARTS), None)
        functions = []; value = bits = 0; pc = macho['header_va']
        for byte in data[(at := struct.unpack_from('<II', raw, 8))[0]:at[0] + at[1]] if raw else b'':
            value |= (byte & 127) << bits; bits += 7
            if byte & 128: continue
            if not value: break
            pc += value; functions.append(pc); value = bits = 0
        # Where a run of instructions ends: at the next function, or with its section (__auth_stubs has no function starts).
        ends = {*functions, *(x for s in seg['sections'] for x in (s['va'], s['va'] + s['size']))}
        sections = [s for segment in macho['segments'] for s in segment['sections']]
        moved = {i + 1 for i, sec in enumerate(sections) if sec in seg['sections']}
        symoff, nsyms, _, _ = macho['symtab']; symbols = [struct.unpack_from('<IBBHQ', data, symoff + i * 16) for i in range(nsyms)]
        # Code is entered only at function starts: a symbol can also name data among the code.
        try: adrps = scan_code(image, off, size, old, set(functions), ends)
        except ValueError as e: raise fail(str(e))
        delta = new - old; used.append((new, new + size)); mapping.append((old, old + size, delta))
        code = bytearray(image[off:off + size])
        for i in adrps:
            pc = old + i * 4; word, = struct.unpack_from('<I', code, i * 4); page = kc_reloc.adrp_page(word, pc)
            owners = [s for s in macho['segments'] if s['size'] and s['name'] != '__LINKEDIT' and s['va'] < page + 4096 and page < s['va'] + s['size']]
            if len(owners) != 1: raise fail(f'adrp at {pc:#x} has no unique own segment at {page:#x}')
            imm = ((page + (delta if owners[0]['name'] == '__TEXT_EXEC' else 0)) >> 12) - ((pc + delta) >> 12)
            if not -(1 << 20) <= imm < 1 << 20: raise fail(f'adrp at {pc:#x} out of range')
            struct.pack_into('<I', code, i * 4, word & 0x9f00001f | (imm & 3) << 29 | (imm >> 2 & 0x7ffff) << 5)
        # __TEXT and __DATA stay: fileset/prelink addresses, kmod_info.address and its __TEXT size therefore stay too.
        # Function starts are deltas from __TEXT, then from each other; only the first ULEB changes.
        for cmd, raw in parse_commands(memoryview(data)[macho['header_at']:]):
            if cmd not in (0x19, 2, 0xb, 0x1b, 0x2a, 0x26): raise fail(f'unsupported load command {cmd:#x}')
            if cmd == LC_FUNCTION_STARTS:
                start, length = struct.unpack_from('<II', raw, 8)
                if not length: continue
                value = bits = count = 0
                for byte in data[start:start + length]:
                    value |= (byte & 127) << bits; count += 1; bits += 7
                    if byte < 128: break
                if not value: continue
                if macho['header_va'] + value != old: raise fail('function starts do not begin at __TEXT_EXEC')
                value += delta
                if value <= 0: raise fail('function starts would lie before __TEXT')      # a distance without a sign: it cannot be written
                encoded = bytearray()
                while value: encoded.append((value & 127) | (128 if value > 127 else 0)); value >>= 7
                blob = encoded + data[start + count:start + length].rstrip(b'\0') + b'\0'
                if len(blob) > length: raise fail('function starts outgrew their slot')
                data[start:start + length] = image[start:start + length] = blob.ljust(length, b'\0')
        patch('<Q', seg['command_offset'] + 24, new); patch('<Q', seg['command_offset'] + 40, new - kc.base)
        for sec in seg['sections']:
            patch('<Q', sec['command_offset'] + 32, sec['va'] + delta); patch('<I', sec['command_offset'] + 48, sec['fileoff'] + delta)
        for i, (_, kind, sect, _, value) in enumerate(symbols):
            if not kind & 0xe0 and kind & 0x0e == 0x0e and sect in moved: patch('<Q', symoff + i * 16 + 8, value + delta)
        image[off:off + size] = bytes(size); image[new - kc.base:new - kc.base + size] = code
        print(f'{name}: __TEXT_EXEC {old - kc.base:#x} -> {new - kc.base:#x}, {size:#x} bytes')
    # Keep original chain targets until the builder has classified old-kernel pointers: the destination can occupy old kernel space.
    if any(lo <= site < hi for site, *_ in kc.chained_sites() for lo, hi, _ in mapping): raise SystemExit('chained sites inside moved code are unsupported')
    kc.code_moves = mapping; kc.data = data
    # The moved code was checked above; do not reinterpret its new internal branches as references to Apple's old kernel.
    relocate = kc_reloc.relocate_text
    kc_reloc.relocate_text = lambda words, base, *args: {} if any(base == lo + d for lo, hi, d in mapping) else relocate(words, base, *args)

# What nothing in the kernel would start. tmpfs has no I/O Kit personality: on macOS mount_tmpfs runs kextload, which asks kernelmanagerd. IOMobileGraphicsFamily (and
# with it IOAVFamily) waits for a display driver. A bundle without code of its own gets a personality that matches as soon as BSD is there, like the one in Apple's
# HFS; matching loads the kext it names. Plain IOService is the object made.
START = {'com.apple.filesystems.tmpfs': '1', 'com.apple.iokit.IOMobileGraphicsFamily': '1.0.0'}
def starter(kext):
    name = kext.split('.')[-1]
    return dict(name='Y700Start' + name, bundle='y700.start.' + name, libraries={kext: START[kext]}, personalities={name: dict(CFBundleIdentifier=kext, IOClass='IOService',
                IOProviderClass='IOResources', IOResourceMatch='IOBSD', IOMatchCategory=kext)})
# IOAVFamily and IOMobileGraphicsFamily name Apple's SoC drivers as libraries: AppleARMPlatform (power, clocks, flash, backlight) and three more. They only look up
# optional functions there and check the class of a provider, so the reference has a stand-in with those classes and no hardware. Of its objects we
# take only that one, without the key store and the other services it also holds.
STAND_IN = dict(name='ARMPlatformStandIn', bundle='com.unixnu.driver.ARMPlatformStandIn', start='_native_kext_start', stop='_native_kext_stop', personalities={},
                libraries={f'com.apple.kpi.{x}': '18.0.0' for x in ('iokit', 'libkern', 'bsd')},
                stands_in_for=['com.apple.driver.AppleARMPlatform', 'com.apple.driver.AppleIISController', 'com.apple.driver.AppleAudioClockLibs', 'com.apple.iokit.IOSlowAdaptiveClockingFamily'])
def self_test():
    """scan_code on a few made-up instructions: it must accept the good code and refuse each damaged copy for the reason named."""
    old = 0xfffffff007004000; at = lambda k: old + 4 * k; page = old + 0x9000
    adrp = lambda rd: lambda pc: 0x90000000 | ((page >> 12) - (pc >> 12) & 3) << 29 | ((page >> 12) - (pc >> 12) >> 2 & 0x7ffff) << 5 | rd
    adr = lambda rd, k: lambda pc: 0x10000000 | (at(k) - pc & 3) << 29 | ((at(k) - pc) >> 2 & 0x7ffff) << 5 | rd
    b = lambda k, link=0: lambda pc: 0x14000000 | link << 31 | (at(k) - pc) >> 2 & 0x3ffffff
    add = lambda rd, rn, imm=0: 0x91000000 | imm << 10 | rn << 5 | rd
    add_reg = lambda rd, rn, rm, lsl=0: 0x8b000000 | rm << 16 | lsl << 10 | rn << 5 | rd
    ldr = lambda rt, rn, imm=0: 0xf9400000 | imm // 8 << 10 | rn << 5 | rt
    ldrsw = lambda rt, rn, rm: 0xb8a07800 | rm << 16 | rn << 5 | rt                    # ldrsw rt, [rn, rm, lsl #2]
    mov = lambda rd, rm: 0xaa0003e0 | rm << 16 | rd
    br = lambda rn: 0xd61f0000 | rn << 5
    braa = lambda rn, rm: 0xd71f0800 | rn << 5 | rm
    ret, paciasp, nop = 0xd65f03c0, 0xd503233f, 0xd503201f
    good = [b(2), 0, adrp(8), add(8, 8, 16), ldr(1, 8, 8), b(13, 1),               # 1: padding that is jumped over; 5: a call to the stub at 13
            adrp(9), add(9, 9, 32), adr(10, 12), ldrsw(11, 9, 0), add_reg(10, 10, 11), br(10), ret,   # a jump table that counts from the adr
            adrp(17), add(17, 17, 8), ldr(16, 17), braa(16, 17)]                   # an arm64e stub
    def scan(changes):                                   # before the code: an adr, which must not count for a jump at its start
        words = [w(old + 4 * k) if callable(w) else w for k, w in enumerate({**dict(enumerate(good)), **changes}.values())]
        image = struct.pack(f'<{3 + len(words)}I', nop, nop, adr(10, 12)(old - 4), *words)
        return scan_code(image, 12, 4 * len(words), old, {old}, {old, at(len(words))})
    assert scan({}) == [2, 6, 13], 'scan_code self-test: the good code'
    damages = [('table counted from __TEXT', {8: ldrsw(11, 9, 0), 9: adr(12, 12), 10: add_reg(10, 9, 11)}, 'jump at'),
            ('jump as the first word', {0: br(10)}, 'jump at'),
            ('braa to a computed address', {15: add(16, 17)}, 'jump at'),
            ('data shaped like an adrp', {1: adrp(8)}, 'not reached as code'),
            ('register changed before its use', {3: mov(8, 0)}, 'register changes'),
            ('use after a return', {3: ret}, 'before control leaves'),
            ('table adr shifted', {10: add_reg(10, 11, 10, 2)}, 'jump at'),
            ('paciasp changes x30', {2: adrp(30), 3: paciasp, 4: add(0, 30)}, 'register changes'),
            ('adrp to register 31', {2: adrp(31), 3: add(0, 31)}, 'register 31')]
    for label, changes, why in damages:
        try: scan(changes)
        except ValueError as e:
            if why not in str(e): raise SystemExit(f'scan_code self-test: {label}: refused for another reason: {e}')
        else: raise SystemExit(f'scan_code self-test: {label} passed')
    return len(damages)
if sys.argv[1:] == ['--self-test']: print(f'ok   scan_code self-test: good code and {self_test()} damaged copies'); sys.exit()
self_test()
p = argparse.ArgumentParser(); p.add_argument('--reference', type=Path, required=True); p.add_argument('--build', type=Path, required=True, help="the reference's finished collection output")
p.add_argument('--kernel', type=Path, required=True); p.add_argument('--output', type=Path, required=True); p.add_argument('--keep', nargs='+', required=True)
p.add_argument('--native', nargs='*', type=Path, default=[], help="descriptions of our own drivers; 'objects' names a list of object files, both relative to the description")
a = p.parse_args(); native = a.build / 'driver-inputs/native'; run = lambda *c, **k: subprocess.run([str(x) for x in c], check=True, **k)
with tempfile.TemporaryDirectory(dir=a.output.parent) as t:
    t = Path(t); b = t / 'builder'
    run('git', '-c', 'safe.directory=*', 'clone', '-q', '--no-local', f'file://{a.build}/builder', b)
    for g in ('k27-kc', 'k273-kc'):
        for f in sorted((native / 'patches' / g).glob('*.patch')): run('git', '-C', b, 'apply', f)
    builder = b / 'scripts/kc-build.py'; source = builder.read_text(); hook = "    # 2. Place the kernel's segments."
    if source.count(hook) != 1 or source.count('\nmain()') != 1: raise SystemExit('builder changed: missing unique relocation hook')
    source = source.replace(hook, '    move_collisions(kc, kernel, image, keep)\n\n' + hook)
    target = 'else target + shift, auth, diversity, addr_div, key)'
    if source.count(target) != 1: raise SystemExit('builder changed: missing unique chained-target hook')
    source = source.replace(target, 'else target + shift + next((d for lo, hi, d in getattr(kc, "code_moves", ()) if lo <= target < hi), 0), auth, diversity, addr_div, key)')
    builder.write_text(source.replace('\nmain()', '\n' + inspect.getsource(scan_code) + '\n' + inspect.getsource(move_collisions) + '\nmain()'))
    (b / 'configs/kc-keep.txt').write_text('\n'.join(a.keep) + '\n')
    norm = t / 'base.bin'; run('python3', native / 'tooling/k27/normalize-bluetooth-codeless.py', a.build / 'driver-inputs/desktop_collection.bin', norm)
    seg = tomllib.loads((a.reference / 'pins/kernel-build.lock.toml').read_text())['mac17j_segments']
    layout = t / 'segments.json'; layout.write_text(json.dumps(dict(DATA_CONST_START=seg['__DATA_CONST'], DATA_START=seg['__KLDDATA'])))
    specs = [starter(k) for k in START if k in a.keep]
    if {'com.apple.iokit.IOAVFamily', 'com.apple.iokit.IOMobileGraphicsFamily'} & set(a.keep):
        specs.append(dict(STAND_IN, objects=[a.build / 'native-kexts/ARMPlatformStandIn' / f for f in ('ARMPlatformStandIn.o', 'NativeKextGlue.o')]))
    for f in a.native:
        spec = json.loads(f.read_text()); objects = f.parent / spec['objects']; spec['objects'] = [objects.parent / o for o in json.loads(objects.read_text())]; specs.append(spec)
    more = []
    for i, spec in enumerate(specs):
        if 'objects' in spec: at = t / f'objects{i}.json'; at.write_text(json.dumps([str(o) for o in spec['objects']])); spec = dict(spec, objects=str(at))
        more.append(t / f'native{i}.json'); more[-1].write_text(json.dumps(spec))
    out = t / 'kc.bin'; log = a.output.with_suffix('.log')
    with log.open('w') as f:
        r = subprocess.run(['python3', b / 'k27/kc-build273-piano.py', norm, a.kernel, out, '--keep', *a.keep, *(['--native', *more] if more else [])], stdout=f, stderr=subprocess.STDOUT,
                           env=dict(os.environ, KC_NATIVE_PLACEMENT='best-fit', KC_SEGADDRS_JSON=str(layout)))
    text = log.read_text()
    if r.returncode: raise SystemExit(text[-3000:])
    bad = [l for l in text.splitlines() if 'problem slots' in l and not l.endswith(': 0 problem slots')]
    if bad: raise SystemExit('\n'.join(bad))
    small = t / 'small.bin'; run('python3', native / 'tooling/k273/compact-kc-linkedit.py', out, small); small.replace(a.output)
print([l for l in text.splitlines() if l.startswith('keeping')][0][:3000]); print(a.output, a.output.stat().st_size)
