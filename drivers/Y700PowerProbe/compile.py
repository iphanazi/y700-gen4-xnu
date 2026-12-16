#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Task P1: compile Y700PowerProbe into /w/out/drivers with reference A's compile step (drivers/Y700PowerProbe/build.sh runs it in reference A's
build container), then audit it. Ported from drivers/Y700UsbHost/compile.py (task U3 H1, after task G0). The build stops unless all of these hold:
  1. tests/power_test.cpp, built here for the build machine, passes: the allowlists, the SMEM/SMP2P/cmd-db walks, the verdict, the decoders.
  2. No smc/hvc in any object; no symbol whose name speaks of writing, unmapping, cache maintenance, votes, SCM, regulators, GPIO or interrupts
     (the PMIC half may name SPMI, its lock and ml_set_interrupts_enabled, nothing else).
  3. Y700PowerProbeRead.o (everything but the PMIC) stores only to its own stack frame (G0's store audit, with one more frame form: the first push as the allocation), and its undefined symbols
     are only the mapping and logging calls: it cannot write anything.
  4. Y700PowerProbeSpmi.o: the same audit for every function but three. command() is exactly "str w1, [x0]; dsb sy; ret", the one device store;
     lockTake() and lockGive() reach no data but piano_spmi_words and this file's counters, by their relocations.
  5. The sources: one read-only window helper with the one load; one writable mapping, of a page of the observer region; command() called once, with
     spmiReadCommand() (opcode 1, a read, by construction); the write channels' address (0xc500000) nowhere.
  The audits are first run on made-up inputs that must fail, so an audit that cannot fail stops the build."""
import json, re, subprocess, sys
from pathlib import Path
sys.path.insert(0, '/project/tools/build-support'); import drivers as ref
OUT, HERE = Path('/w/out/drivers'), Path('/w/drivers/Y700PowerProbe')
LLVM = '/usr/lib/llvm-21/bin/'
def run(*a): return subprocess.run([str(x) for x in a], check=True, capture_output=True, text=True).stdout

# 1. The pure parts, on this machine.
pt = OUT / 'Y700PowerProbe-power_test'; OUT.mkdir(parents=True, exist_ok=True)
run(LLVM + 'clang++', '-std=c++17', '-O1', '-Wall', '-Wextra', '-Werror', '-I', HERE, HERE / 'tests/power_test.cpp', '-o', pt)
r = subprocess.run([str(pt)], capture_output=True, text=True); print(r.stdout.strip())
if r.returncode: sys.exit('power_test failed')

ref.sdk_headers()
SOURCES = ['Y700PowerProbe.cpp', 'Y700PowerProbeRead.cpp', 'Y700PowerProbeSpmi.cpp']
ref.compile_driver('Y700PowerProbe', [HERE / s for s in SOURCES], [HERE, ref.INCLUDE, Path('/build/builder/out/x12377/xnu-m/osfmk')], [],
                   descriptor=HERE / 'Y700PowerProbe.json', destination=OUT)
d = OUT / 'Y700PowerProbe.json'; spec = json.loads(d.read_text()); spec['objects'] = 'Y700PowerProbe/objects.json'; d.write_text(json.dumps(spec, indent=2) + '\n')
lst = OUT / 'Y700PowerProbe/objects.json'; lst.write_text(json.dumps([Path(p).name for p in json.loads(lst.read_text())], indent=1) + '\n')

# 2. Instructions and names.
FORBIDDEN = re.compile(r'write(?!combine)|unmap|synchron|cache_?(clean|inval|flush)|flush|vote|rpmh_?(send|write)|scm|smc_?call|qmp|spmi|pmic|'
                       r'regulator|gpio|armcpu_spi|interrupt|reset_?assert|setrw|poke', re.I)
for o in sorted((OUT / 'Y700PowerProbe').glob('*.o')):
    code = run(LLVM + 'llvm-objdump', '-d', '--no-show-raw-insn', o)
    if bad := [l for l in code.splitlines() if l.split()[1:2] in (['smc'], ['hvc'])]: sys.exit(f'{o.name}: {bad[0]}')
    if o.stem in ('glue', 'NativeKextGlue') or o.stem not in [Path(s).stem for s in SOURCES]: continue
    # Our class's vtable names every virtual method of IOService (registerInterrupt and so on); inherited, never called. Those of the base
    # classes are exempt from the name check, everything else (our own symbols and every other call) is not.
    names = [l.split(None, 2)[-1] for l in (run(LLVM + 'llvm-nm', '-C', o) + run(LLVM + 'llvm-nm', o)).splitlines()]
    # The PMIC half's own names, and its one call from the driver; everything else of the list still fails there.
    mine = re.compile(r'y700powerPmic|piano_spmi_words|^_ml_set_interrupts_enabled$|^ml_set_interrupts_enabled$|Y700PowerProbeSpmi')
    names = [n for n in names if o.stem == 'Y700PowerProbeRead' or not mine.search(n)]
    inherited = re.compile(r'^(IOService|IORegistryEntry|OSObject|OSMetaClassBase)::|^__ZNK?(9IOService|15IORegistryEntry|8OSObject|15OSMetaClassBase)')
    if bad := sorted({n for n in names if FORBIDDEN.search(n) and not inherited.search(n)}): sys.exit(f'{o.name}: forbidden names: {bad}')
print('ok   Y700PowerProbe: no smc/hvc, no write/unmap/cache/vote/SCM/QMP/GPIO/interrupt names; PMIC/SPMI names only in the observer half')

# 3. The probe's object.
probe = OUT / 'Y700PowerProbe/Y700PowerProbeRead.o'
PROBE_CALLS = re.compile(r'^(_IOLog|__ZN14IODeviceMemory9withRange\w*|__ZN18IOMemoryDescriptor3map\w*|__ZNK11IOMemoryMap17getVirtualAddress\w*|'
                         r'__ZN11IOMemoryMap17getVirtualAddress\w*|__ZNK8OSObject7release\w*|__ZN8OSObject7release\w*|___stack_chk_\w+)$')
used = run(LLVM + 'llvm-nm', '-u', '-j', probe).split()
if bad := [s for s in used if not PROBE_CALLS.match(s)]: sys.exit(f'Y700PowerProbeRead.o calls what the probe may not: {bad}')
RECORD = re.compile(r'^\s*[0-9a-f]+:')                          # every instruction record of llvm-objdump -d
INSN = re.compile(r'^\s*[0-9a-f]+:\s+([a-z][a-z0-9.]*)(?:\s+(.*))?$')
RAW = re.compile(r'^[0-9a-f]{8}$')                               # raw bytes: the listing was not made with --no-show-raw-insn
# Everything that can write memory: stores (st*, also stg/stz*/st64b), the atomics, cache maintenance (dc zva writes), the memory
# copy/set instructions (cpy*, set*: FEAT_MOPS) and the generic sys forms. Any of them not based on sp/x29 fails.
WRITES = re.compile(r'^(st[a-z0-9]*|swp[a-z]*|cas[a-z0-9]*|ld(add|clr|eor|set|smax|smin|umax|umin)[a-z]*)$')
# Of those, only these plain stores are accepted at all (and then only to sp/x29); any other write form, the atomics included, fails.
STORES = {'str', 'strb', 'strh', 'stur', 'sturb', 'sturh', 'stp', 'stnp', 'stlr', 'stlrb', 'stlrh', 'stlur', 'stlurb', 'stlurh'}
# Refused wherever they point: cache and TLB maintenance, the memory copy/set instructions, the generic system forms, MSR.
NEVER = re.compile(r'^(dc|ic|tlbi|at|cpy[a-z]*|set[a-z0-9]*|sysl?|msr|hvc|smc|svc|eret)$')
# Everything else must be one of these, spelled exactly (what clang emits for this code, and its close relatives): a dotted suffix only on
# b.<condition> with a real condition, and of the SIMD forms only movi.2d (the one clang emits here); bytes or text that only look like an
# instruction fail, and so does any other SIMD form until it is added here by name.
KNOWN = re.compile(r'^(movk?|movz|movn|adds?|subs?|adrp?|ands?|orr|orn|eor|eon|bics?|mvn|negs?|lsl|lsr|asr|ror|ubfx|ubfiz|sbfx|sbfiz|bfi|bfxil|'
                   r'extr|sxt[bhw]|uxt[bh]|cmp|cmn|tst|ccmp|ccmn|csel|csinc|csinv|csneg|cset|csetm|cinc|cinv|cneg|mul|madd|msub|umull|smull|'
                   r'umulh|smulh|udiv|sdiv|clz|rev|rbit|ldr[bh]?|ldrs[bhw]|ldur[bh]?|ldurs[bhw]|ldp|ldpsw|ldar[bh]?|ldapr[bh]?|ldxr[bh]?|ldaxr[bh]?|'
                   r'b\.(eq|ne|cs|hs|cc|lo|mi|pl|vs|vc|hi|ls|ge|lt|gt|le|al|nv)|'
                   r'b|bl|blr|blraa|blrab|blraaz|blrabz|br|braa|brab|ret|retaa|retab|cbn?z|tbn?z|brk|nop|'
                   r'paci[ab]sp|pacd[ab]|paci[ab]|pacga|auti[ab]sp|autd[ab]|auti[ab]|xpac[di]|xpaclri|mrs|fmov|'
                   r'movi\.2d)$')
# A store passes only in this complete form: one or two registers, then [sp] or [x29] with at most an immediate offset (pre-index ! or a
# post-index immediate allowed). A register offset ([sp, x8]), an extend, or anything left unparsed fails.
_REG = r'(?:[wx](?:[12]?[0-9]|30)|[wx]zr|fp|lr|[qdshb](?:[12]?[0-9]|3[01]))'
_IMM = r'#-?(?:0x[0-9a-f]+|[0-9]+)'
STORE_OPS = re.compile(rf'^{_REG}(?:, {_REG})?, \[(?:sp|x29)(?:, {_IMM})?\](?:!|, {_IMM})?$')
# The stores above are only as good as sp and x29 themselves: an instruction that writes either must be one of the frame forms clang emits
# (sp moved by an immediate, x29 set from sp, the x29/x30 pair reloaded from the stack); any other write of sp/x29, and any writeback through
# x29, fails, so a store to [x29] cannot be made to point elsewhere. Instructions with no destination register are listed as such.
_FRAME = r'(?:sp|wsp|x29|w29|fp)'
FRAME_OK = re.compile(rf'^(?:(?:add|sub) sp, sp, {_IMM}|(?:add|sub) (?:x29|fp), sp, {_IMM}|mov (?:x29|fp), sp|sub sp, (?:x29|fp), {_IMM}|'
                      rf'ldp (?:x29|fp), (?:x30|lr), \[sp(?:, {_IMM})?\](?:!|, {_IMM})?|'
                      rf'stp (?:x29|fp), (?:x30|lr), \[sp(?:, {_IMM})?\](?:!|, {_IMM})?)$')
NO_DEST = re.compile(r'^(?:cmp|cmn|tst|ccmp|ccmn|cbn?z|tbn?z|b|bl|br|blr|blraa|blrab|blraaz|blrabz|braa|brab|ret|retaa|retab|brk|nop|'
                     r'b\.[a-z]{2}|st[a-z]*)$')
def frame_write(mn, ops):
    """True if this instruction may change sp or x29 other than in the frame forms."""
    if FRAME_OK.match(f'{mn} {ops}'): return False
    if re.search(rf'\[{_FRAME}\b[^\]]*\](?:!|, #)', ops) and not re.search(r'\[sp(?:, #-?(?:0x[0-9a-f]+|[0-9]+))?\](?:!|, #)', ops): return True
    if NO_DEST.match(mn): return False
    dests = ops.split('[')[0] if mn.startswith('ld') else ops.split(',')[0]
    return bool(re.search(rf'(?:^|[ ,]){_FRAME}(?:$|[ ,])', dests))
_SIZE = {'x': 8, 'd': 8, 'w': 4, 's': 4, 'q': 16, 'h': 2, 'b': 1, 'f': 8, 'l': 8}   # register letter (fp, lr: 8)
def _num(s): return int(s, 0) if s else 0
def _mem(ops):
    """(registers, base, offset, writeback 'pre'/'post'/None, post offset) of a load/store operand string, or None."""
    m = re.match(r'^(.*?), \[(\w+)(?:, #(-?(?:0x[0-9a-f]+|[0-9]+)))?\](!|, #(-?(?:0x[0-9a-f]+|[0-9]+)))?$', ops)
    if not m: return None
    wb = 'pre' if m.group(4) == '!' else 'post' if m.group(5) else None
    return [r.strip() for r in m.group(1).split(',')], m.group(2), _num(m.group(3)), wb, _num(m.group(5))
RETS = ('ret', 'retaa', 'retab')
class Frame:
    """The fixed stack frame of one function, as clang lays it out: one sub sp, sp, #F; x29 set once as sp + K; the x29/x30 pair saved at one
    slot; every exit the epilogue (x29/x30 reloaded from that slot, other restores, add sp, sp, #F, then at once ret). Code after a ret is
    another path of the same frame. A store must fall inside [sp, sp + F); x29/x30 may be reloaded only from their own untouched save slot,
    and after that nothing may use x29 or store until the ret. No writeback of sp or x29. Anything else fails (the build stops)."""
    def __init__(self): self.size, self.k, self.save, self.dirty, self.exiting, self.want_ret, self.pushed = None, None, None, False, False, False, False
    def step(self, mn, ops):
        """None if fine, else the problem."""
        line = f'{mn} {ops}'.strip()
        if self.want_ret and mn not in RETS + ('autiasp', 'autibsp'): return 'add sp not followed at once by ret'
        if mn in RETS: self.exiting = self.want_ret = False; return None
        if m := re.match(r'^sub sp, sp, #(\S+)$', line):
            if self.size is not None: return 'a second stack allocation'
            self.size = _num(m.group(1)); return None
        if m := re.match(r'^add sp, sp, #(\S+)$', line):
            if self.size is None or _num(m.group(1)) != self.size: return 'sp released by other than the frame size'
            self.want_ret = True; return None
        if m := re.match(r'^(?:add (?:x29|fp), sp, #(\S+)|mov (?:x29|fp), sp)$', line):
            k = _num(m.group(1)) if m.group(1) else 0
            if self.size is None or not 0 <= k <= self.size or self.k not in (None, k): return 'x29 not set once inside the frame'
            self.k = k; return None
        if re.match(r'^(?:sub (?:x29|fp), sp|sub sp, (?:x29|fp))', line): return 'frame form not used by this code'
        st, ld = mn in STORES, mn.startswith('ld')
        if not (st or ld): return None
        mem = _mem(ops)
        if not mem: return 'address not understood' if st else None
        regs, base, off, wb, post = mem
        if base not in ('sp', 'x29', 'fp'): return 'store not to the stack' if st else None
        # P1: a function without locals makes its frame with the first push, stp a, b, [sp, #-F]! (an allocation of F with a store at its bottom), and
        # releases it with the last pop, ldp a, b, [sp], #F; accepted only as the one allocation and with the same F.
        if st and mn == 'stp' and base == 'sp' and wb == 'pre' and self.size is None and off <= -16 and off % 16 == 0 and all(x[0] == 'x' and x not in ('x29', 'x30') for x in regs):
            self.size, self.pushed = -off, True; return None
        if mn == 'ldp' and base == 'sp' and wb == 'post' and self.pushed and off == 0 and post == self.size and not any(x in ('x29', 'fp', 'w29') for x in regs):
            self.want_ret = True; return None
        if wb: return 'writeback of sp/x29'
        if self.exiting and (st or base != 'sp'): return 'store or x29 use after x29 was reloaded'
        if self.size is None: return 'stack used without a frame'
        if base == 'sp': addr = off
        elif self.k is None: return 'x29 used before it is set from sp'
        else: addr = self.k + off
        size = 1 if mn in ('strb', 'sturb', 'stlrb', 'stlurb') else 2 if mn in ('strh', 'sturh', 'stlrh', 'stlurh') else _SIZE.get(regs[0][0], 0)
        size *= len(regs)
        if st:
            if not size or addr < 0 or addr + size > self.size: return f'store of {size} bytes at sp{addr:+#x} outside the {self.size:#x}-byte frame'
            if mn == 'stp' and base == 'sp' and [r.replace('fp', 'x29').replace('lr', 'x30') for r in regs] == ['x29', 'x30']:
                if self.save not in (None, addr): return 'x29/x30 saved at a second slot'
                self.save = addr; return None
            if self.save is not None and addr < self.save + 16 and self.save < addr + size: self.dirty = True
            return None
        if any(r in ('x29', 'w29', 'fp') for r in regs):
            if base != 'sp' or self.save is None or self.dirty or addr != self.save or mn != 'ldp': return 'x29 reloaded from other than its own untouched save slot'
            self.exiting = True
        return None
def store_audit(text):
    """(number of memory writes, problems) of an llvm-objdump -d listing; problems is empty only if every write lands in its function's own
    stack frame."""
    insns, writes, fn, bad, frame = 0, 0, '?', [], Frame()
    for line in text.splitlines():
        if m := re.match(r'^[0-9a-f]+ <(.*)>:', line):
            if not re.match(r'^(ltmp\d+|L.*)$', m.group(1)): fn = m.group(1); frame = Frame()   # assembler-local labels do not start a function
            continue
        if not RECORD.match(line): continue
        if not (m := INSN.match(line)) or RAW.match(m.group(1)) or m.group(1) in ('udf', 'hint') and '<unknown>' in line:
            bad.append(f'{fn}: instruction not understood: {line.strip()}'); continue
        insns += 1; mn = m.group(1); ops = re.sub(r'\s+', ' ', re.split(r'//|;', m.group(2) or '')[0].strip())
        if frame_write(mn, ops): bad.append(f'{fn}: sp/x29 changed outside the frame forms: {line.strip()}'); continue
        if NEVER.match(mn.split('.')[0]): bad.append(f'{fn}: refused instruction: {line.strip()}'); continue
        if not WRITES.match(mn):
            if not KNOWN.match(mn): bad.append(f'{fn}: unknown instruction: {line.strip()}'); continue
        elif mn not in STORES: bad.append(f'{fn}: write form not accepted: {line.strip()}'); continue
        else:
            writes += 1
            if not STORE_OPS.match(ops): bad.append(f'{fn}: {line.strip()}'); continue
        if problem := frame.step(mn, ops): bad.append(f'{fn}: {problem}: {line.strip()}')
    if insns < 50: bad.append(f'only {insns} instructions recognised: the disassembly was not understood')
    if not writes: bad.append('no store recognised at all: the disassembly was not understood')
    return writes, bad
def map_audit(win):
    calls = re.findall(r'\bmap\s*\(', win)                       # every call of anything named map, whatever the spacing
    maps = re.findall(r'->\s*map\s*\(([^)]*)\)', win)
    return len(calls) == 1 and len(maps) == 1 and re.sub(r'\s+', ' ', maps[0].strip()) == 'kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly'
FILL = ''.join(f'   {i:x}: ldr w8, [sp, #8]\n' for i in range(60))
GOOD = ('0000000000000000 <f>:\n   0: sub sp, sp, #0x40\n   4: stp x29, x30, [sp, #0x30]\n   8: add x29, sp, #0x30\n' + FILL
        + '   f0: b.eq 0x100\n   f4: movi.2d v0, #0000000000000000\n   f8: ldurb w0, [x8]\n   fc: stur wzr, [x29, #-0x14]\n   100: str x0, [sp]\n'
        '   104: str x0, [sp, #16]\n   108: stp x0, x1, [sp, #0x20]\n   10c: mov w23, #0x3               ; =3\n   114: cmp x29, #0\n'
        '   118: strb w0, [sp, #0x2f]\n')
END = ('   11c: ldp x29, x30, [sp, #0x30]\n   120: add sp, sp, #0x40\n   124: retab\n   128: stur x0, [x29, #-0x8]\n'
       '   12c: ldp x29, x30, [sp, #0x30]\n   130: add sp, sp, #0x40\n   134: ret\n')
PUSH = ('0000000000000300 <p>:\n   300: stp x20, x19, [sp, #-0x20]!\n   304: stp x29, x30, [sp, #0x10]\n   308: add x29, sp, #0x10\n   30c: bl 0x0\n'
        '   310: ldp x29, x30, [sp, #0x10]\n   314: ldp x20, x19, [sp], #0x20\n   318: ret\n')
if store_audit(GOOD + END + PUSH)[1]: sys.exit(f'compile.py: the store audit refused a pushed frame: {store_audit(GOOD + END + PUSH)[1]}')
for name, a, b in (('push released by another size', '[sp], #0x20', '[sp], #0x30'), ('store past the pushed frame', '30c: bl 0x0', '30c: str x0, [sp, #0x20]'),
                   ('a second push', '30c: bl 0x0', '30c: stp x1, x2, [sp, #-0x20]!'), ('an upward push', '[sp, #-0x20]!', '[sp, #0x20]!'),
                   ('a push through another register', 'x19, [sp, #-0x20]!', 'x19, [x8, #-0x20]!'), ('code after the last pop', '318: ret', '318: str x0, [sp]'),
                   ('a pop of x29 at the end', 'ldp x20, x19, [sp], #0x20', 'ldp x20, x29, [sp], #0x20')):
    assert PUSH.count(a) == 1, a
    if not store_audit(GOOD + END + PUSH.replace(a, b))[1]: sys.exit(f'compile.py: the store audit passed {name}: it cannot fail')
for name, text in (('off-stack store', GOOD + '   108: str w0, [x8]\n'), ('atomic', GOOD + '   108: ldaddal w1, w0, [x8]\n'),
                   ('swp', GOOD + '   108: swp w1, w0, [x8]\n'), ('cas', GOOD + '   108: casal w1, w0, [x8]\n'),
                   ('dc zva', GOOD + '   108: dc zva, x8\n'), ('empty listing', ''), ('unrecognised listing', 'f: 0x1 0x2\n' * 80),
                   ('no stores', '0000000000000000 <f>:\n' + FILL), ('<unknown> record', GOOD + '   108: <unknown>\n'),
                   ('raw bytes', GOOD + '   108: 39000000 strb w0, [x0]\n'), ('raw bytes, letters', GOOD + '   108: f9000000 str x0, [x0]\n'),
                   ('memory copy', GOOD + '   108: cpyfp [x0]!, [x1]!, x2!\n'), ('memory set', GOOD + '   108: setp [x0]!, x1!, x2\n'),
                   ('sys', GOOD + '   108: sys #3, c7, c4, #1, x8\n'), ('udf <unknown>', GOOD + '   108: udf #0 <unknown>\n'),
                   ('separated raw bytes', GOOD + '   108: e0 00 00 f9 str x0, [x7]\n'), ('made-up mnemonic', GOOD + '   108: bogus x0\n'),
                   ('memory copy to x29', GOOD + '   108: cpyfp [x29]!, [x1]!, x2!\n'), ('memory set to x29', GOOD + '   108: setp [x29]!, x1!, x2\n'),
                   ('msr', GOOD + '   108: msr TTBR0_EL1, x0\n'), ('tlbi', GOOD + '   108: tlbi vmalle1\n'),
                   ('st-like mnemonic', GOOD + '   108: strange x0, [sp]\n'), ('branch condition', GOOD + '   108: b.zz 0x100\n'),
                   ('dotted suffix', GOOD + '   108: ldr.bogus w0, [x0]\n'), ('SIMD arrangement', GOOD + '   108: movi.3q v0, #0\n'), ('invalid SIMD arrangement', GOOD + '   108: cnt.2d v0, v1\n'),
                   ('register offset', GOOD + '   108: str w0, [sp, x8]\n'), ('shifted register offset', GOOD + '   108: str x0, [x29, x9, lsl #3]\n'),
                   ('unclosed address', GOOD + '   108: str x0, [sp\n'), ('extended offset', GOOD + '   108: str x0, [sp, w8, uxtw]\n'),
                   ('three registers', GOOD + '   108: stp x0, x1, x2, [sp]\n'),
                   ('x29 from a register', GOOD + '   108: mov x29, x8\n   10c: str w0, [x29]\n'),
                   ('x29 by arithmetic', GOOD + '   108: add x29, x8, #0x10\n'), ('sp from a register', GOOD + '   108: mov sp, x8\n'),
                   ('x29 loaded', GOOD + '   108: ldr x29, [x8]\n'), ('x29 in a load pair', GOOD + '   108: ldp x28, x29, [x8]\n'),
                   ('x29/x30 from elsewhere', GOOD + '   108: ldp x29, x30, [x8]\n'), ('x29 writeback', GOOD + '   108: ldr x0, [x29, #8]!\n'),
                   ('x29 store writeback', GOOD + '   108: str x0, [x29, #-8]!\n'), ('w29', GOOD + '   108: mov w29, w8\n'),
                   ('sp by register', GOOD + '   108: add sp, sp, x8\n'),
                   ('store past the frame', '0000000000000000 <g>:\n   0: sub sp, sp, #16\n   4: str w0, [sp, #32]\n' + GOOD),
                   ('store above the frame via x29', GOOD + '   200: str x0, [x29, #0x10]\n'),
                   ('store below sp', GOOD + '   200: stur x0, [sp, #-8]\n'),
                   ('frame not reset by a local label', GOOD + '0000000000000200 <ltmp1>:\n   200: str x0, [sp, #0x40]\n'),
                   ('store without a frame', '0000000000000000 <g>:\n   0: str x0, [sp]\n' + GOOD),
                   ('x29 before it is set', '0000000000000000 <g>:\n   0: sub sp, sp, #16\n   4: str x0, [x29, #-8]\n' + GOOD),
                   ('x29 reloaded from a written slot', '0000000000000000 <g>:\n   0: sub sp, sp, #16\n   4: str x8, [sp]\n   8: str x30, [sp, #8]\n'
                    '   c: ldp x29, x30, [sp]\n   10: str w0, [x29]\n' + GOOD),
                   ('save slot overwritten, then reloaded', GOOD + '   200: str x8, [sp, #0x30]\n' + END),
                   ('sp released by another size', GOOD + '   200: add sp, sp, #0x50\n   204: ret\n'),
                   ('sp writeback store', GOOD + '   200: str x0, [sp, #-0x10]!\n'), ('sp post-index store', GOOD + '   200: str x0, [sp], #0x10\n'),
                   ('a second allocation', GOOD + '   200: sub sp, sp, #0x40\n   204: str x0, [sp, #0x60]\n'),
                   ('store after the x29 reload', GOOD + '   200: ldp x29, x30, [sp, #0x30]\n   204: str x0, [x29]\n'),
                   ('x29 use after the reload', GOOD + '   200: ldp x29, x30, [sp, #0x30]\n   204: ldr x0, [x29]\n'),
                   ('add sp without ret', GOOD + '   200: add sp, sp, #0x40\n   204: str x0, [sp]\n'),
                   ('x29 set twice', GOOD + '   200: add x29, sp, #0x8\n'), ('csel x29', GOOD + '   108: csel x29, x8, x9, eq\n'),
                   ('atomic to sp', GOOD + '   108: ldaddal w1, w0, [sp]\n'), ('SIMD store list to sp', GOOD + '   108: st1 { v0.16b }, [sp]\n')):
    if not store_audit(text)[1]: sys.exit(f'compile.py: the store audit passed a made-up {name}: it cannot fail')
if store_audit(GOOD + END)[1]: sys.exit(f'compile.py: the store audit refused a good listing: {store_audit(GOOD + END)[1]}')
HELPER = 'w.map = memory->map (kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly);'
if not map_audit(HELPER): sys.exit('compile.py: the mapping audit refused the good helper')
for flags in ('kIOMapAnywhere | kIOMapInhibitCache', 'kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly & 0', 'kIOMapReadOnly | kIOMapWriteCombineCache'):
    if map_audit(f'w.map = memory->map ({flags});'): sys.exit(f'compile.py: the mapping audit passed {flags!r}: it cannot fail')
for extra in ('\nm->map(0);', '\nm -> map (0);', '\nm.map (0);', '\nIOMemoryDescriptor::map (0);'):
    if map_audit(HELPER + extra): sys.exit(f'compile.py: the mapping audit passed a second mapping {extra.strip()!r}: it cannot fail')
stores, offstack = store_audit(run(LLVM + 'llvm-objdump', '-d', '--no-show-raw-insn', probe))
if offstack: sys.exit('Y700PowerProbeRead.o: memory writes not to the stack:\n  ' + '\n  '.join(offstack))
print(f'ok   Y700PowerProbeRead.o: {stores} memory writes, all to the stack (sp/x29), no atomics, no dc; undefined symbols only {sorted(set(used))}')

# 4. The PMIC half.
SPMI_CALLS = re.compile(PROBE_CALLS.pattern[:-2] + r'|_IOSleep|_ml_set_interrupts_enabled|_current_thread|_piano_spmi_words)$')
EXEMPT = ('command', 'lockTake', 'lockGive')
OWN_DATA = re.compile(r'^(_piano_spmi_words|__ZN12_GLOBAL__N_1L?\d+(gCommands|gLost|gStuck)E)$')
def split_functions(text):
    """(the listing without the exempt functions, {exempt name: [(mnemonic, operands)], [relocation symbols]})"""
    rest, out, cur = [], {}, None
    for line in text.splitlines():
        if (m := re.match(r'^[0-9a-f]+ <(.*)>:', line)) and not re.match(r'^(ltmp\d+|L.*)$', m.group(1)):
            hit = [e for e in EXEMPT if re.match(rf'^__ZN12_GLOBAL__N_1L?{len(e)}{e}E', m.group(1))]
            cur = hit[0] if hit else None
            if cur in out: sys.exit(f'{cur}() twice in the object')
            if cur: out[cur] = ([], [])
        rel = re.match(r'^\s*[0-9a-f]+:\s+ARM64_RELOC_(\w+)\s+(\S+)', line)
        if cur is None:
            if not rel: rest.append(line)
        elif rel: out[cur][1].append((rel.group(1), rel.group(2)))
        elif RECORD.match(line):
            m = INSN.match(line)
            out[cur][0].append((m.group(1), re.sub(r'\s+', ' ', re.split(r'//|;', m.group(2) or '')[0].strip())) if m else ('?', line))
    return '\n'.join(rest), out
def exempt_audit(out):
    bad = [f'{e}() is not in the object on its own' for e in EXEMPT if e not in out]
    if bad: return bad
    if [i for i in out['command'][0] if i != ('bti', 'c')] != [('str', 'w1, [x0]'), ('dsb', 'sy'), ('ret', '')] or out['command'][1]:
        bad.append(f'command() is not the one store: {out["command"]}')
    for e in ('lockTake', 'lockGive'):
        for mn, ops in out[e][0]:
            if NEVER.match(mn.split('.')[0]) or not (KNOWN.match(mn) or WRITES.match(mn) or re.match(r'^(stl?xr|clrex|bti)$', mn)): bad.append(f'{e}(): refused instruction: {mn} {ops}')
        for kind, sym in out[e][1]:
            if kind == 'ADDEND': continue
            if not (OWN_DATA.match(sym) or kind == 'BRANCH26' and sym in ('_ml_set_interrupts_enabled', '_current_thread', '___stack_chk_fail')): bad.append(f'{e}(): reaches {sym} ({kind})')
        if not any(OWN_DATA.match(s) for _, s in out[e][1]): bad.append(f'{e}(): no relocation to the lock words seen: the listing was not understood')
    return bad
_c = '0000000000000000 <__ZN12_GLOBAL__N_1L7commandEmj>:\n   0: str w1, [x0]\n   4: dsb sy\n   8: ret\n'
_l = ''.join(f'0000000000000010 <__ZN12_GLOBAL__N_1L8{n}Ev>:\n   10: adrp x8, 0x0\n\t\t0000000000000010:  ARM64_RELOC_PAGE21\t_piano_spmi_words\n   14: str w9, [x8]\n   18: ret\n' for n in ('lockTake', 'lockGive'))
if exempt_audit(split_functions(_c + _l)[1]): sys.exit(f'compile.py: the observer audit refused a good listing: {exempt_audit(split_functions(_c + _l)[1])}')
for name, text in (('second store', _c.replace('   8: ret', '   8: str w1, [x0, #16]\n   c: ret') + _l), ('other offset', _c.replace('[x0]', '[x0, #16]') + _l), ('no command()', _l),
                   ('other data', _c + _l.replace('_piano_spmi_words', '_sm8750_gcc_vote_owner', 1)), ('a call', _c + _l.replace('PAGE21\t_piano_spmi_words', 'BRANCH26\t_IOSleep', 1)),
                   ('cache maintenance in the lock', _c + _l.replace('str w9, [x8]', 'dc civac, x8', 1)), ('relocation in command()', _c.replace('   4: dsb', '\t\t0000000000000000:  ARM64_RELOC_PAGEOFF12\t_x\n   4: dsb') + _l)):
    if not exempt_audit(split_functions(text)[1]): sys.exit(f'compile.py: the observer audit passed a made-up {name}: it cannot fail')
spmi = OUT / 'Y700PowerProbe/Y700PowerProbeSpmi.o'
used = run(LLVM + 'llvm-nm', '-u', '-j', spmi).split()
if bad := [s for s in used if not SPMI_CALLS.match(s)]: sys.exit(f'Y700PowerProbeSpmi.o calls what it may not: {bad}')
rest, exempt = split_functions(run(LLVM + 'llvm-objdump', '-d', '-r', '--no-show-raw-insn', spmi))
if bad := exempt_audit(exempt): sys.exit('Y700PowerProbeSpmi.o:\n  ' + '\n  '.join(bad))
stores, offstack = store_audit(rest)
if offstack: sys.exit('Y700PowerProbeSpmi.o: memory writes not to the stack:\n  ' + '\n  '.join(offstack))
print(f'ok   Y700PowerProbeSpmi.o: {stores} memory writes to the stack; one device store (command(): str w1, [x0]); the lock functions reach only piano_spmi_words and this file\'s counters')

# 5. The sources.
win = (HERE / 'Y700PowerProbeWin.h').read_text()
if not map_audit(win): sys.exit(f'Y700PowerProbeWin.h: the window is not mapped exactly kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly')
if re.findall(r'__asm__ volatile \("([^"]*)"', win) != ['ldr %w0, [%1]']: sys.exit('Y700PowerProbeWin.h: inline assembly other than the one load')
for f in ('Y700PowerProbeRead.cpp', 'Y700PowerProbeLogic.h', 'Y700PowerProbeHw.h'):
    t = (HERE / f).read_text()
    if '__asm__' in t or 'asm volatile' in t or re.search(r'->\s*map\s*\(|withRange|volatile\s+uint', t): sys.exit(f'{f}: inline assembly, a mapping or a volatile access of its own')
code = re.sub(r'//[^\n]*', '', (HERE / 'Y700PowerProbeSpmi.cpp').read_text())
def spmi_source(t):
    if re.findall(r'\bmap\s*\(([^)]*)\)', t) != ['kIOMapAnywhere | kIOMapInhibitCache']: return 'the one writable mapping is not as it was'
    if re.findall(r'withRange\s*\(([^;]*)\);', t) != ['kSpmiObsv + (at & ~0xfffULL), 0x1000']: return 'the mapping is not one page of the observer region'
    if re.findall(r'(?<!void )\bcommand \(([^;]*)\);', t) != ['channel, spmiReadCommand (reg, bytes)']: return 'command() is not called once, with a read command'
    if sorted(re.findall(r'__asm__ volatile \("([^"]*)"', t)) != sorted(['mrs %0, cntvct_el0'] * 2 + ['ldr %w0, [%1]', 'str %w1, [%0]\\n\\tdsb sy']): return 'other inline assembly'
    return ''
if why := spmi_source(code): sys.exit(f'Y700PowerProbeSpmi.cpp: {why}')
for name, a, b in (('another region', 'kSpmiObsv + (at', 'kSpmiChnl + (at'), ('another command', 'spmiReadCommand (reg, bytes)', 'uint32_t (reg) << 4'), ('a second store', 'ldr %w0, [%1]', 'str %w0, [%1]'),
                   ('a second call', 'uint32_t us = 0;', 'uint32_t us = 0; command (channel, 0);')):
    if a not in code or not spmi_source(code.replace(a, b, 1)): sys.exit(f'compile.py: the source audit passed {name}: it cannot fail')
for f in HERE.glob('*.[ch]*'):
    if re.search(r'0x0*c50|kSpmiChnl', re.sub(r'//[^\n]*', '', f.read_text()), re.I): sys.exit(f'{f.name}: names the SPMI write channels')
if 'return 1u << 27 | uint32_t (reg) << 4 | (bytes - 1);' not in (HERE / 'Y700PowerProbeHw.h').read_text(): sys.exit('Y700PowerProbeHw.h: spmiReadCommand() is not the read command')
print('ok   sources: one read-only window helper with the one inline load; the loading files map nothing else and have no assembly; the observer half maps one observer page and sends only read commands')
