#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compiles NativeGopDisplay and NativeSoftGpu into /w/out/drivers with the reference's own compile step. tools/build-drivers.sh runs it in the
reference's build container and sets up the folders. The reference builds NativeGopDisplay in one step with its backlight and display controller drivers
(backlight() in its drivers.py), so that step is not used: only the two compile_driver() calls below."""
import hashlib, shutil, struct, subprocess, sys, tomllib
from pathlib import Path
sys.path.insert(0, '/project/tools/build-support'); import drivers as ref
OUT, HERE = Path('/w/out/drivers'), Path('/w/drivers')
for name, o in tomllib.loads((HERE / 'ORIGIN.toml').read_text()).items():
    if hashlib.sha256(Path(o['file']).read_bytes()).hexdigest() != o['sha256']: sys.exit(f'{name}: {o["file"]} is not the version in drivers/ORIGIN.toml')
ref.INCLUDE.mkdir(parents=True); shutil.copy('/y/out/m0-erhai-2/native-kexts/include/IOMobileFramebufferABI.h', ref.INCLUDE)   # made by the reference from the same collection we link with
src = Path('/build/display'); shutil.copytree('/project/drivers/soc/display', src)      # the sources include each other by relative paths
subprocess.run(['patch', '-p1', '--fuzz=0', '--no-backup-if-mismatch', '-i', HERE / 'NativeGopDisplay.patch'], cwd=src, check=True)
# a header of the display controller's that the driver includes for its mode table; without PianoDpu nothing uses the values
subprocess.run([sys.executable, '/project/drivers/soc/display/dpu/board-header.py', '/project/boards/erhai/board.toml', ref.INCLUDE / 'ErhaiDpuBoard.h'], check=True)
ref.compile_driver('NativeGopDisplay', [src / 'NativeGopDisplay/NativeGopDisplay.cpp'], [ref.INCLUDE, src, '/project/userland/gop-shot'], ['NATIVE_GOP_IOMFB_ABI=2'], destination=OUT)
ref.compile_driver('NativeSoftGpu', [ref.PACKAGE / 'NativeSoftGpu/NativeSoftGpu.cpp'], [ref.INCLUDE], destination=OUT)
# Proof in the object code that neither driver looks for another driver or device, calls the firmware or the hypervisor, or uses a register helper. All of these are
# static functions or plain C: a class table, which names every function its class inherits, never holds them, so a name here is a real use.
FORBIDDEN = ('serviceMatching', 'nameMatching', 'resourceMatching', 'propertyMatching', 'registryEntryIDMatching', 'MatchingService', 'MatchingNotification', 'installNotification', 'waitForService',
             'getServiceRoot', 'getRegistryRoot', 'fromPath', 'IORegistryIterator', 'IODeviceMemory', 'withAddressRange', 'IOMappedRead', 'IOMappedWrite', 'ml_', 'pmap_', 'smc', 'hvc')
# The one exception: NativeGopDisplay asks whether the device tree has a virtio-gpu, and then stays away. It only looks whether the node is there.
path = 'IORegistryEntry::fromPath("/arm-io/virtio-gpu", gIODTPlane)'; text = (src / 'NativeGopDisplay/NativeGopDisplay.cpp').read_text()
if text.count(path) != 1 or text.count('fromPath') != 1: sys.exit('NativeGopDisplay looks up another path in the registry')
# The other exception (G7/G8): the GPU fence rule finds Y700A830's service by class, the only class it may look up, and asks it only
# callPlatformFunction (fGpuFenceSymbol and the rest). One serviceMatching in the source, with that name.
LOOKUP = 'IOService::serviceMatching("Y700A830")'
if text.count('serviceMatching(') != 1 or text.count(LOOKUP) != 1: sys.exit('NativeGopDisplay looks up another class than Y700A830')
# It also asks that service the reference's other display calls (fence timeout, deadline boost, display hold); Y700A830 answers
# native-adreno-fences and native-adreno-display-hold (drivers/Y700A830/Y700A830.cpp, desk7h); the rest get IOService's kIOReturnUnsupported.
if 'OSSymbol::withCStringNoCopy("native-adreno-fences")' not in text: sys.exit('NativeGopDisplay has no native-adreno-fences call')
GPU_LOOKUP = ('__ZN9IOService15serviceMatchingEPKcP12OSDictionary', '__ZN9IOService19copyMatchingServiceEP12OSDictionary')
def written(w):
    """The general registers an AArch64 instruction may change, implicit ones included; None for one not modelled here, which counts as changing all of them."""
    rt, rn, rt2, rs = w & 31, w >> 5 & 31, w >> 10 & 31, w >> 16 & 31
    if w & 0x1c000000 == 0x10000000 or w & 0x0e000000 in (0x0a000000, 0x0e000000): return {rt}       # data processing (immediate, register, SIMD/FP): Rd
    if w & 0x1c000000 == 0x14000000:                     # branches, exceptions, system
        if w >> 26 == 0x25 or w & 0xfe000000 == 0xd6000000 and w >> 21 & 15 in (1, 9): return {*range(19), 30}   # calls: the link register and what a callee may change
        if w & 0x7c000000 in (0x14000000, 0x34000000) or w & 0xff000010 == 0x54000000 or w & 0xfe000000 == 0xd6000000: return set()
        if w & 0xfffff01f == 0xd503201f:                 # hints: pacia1716 and the like change x17; paciasp, autibsp, xpaclri and the like x30
            h = w >> 5 & 127; return {17} if h in (8, 10, 12, 14) else {30} if h == 7 or 24 <= h <= 31 else set()
        if w & 0xffc00000 == 0xd5000000: return {rt} if w >> 21 & 1 else set()          # other system instructions: mrs and sysl write, the rest do not
        return None
    if w & 0x0a000000 == 0x08000000:                     # loads and stores
        vector, load = w >> 26 & 1, w >> 22 & 3 != 0
        if w & 0x3f000000 == 0x08000000: return {rt, rt2, rs, rs + 1 & 31}                         # exclusive, compare-and-swap
        if w & 0x3b000000 == 0x18000000: return set() if vector else {rt}                           # literal
        if w & 0x3a000000 == 0x28000000: return ({rt, rt2} if w >> 22 & 1 and not vector else set()) | ({rn} if w >> 23 & 1 else set())   # pair, writeback
        if w & 0x3b000000 == 0x39000000: return {rt} if load and not vector else set()               # unsigned offset
        if w & 0x3b000000 == 0x38000000:
            k = w >> 10 & 3
            if w >> 21 & 1: return (set() if not load or vector else {rt}) if k == 2 else {rt, rn}  # register offset; atomics, ldraa (writeback)
            return ({rt} if load and not vector else set()) | ({rn} if k & 1 else set())            # unscaled, unprivileged, pre/post-indexed
    return None
def macho(o):
    """Sections (name, address, size, file offset, relocation offset, count, header offset), symbols (name, value, defined), relocations (file offset, section,
    address, type, symbol, addend) of an object file. Raises ValueError for what it cannot read."""
    def u(fmt, at):
        if not 0 <= at <= len(o) - struct.calcsize('<' + fmt): raise ValueError(f'object file too short for {fmt} at {at:#x}')
        return struct.unpack_from('<' + fmt, o, at)
    def cstring(at):
        if (end := o.find(b'\0', at)) < 0 or at < 0: raise ValueError(f'no string at {at:#x}')
        return o[at:end].decode()
    if u('I', 0)[0] != 0xfeedfacf: raise ValueError('not a 64-bit Mach-O object')
    sections, symbols, relocs, p = [], [], [], 32
    for _ in range(u('I', 16)[0]):
        cmd, size = u('II', p)
        if cmd == 0x19: sections += [(o[q:q+16].rstrip(b'\0').decode(), *u('2QI', q + 32), *u('2I', q + 56), q) for q in range(p + 72, p + 72 + 80 * u('I', p + 64)[0], 80)]
        if cmd == 2:
            symoff, n, stroff, _ = u('4I', p + 8)
            symbols = [(cstring(stroff + x), value, kind & 0xee == 0x0e) for x, kind, _, _, value in (u('IBBHQ', symoff + 16 * i) for i in range(n))]
        p += size
    for name, addr, size, off, reloff, nreloc, _ in sections:
        addend = 0
        for r in range(reloff, reloff + 8 * nreloc, 8):
            at, info = u('iI', r); kind = info >> 28
            if kind == 10: addend = (info & 0xffffff ^ 0x800000) - 0x800000; continue          # ARM64_RELOC_ADDEND: for the relocation after it
            if info >> 27 & 1 and (info & 0xffffff) >= len(symbols): raise ValueError(f'relocation at {r:#x} names symbol {info & 0xffffff}, which is not there')
            relocs.append((r, name, addr + at, kind, symbols[info & 0xffffff][0] if info >> 27 & 1 else None, addend)); addend = 0
    return sections, symbols, relocs
def lookups(o):
    """The source can hide a call in a header or a macro, so count in the object file: every relocation that names fromPath must be a call. Before each, in
    the words since the last branch, the last to change x0 must be add x0, x0 and before it adrp x0, a pair naming one string; the last to change x1 a load
    from the pointer that gIODTPlane's GOT entry gives. Returns the paths; raises ValueError for anything else."""
    sections, symbols, relocs = macho(o)
    if len(text := [s for s in sections if s[0] == '__text']) != 1: raise ValueError('no single __text section')
    _, taddr, tsize, toff, *_ = text[0]
    def word(va):
        if not taddr <= va < taddr + tsize: raise ValueError(f'{va:#x} is outside __text')
        return struct.unpack_from('<I', o, toff + va - taddr)[0]
    refs = {va: (kind, symbol, addend) for _, name, va, kind, symbol, addend in relocs if name == '__text'}
    def string(name, addend):
        if len(values := [v for n, v, defined in symbols if n == name and defined]) != 1: raise ValueError(f'the path symbol {name} is not defined once')
        va = values[0] + addend
        if not (within := [s for s in sections if s[1] <= va < s[1] + s[2] and s[3]]): raise ValueError(f'the path at {va:#x} is in no section of the file')
        _, addr, size, off, *_ = within[0]
        if (end := o.find(b'\0', off + va - addr, off + size)) < 0: raise ValueError(f'the path at {va:#x} has no end')
        return o[off + va - addr:end].decode(errors='replace')
    found = []
    for _, name, call, kind, symbol, _ in relocs:
        if not symbol or 'fromPath' not in symbol: continue
        if name != '__text' or kind != 2: raise ValueError(f'fromPath is referred to other than by a call, in {name}')
        before = []                                        # the words since the last branch (at most 15), nearest first
        for va in range(call - 4, max(call - 64, taddr) - 4, -4):
            if (w := word(va)) >> 26 in (5, 0x25) or w & 0x7c000000 == 0x34000000 or w & 0xff000010 == 0x54000000 or w & 0xfe000000 == 0xd6000000: break
            before.append(va)
        def setter(i, r, what):                            # the nearest word from before[i] on that may change register r
            for j in range(i, len(before)):
                if (x := written(word(before[j]))) is None or r in x: return j, word(before[j]), refs.get(before[j], (None, None, 0))
            raise ValueError(f'nothing sets {what} for the call at {call:#x}')
        i, w, low = setter(0, 0, 'x0')
        if w & 0xffc003ff != 0x91000000 or low[0] != 4: raise ValueError(f'x0 of the call at {call:#x} is last changed by {w:#010x}, not add x0, x0 of a string')
        i, w, high = setter(i + 1, 0, 'x0')
        if w & 0x9f00001f != 0x90000000 or high != (3, *low[1:]): raise ValueError(f'x0 of the call at {call:#x}: no adrp x0 of the same string before its add')
        i, w, _ = setter(0, 1, 'x1')
        if w & 0xfffffc1f != 0xf9400001: raise ValueError(f'x1 of the call at {call:#x} is last changed by {w:#010x}, not ldr x1, [xN]')
        i, w, ref = setter(i + 1, w >> 5 & 31, 'the plane pointer')
        if w & 0xffc00000 != 0xf9400000 or w & 31 != w >> 5 & 31 or ref != (6, '_gIODTPlane', 0): raise ValueError(f'x1 of the call at {call:#x} is not gIODTPlane')
        i, w, ref = setter(i + 1, w & 31, 'the plane GOT page')
        if w & 0x9f000000 != 0x90000000 or ref != (5, '_gIODTPlane', 0): raise ValueError(f'x1 of the call at {call:#x} is not gIODTPlane')
        found.append(string(low[1], low[2]))
    return found
def check_lookups(o):
    if (found := lookups(o)) != ['/arm-io/virtio-gpu']: raise ValueError(f'IORegistryEntry::fromPath(path, gIODTPlane) calls: {found}')
gop = (OUT / 'NativeGopDisplay/NativeGopDisplay.o').read_bytes()
try: check_lookups(gop)
except ValueError as e: sys.exit(f'NativeGopDisplay.o: {e}')
# Damaged copies that the check must refuse, which nm -u and the source text cannot tell from the real one.
def damaged():
    sections, _, relocs = macho(gop); name, taddr, tsize, toff, reloff, nreloc, header = next(s for s in sections if s[0] == '__text')
    word = lambda va: struct.unpack_from('<I', gop, toff + va - taddr)[0]
    call = next(va for _, _, va, _, symbol, _ in relocs if symbol and 'fromPath' in symbol)
    start = call
    while start - 4 >= max(call - 60, taddr) and not ((w := word(start - 4)) >> 26 in (5, 0x25) or w & 0x7c000000 == 0x34000000 or w & 0xff000010 == 0x54000000
                                                       or w & 0xfe000000 == 0xd6000000): start -= 4
    run = gop[toff + start - taddr:toff + call + 4 - taddr]; used = {va for _, n, va, *_ in relocs if n == '__text'}
    # The same call once more: its words over others that no relocation touches, and its relocations added at the end of the file.
    dest = next((d for d in range(taddr, taddr + tsize - len(run), 4) if not any(d <= va < d + len(run) for va in used) and not (d < call + 4 and d + len(run) > start)), None)
    if dest is None: sys.exit('drivers/compile.py self-test: no room for a second call')
    entries = [bytearray(gop[r:r + 8]) for r in range(reloff, reloff + 8 * nreloc, 8)]
    for e in [e for e in entries if start <= taddr + struct.unpack_from('<i', e)[0] < call + 4]: entries.append(e[:]); struct.pack_into('<i', entries[-1], 0, struct.unpack_from('<i', e)[0] + dest - start)
    two = bytearray(gop); two[toff + dest - taddr:toff + dest - taddr + len(run)] = run; two += bytes(-len(two) % 8)
    struct.pack_into('<2I', two, header + 56, len(two), len(entries)); two += b''.join(entries)
    try: twice = lookups(bytes(two))
    except ValueError as e: sys.exit(f'drivers/compile.py self-test: the second call is not read as a good one: {e}')
    if twice != ['/arm-io/virtio-gpu'] * 2: sys.exit(f'drivers/compile.py self-test: the second call is not read as a good one: {twice}')
    yield 'a second call', bytes(two)
    yield 'another path', gop.replace(b'/arm-io/virtio-gpu\0', b'/arm-io/virtio-gpX\0')
    add = next(va for _, n, va, kind, *_ in relocs if n == '__text' and kind == 4 and start <= va < call)
    if add + 4 == call: sys.exit('drivers/compile.py self-test: no word between the add and the call')
    x0 = bytearray(gop); struct.pack_into('<I', x0, toff + add + 4 - taddr, 0xa94003e2); yield 'x0 changed by ldp x2, x0, [sp]', bytes(x0)
    if (x1 := next((va for va in range(start, call, 4) if word(va) & 0xfffffc1f == 0xf9400001), None)) is None: sys.exit('drivers/compile.py self-test: no ldr x1')
    other = bytearray(gop); struct.pack_into('<I', other, toff + x1 - taddr, 0xaa1303e1); yield 'x1 from mov x1, x19', bytes(other)
for label, copy in damaged():
    try: check_lookups(copy)
    except ValueError: continue
    sys.exit(f'drivers/compile.py self-test: {label} passed the fromPath check')
for o in (p for p in OUT.glob('*/*.o') if p.parent.name in ('NativeGopDisplay', 'NativeSoftGpu')):   # E's own; drivers/Y700Services checks its objects itself
    used = subprocess.run(['/usr/lib/llvm-21/bin/llvm-nm', '-u', '-j', o], check=True, capture_output=True, text=True).stdout.split()
    if bad := [s for s in used if any(x in s for x in FORBIDDEN) and not (o.name == 'NativeGopDisplay.o' and (s.startswith('__ZN15IORegistryEntry8fromPath') or s in GPU_LOOKUP))]: sys.exit(f'{o.name} uses {bad}')
    code = subprocess.run(['/usr/lib/llvm-21/bin/llvm-objdump', '-d', '--no-show-raw-insn', o], check=True, capture_output=True, text=True).stdout
    if bad := [l for l in code.splitlines() if l.split()[1:2] in (['smc'], ['hvc'])]: sys.exit(f'{o.name}: {bad[0]}')
