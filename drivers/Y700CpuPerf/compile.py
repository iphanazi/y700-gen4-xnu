#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Task C1: compile Y700CpuPerf into /w/out/drivers with reference A's compile step (drivers/Y700CpuPerf/build.sh runs it in reference A's
build container), then audit it against the write list (docs/cpu-dvfs.md section 4). The build stops unless all of these hold:
  1. tests/scmi_test.cpp, built here for the build machine, passes: the gate admits exactly the list's SCMI messages, LEVEL_SET only for the
     keys it was opened for; the transport stores only at the channel's own offsets; a refused message stores nothing and does not ring.
  2. No object has smc, hvc, msr, sys, dc, ic, tlbi or at; the only mrs is Y700CpuPerf.o's read of midr_el1. No symbol (defined or used)
     whose name speaks of PMIC, SPMI, regulators, RPMh, GDSC, clocks, GPIO, interrupts, SCM/PSCI calls, limits or fast channels.
  3. Y700CpuPerfTsens.o (the temperature reads) stores only to its own stack (every st*/stp, atomic and dc has sp or x29 as base; the
     disassembly must have loads, or the audit fails rather than passing empty; no store at all is best) and calls nothing but the
     stack guard.
  4. Y700CpuPerfIo.cpp holds the only device stores, exactly two: perfShmWrite (the SCMI tx channel, after channelWord admits the offset)
     and perfRing (kDoorbellValue at kDoorbell). Exactly four windows are opened: the two TSENS ones with kIOMapReadOnly, the tx channel
     (kShmemBytes) and one page of the mailbox's tx registers. No other file maps anything or has a volatile store. perfShmWrite and
     perfRing are named in one place outside their unit: the transport's Io in Y700CpuPerf.cpp.
  5. In Y700Scmi.h the channel is written only in Channel::call, after gate.admits in the same function; the doorbell is rung only there.
  6. Each object's undefined symbols are in its allowlist (CALLS).
  7. The constants of the write list: Y700CpuPerfHw.h has the addresses tools/cpuperf/livecheck.py checks in the live device tree, the doorbell
     offset 0x104 and value 1, and the ceilings 3000000 / 3500000 kHz.
  The audits of 3 and 4 are first run on made-up inputs that must fail, so an audit that cannot fail stops the build."""
import json, re, subprocess, sys
from pathlib import Path
sys.path.insert(0, '/project/tools/build-support'); import drivers as ref
OUT, HERE = Path('/w/out/drivers'), Path('/w/drivers/Y700CpuPerf')
LLVM = '/usr/lib/llvm-21/bin/'
def run(*a): return subprocess.run([str(x) for x in a], check=True, capture_output=True, text=True).stdout

# 1. The pure parts, on this machine.
st = OUT / 'Y700CpuPerf-scmi_test'; OUT.mkdir(parents=True, exist_ok=True)
run(LLVM + 'clang++', '-std=c++17', '-O1', '-Wall', '-Wextra', '-Werror', '-I', HERE, HERE / 'tests/scmi_test.cpp', '-o', st)
r = subprocess.run([str(st)], capture_output=True, text=True); print(r.stdout.strip())
if r.returncode: sys.exit('scmi_test failed')

ref.sdk_headers()
SOURCES = ['Y700CpuPerf.cpp', 'Y700CpuPerfIo.cpp', 'Y700CpuPerfTsens.cpp']
ref.compile_driver('Y700CpuPerf', [HERE / s for s in SOURCES], [HERE, ref.INCLUDE, Path('/build/builder/out/x12377/xnu-m/osfmk')], [],
                   descriptor=HERE / 'Y700CpuPerf.json', destination=OUT)
d = OUT / 'Y700CpuPerf.json'; spec = json.loads(d.read_text()); spec['objects'] = 'Y700CpuPerf/objects.json'; d.write_text(json.dumps(spec, indent=2) + '\n')
lst = OUT / 'Y700CpuPerf/objects.json'; lst.write_text(json.dumps([Path(p).name for p in json.loads(lst.read_text())], indent=1) + '\n')
objs = {o.stem: o for o in sorted((OUT / 'Y700CpuPerf').glob('*.o'))}
ours = [Path(s).stem for s in SOURCES]
if missing := [s for s in ours if s not in objs]: sys.exit(f'objects missing: {missing}')

# 2. Instructions and names.
SYSTEM = re.compile(r'^\s*[0-9a-f]+:\s+(smc|hvc|msr|mrs|sys|sysl|dc|ic|tlbi|at)\b\s*(.*)$')
FORBIDDEN = re.compile(r'pmic|spmi|regulator|rpmh|gdsc|clk|gpio|interrupt|psci|scm_|smc|hvc|limit|fastchannel|fast_channel|vote', re.I)
inherited = re.compile(r'^(IOService|IORegistryEntry|OSObject|OSMetaClassBase)::|^__ZNK?(9IOService|15IORegistryEntry|8OSObject|15OSMetaClassBase)')
for name, o in objs.items():
    for line in run(LLVM + 'llvm-objdump', '-d', '--no-show-raw-insn', o).splitlines():
        if m := SYSTEM.match(line):
            if not (name == 'Y700CpuPerf' and m.group(1) == 'mrs' and re.match(r'x\d+, MIDR_EL1$', m.group(2).strip(), re.I)): sys.exit(f'{o.name}: {line.strip()}')
    if name not in ours: continue
    names = [l.split(None, 2)[-1] for l in (run(LLVM + 'llvm-nm', '-C', o) + run(LLVM + 'llvm-nm', o)).splitlines()]
    if bad := sorted({n for n in names if FORBIDDEN.search(n) and not inherited.search(n)}): sys.exit(f'{o.name}: forbidden names: {bad}')
print('ok   Y700CpuPerf: no smc/hvc/msr/sys/dc/tlbi, one mrs (MIDR_EL1); no PMIC/SPMI/regulator/RPMh/GDSC/clock/GPIO/interrupt/SCM/PSCI/limits names')

# 3. The temperature object stores only to its own stack.
STORE = re.compile(r'^\s*[0-9a-f]+:\s+(st[a-z0-9]*|swp[a-z]*|cas[a-z]*|ld(add|clr|eor|set|smax|smin|umax|umin)[a-z]*|dc)\s+(.*)$')
LOAD = re.compile(r'^\s*[0-9a-f]+:\s+ld[a-z0-9]*\s')
def stack_only(text, what):
    stores = loads = 0; fn = '?'
    for line in text.splitlines():
        if m := re.match(r'^[0-9a-f]+ <(.*)>:', line): fn = m.group(1); continue
        loads += bool(LOAD.match(line)) and not STORE.match(line)
        if not (m := STORE.match(line)): continue
        stores += 1; base = re.search(r'\[(\w+)', m.group(3))
        if m.group(1) == 'dc' or not base or base.group(1) not in ('sp', 'x29'): raise ValueError(f'{what}: a store not to the stack in {fn}: {line.strip()}')
    if not loads: raise ValueError(f'{what}: the disassembly has no loads: not recognised')   # zero stores is allowed (and best)
    return stores, loads
for bad in ('0: str w8, [x0]\n1: ldr w9, [x1]\n2: str w9, [sp, #4]', '0: ldr w9, [x1]\n1: stp x29, x30, [sp]\n2: dc zva, x0',
            '0: ldr w9, [x1]\n1: str w9, [sp]\n2: ldadd w8, w9, [x2]', '0: nop', '0: str w9, [sp]'):
    try: stack_only('\n'.join('  ' + l for l in bad.split('\n')), 'self-test'); sys.exit(f'the stack audit passed a bad input: {bad!r}')
    except ValueError: pass
tsens = objs['Y700CpuPerfTsens']
stores, loads = stack_only(run(LLVM + 'llvm-objdump', '-d', '--no-show-raw-insn', tsens), tsens.name)
used = run(LLVM + 'llvm-nm', '-u', '-j', tsens).split()
if bad := [s for s in used if not re.match(r'^___stack_chk_\w+$', s)]: sys.exit(f'{tsens.name} calls what it may not: {bad}')
print(f'ok   {tsens.name}: {stores} stores, all to the stack (sp/x29), {loads} loads; calls only {sorted(set(used))}')

# 4. The device stores and windows.
def code(text): return re.sub(r'//[^\n]*', '', text)     # comments may name what the code may not do
def device_audit(io, others):
    io, others = code(io), {f: code(t) for f, t in others.items()}
    raw = re.findall(r'([\w\[\]]+)\.va\[[^\]]*\]\s*(?:[-+*/%|&^]|<<|>>)?=(?!=)', io)
    if sorted(raw) != ['gMbox', 'gShm']: raise ValueError(f'Y700CpuPerfIo.cpp: device stores through {raw}, want exactly gShm (channel) and gMbox (doorbell)')
    if len(re.findall(r'gMbox\.va\[y700perf::kDoorbell / 4\] = y700perf::kDoorbellValue;', io)) != 1: raise ValueError('Y700CpuPerfIo.cpp: the doorbell store is not kDoorbellValue at kDoorbell')
    w = io[io.index('void perfShmWrite'):]; w = w[:w.index('\n}\n')]
    if 'gShm.va[' not in w or w.index('!channelWord (offset)') > w.index('gShm.va['): raise ValueError('Y700CpuPerfIo.cpp: the channel store is not after channelWord')
    rg = io[io.index('void perfRing'):]; rg = rg[:rg.index('\n}\n')]
    if 'gMbox.va[' not in rg: raise ValueError('Y700CpuPerfIo.cpp: the doorbell store is not in perfRing')
    if io.count('IODeviceMemory::withRange') != 1: raise ValueError('Y700CpuPerfIo.cpp: more than one withRange')
    cw = io[io.index('static bool channelWord'):]; cw = cw[:cw.index('\n}\n')]
    if re.sub(r'\s+', ' ', cw[cw.index('return'):]) != ('return offset == kChanStatus || offset == kChanFlags || offset == kLength || offset == kHeader || '
                                                      'offset == kPayload || offset == kPayload + 4 * (kMaxInWords - 1);'):
        raise ValueError('Y700CpuPerfIo.cpp: channelWord admits other offsets')
    vol = {m.start() + a.index('volatile') for a in ('volatile uint32_t *va;', 'reinterpret_cast<volatile uint32_t *> (map->getVirtualAddress ())',
                                                      'const volatile uint32_t *perfTsensBase') for m in re.finditer(re.escape(a), io)}
    if bad := [io.count(chr(10), 0, m.start()) + 1 for m in re.finditer('volatile', io) if m.start() not in vol]: raise ValueError(f'Y700CpuPerfIo.cpp: volatile on lines {bad}')
    opens = re.findall(r'\bopen \((\w+(?:\[\w+\])?), ([^,]+), ([^,]+), ([^)]+)\)', io)
    want = [('gTsens[c]', 'y700perf::kTsens[c]', '0x1000', 'kIOMapReadOnly'), ('gShm', 'y700perf::kShmemTx', 'y700scmi::kShmemBytes', '0'),
            ('gMbox', 'y700perf::kMboxTx', '0x1000', '0')]
    if opens != want: raise ValueError(f'Y700CpuPerfIo.cpp: windows {opens}, want {want}')
    # Elsewhere no mapping, and "volatile" only as these: the start flag, the MIDR read, and read-only (const) pointers to TSENS.
    ok_volatile = {'Y700CpuPerf.cpp': ('volatile SInt32 gStarted;', '__asm__ volatile ("mrs'), 'Y700CpuPerfTsens.cpp': ('const volatile uint32_t *tm',),
                   'Y700CpuPerfIo.h': ('const volatile uint32_t *',)}
    for f, text in others.items():
        if re.search(r'withRange|IODeviceMemory|IOMemoryMap|IOMemoryDescriptor', text): raise ValueError(f'{f}: maps a device')
        covered = {m.start() + a.index('volatile') for a in ok_volatile.get(f, ()) for m in re.finditer(re.escape(a), text)}
        for m in re.finditer(r'volatile', text):
            if m.start() not in covered: raise ValueError(f'{f}: "volatile" on line {text.count(chr(10), 0, m.start()) + 1} is not one of the allowed uses')
        if f != 'Y700CpuPerf.cpp' and '__asm__' in text: raise ValueError(f'{f}: inline assembly')
        if f == 'Y700CpuPerf.cpp' and re.findall(r'__asm__[^;]*;', text) != ['__asm__ volatile ("mrs %0, midr_el1" : "=r" (midr));']: raise ValueError(f'{f}: inline assembly other than the MIDR read')
def call_sites(texts):   # perfShmWrite and perfRing are named once, in the transport's Io, and nowhere else outside their own unit
    for fn in ('perfShmWrite', 'perfRing'):
        n = {f: len(re.findall(r'\b' + fn + r'\b', t)) for f, t in texts.items() if f not in ('Y700CpuPerfIo.cpp', 'Y700CpuPerfIo.h')}
        if n.get('Y700CpuPerf.cpp') != 1 or sum(n.values()) != 1: raise ValueError(f'{fn} named outside the transport Io: {n}')
    if len(re.findall(r'gChannel\.io = \{nullptr, perfShmRead, perfShmWrite, perfRing, nowUs, pauseUs\};', texts['Y700CpuPerf.cpp'])) != 1:
        raise ValueError('Y700CpuPerf.cpp: the transport Io is not {perfShmRead, perfShmWrite, perfRing}')
srcs = {f: (HERE / f).read_text() for f in ('Y700CpuPerf.cpp', 'Y700CpuPerfTsens.cpp', 'Y700Scmi.h', 'Y700CpuPerfHw.h', 'Y700CpuPerfIo.h')}
io = (HERE / 'Y700CpuPerfIo.cpp').read_text()
for mutant in (io.replace('gRefusals; return; }\n  gShm.va', 'gRefusals; return; }\n  gTsens[0].va[0] = 1;\n  gShm.va'),
               io.replace('kTsens[c], 0x1000, kIOMapReadOnly', 'kTsens[c], 0x1000, 0'),
               io.replace('y700perf::kDoorbellValue;', '0;'),
               io.replace('gShm.va[offset / 4] = value;', 'gShm.va[offset / 4] |= value;\n  gShm.va[0] += 1;'),
               io.replace('offset == kPayload || offset == kPayload', 'offset < 0x200 || offset == kPayload'),
               io.replace('uint32_t gRefusals;', 'uint32_t gRefusals;\nvolatile uint32_t *gAlias;'),
               io.replace('if (!gShm.va || !channelWord (offset) || offset + 4 > gShm.bytes) { ++gRefusals; return; }\n  gShm.va[offset / 4] = value;',
                          'gShm.va[offset / 4] = value;\n  if (!gShm.va || !channelWord (offset) || offset + 4 > gShm.bytes) { ++gRefusals; return; }')):
    if mutant == io: sys.exit('the device audit self-test did not change the source')
    try: device_audit(mutant, srcs); sys.exit('the device audit passed a bad input')
    except ValueError: pass
try: device_audit(io, dict(srcs, **{'Y700CpuPerfTsens.cpp': srcs['Y700CpuPerfTsens.cpp'] + '\nvoid x (volatile uint32_t *p) { *p = 1; }\n'})); sys.exit('the device audit passed a store elsewhere')
except ValueError: pass
try: device_audit(io, srcs)
except ValueError as e: sys.exit(str(e))
cs = {f: code(t) for f, t in srcs.items()}
try: call_sites(dict(cs, **{'Y700CpuPerf.cpp': cs['Y700CpuPerf.cpp'] + '\nvoid x () { perfRing (nullptr); }\n'})); sys.exit('the call-site audit passed a second doorbell call')
except ValueError: pass
try: call_sites(cs)
except ValueError as e: sys.exit(str(e))
print('ok   Y700CpuPerfIo.cpp: two device stores (perfShmWrite after channelWord, perfRing at kDoorbell); windows: TSENS x2 read-only, tx channel, mailbox tx page')

# 5. The channel is written only in Channel::call, after the gate.
scmi = srcs['Y700Scmi.h']
call = scmi[scmi.index('  int32_t call('):]; call = call[:call.index('\n  }\n')]
if scmi.count('io.write(') != call.count('io.write(') or scmi.count('io.ring(') != 1 or 'io.ring(' not in call: sys.exit('Y700Scmi.h: the channel is written or rung outside Channel::call')
if call.index('gate.admits(') > call.index('io.write('): sys.exit('Y700Scmi.h: Channel::call writes before the gate')
print('ok   Y700Scmi.h: channel stores and the doorbell only in Channel::call, after gate.admits')

# 6. What each object calls.
CALLS = {
    'Y700CpuPerfTsens': r'___stack_chk_\w+',
    'Y700CpuPerfIo': r'__ZN14IODeviceMemory9withRange\w*|__ZN18IOMemoryDescriptor3map\w*|__ZN11IOMemoryMap17getVirtualAddress\w*|'
                     r'__ZNK11IOMemoryMap17getVirtualAddress\w*|__ZNK8OSObject7release\w*|__ZN8OSObject7release\w*|___stack_chk_\w+',
    'Y700CpuPerf': r'_IOLog|_IOSleep|_IODelay|_snprintf|_memcpy|_strcmp|_mach_absolute_time|_absolutetime_to_nanoseconds|_kernel_thread_start|_thread_deallocate|'
                   r'_thread_terminate|_current_thread|_PE_parse_boot_argn|_PE_parse_boot_arg_str|_OSCompareAndSwap|_gIODTPlane|'
                   r'__ZN15IORegistryEntry8fromPath\w*|__ZN9IOService\w+|__ZNK9IOService\w+|__ZN11OSMetaClass\w+|__ZNK11OSMetaClass\w+|'
                   r'__ZN15OSMetaClassBase\w+|__ZNK15OSMetaClassBase\w+|__ZN8OSObject\w+|__ZNK8OSObject\w+|__ZN6OSData\d+\w*|__ZTV\w+|__ZdlPv\w*|'
                   r'__ZN15IORegistryEntry\w+|__ZNK15IORegistryEntry\w+|___cxa_pure_virtual|_perf\w+|__Z\d+perf\w+|___stack_chk_\w+|___bzero|_bzero|_memset|'
                   r'_OSObject_typed_operator_(new|delete)|___ubsan_handle_\w+_minimal',
}
for name, allow in CALLS.items():
    used = run(LLVM + 'llvm-nm', '-u', '-j', objs[name]).split()
    if bad := [s for s in used if not re.fullmatch(allow, s)]: sys.exit(f'{name}.o calls what it may not: {bad}')
    base = re.compile(r'^__ZNK?\d+(IOService|IORegistryEntry|OSMetaClass|OSMetaClassBase|OSObject)\d')   # the class's vtable and metaclass
    own = sorted({u for u in used if not base.match(u)})
    print(f'ok   {name}.o calls only: {" ".join(own) or "-"}' + (f' (and {len(used) - len(own)} IOService/OSObject methods of its vtable)' if len(own) < len(used) else ''))

# 7. The write list's constants.
hw = srcs['Y700CpuPerfHw.h']
for c in ('kShmemTx = 0x17b4e000;', 'kMboxTx = 0x17830000;', 'kDoorbell = 0x104;', 'kDoorbellValue = 1;', 'kTsens[2] = {0xc228000, 0xc229000};',
          'kTsensMask[2] = {0x7ffe, 0x7e};', 'kCeilingKhz[2] = {3000000, 3500000};', 'kEndDeci = 900,'):
    if c not in hw: sys.exit(f'Y700CpuPerfHw.h: not "{c}"')
if (s := 'constexpr uint32_t kShmemBytes = 0x200;') not in scmi: sys.exit(f'Y700Scmi.h: not "{s}"')
print('ok   constants: shmem 0x17b4e000+0x200, doorbell 0x17830104 <- 1, TSENS 0xc228000/0xc229000 (s1-14, s1-6), ceilings 3000/3500 MHz, end 90 C')
