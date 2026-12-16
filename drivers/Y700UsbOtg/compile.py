#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Task U5: compile Y700UsbOtg into /w/out/drivers with reference A's compile step (drivers/Y700UsbOtg/build.sh runs it in reference A's build
container), then audit its writes. This driver does write the PMIC, so the audit is about what, not whether. The build stops unless:
  1. tests/otg_test.cpp passes on the build machine: the write list over every register and value, the session with every operation failing in turn.
  2. No smc/hvc, no names of SCM, RPMh, regulators, GPIO, QMP, cache maintenance, votes in any object.
  3. In the Spmi object command() and store() are exactly their instructions, and no other function has a store instruction through a register it got
     from a mapping that the sources could spell: inline assembly, volatile pointers, mappings and the channel addresses are counted in the sources.
  4. store() is called once, in otgSpmiWrite(), after otgWriteRefused() and with otgWriteCommand(); command() once, with otgReadCommand().
  5. The writable mappings are single pages: an observer page, and an owner channel's only where `writes` (Type-C, DCDC at level 3) and the owner is EE 0.
  Each source check is first run on changed sources that must fail. It is a regression check by spelling, not a proof."""
import json, re, subprocess, sys
from pathlib import Path
sys.path.insert(0, '/project/tools/build-support'); import drivers as ref

OUT, HERE, PROBE = Path('/w/out/drivers'), Path('/w/drivers/Y700UsbOtg'), Path('/w/drivers/Y700PowerProbe')
LLVM = '/usr/lib/llvm-21/bin/'
def run(*a): return subprocess.run([str(x) for x in a], check=True, capture_output=True, text=True).stdout
def bare(f): return re.sub(r'//[^\n]*', '', f.read_text())

# 1.
t = OUT / 'Y700UsbOtg-otg_test'; OUT.mkdir(parents=True, exist_ok=True)
run(LLVM + 'clang++', '-std=c++17', '-O1', '-Wall', '-Wextra', '-Werror', '-I', HERE, HERE / 'tests/otg_test.cpp', '-o', t)
r = subprocess.run([str(t)], capture_output=True, text=True); print(r.stdout.strip())
if r.returncode: sys.exit('otg_test failed')

ref.sdk_headers()
SOURCES = [HERE / 'Y700UsbOtg.cpp', HERE / 'Y700UsbOtgSpmi.cpp', PROBE / 'Y700PowerProbeRead.cpp']
ref.compile_driver('Y700UsbOtg', SOURCES, [HERE, ref.INCLUDE, Path('/build/builder/out/x12377/xnu-m/osfmk')], [], descriptor=HERE / 'Y700UsbOtg.json', destination=OUT)
d = OUT / 'Y700UsbOtg.json'; spec = json.loads(d.read_text()); spec['objects'] = 'Y700UsbOtg/objects.json'; d.write_text(json.dumps(spec, indent=2) + '\n')
lst = OUT / 'Y700UsbOtg/objects.json'; lst.write_text(json.dumps([Path(p).name for p in json.loads(lst.read_text())], indent=1) + '\n')

# 2.
FORBIDDEN = re.compile(r'unmap|synchron|cache_?(clean|inval|flush)|flush|vote|rpmh|scm|smc_?call|qmp|regulator|gpio|armcpu_spi|reset_?assert|setrw|poke', re.I)
INHERITED = re.compile(r'^(IOService|IORegistryEntry|OSObject|OSMetaClassBase)::|^__ZNK?(9IOService|15IORegistryEntry|8OSObject|15OSMetaClassBase)')
for o in sorted((OUT / 'Y700UsbOtg').glob('*.o')):
    if bad := [l for l in run(LLVM + 'llvm-objdump', '-d', '--no-show-raw-insn', o).splitlines() if l.split()[1:2] in (['smc'], ['hvc'])]: sys.exit(f'{o.name}: {bad[0]}')
    if o.stem not in [s.stem for s in SOURCES]: continue
    names = [l.split(None, 2)[-1] for l in (run(LLVM + 'llvm-nm', '-C', o) + run(LLVM + 'llvm-nm', o)).splitlines()]
    if bad := sorted({n for n in names if FORBIDDEN.search(n) and not INHERITED.search(n)}): sys.exit(f'{o.name}: forbidden names: {bad}')
print('ok   Y700UsbOtg: no smc/hvc, no SCM/RPMh/regulator/GPIO/QMP/cache/vote names')

# 3. The two device stores, instruction by instruction.
WANT = {'command': ['str w1, [x0]', 'dsb sy', 'ret'], 'store': ['str w2, [x0, #0x10]', 'dsb sy', 'str w1, [x0]', 'dsb sy', 'ret']}
def functions(text):
    out, cur = {}, None
    for line in text.splitlines():
        if (m := re.match(r'^[0-9a-f]+ <(.*)>:', line)) and not re.match(r'^(ltmp\d+|L.*)$', m.group(1)): cur = out.setdefault(m.group(1), [])
        elif cur is not None and (m := re.match(r'^\s*[0-9a-f]+:\s+([a-z][a-z0-9.]*)(?:\s+(.*))?$', line)): cur.append(re.sub(r'\s+', ' ', f'{m.group(1)} {(m.group(2) or "").split(";")[0].split("//")[0]}').strip())
    return out
def stores(text):
    fs = functions(text)
    for name, want in WANT.items():
        hit = [v for k, v in fs.items() if re.match(rf'^__ZN12_GLOBAL__N_1L?{len(name)}{name}E', k)]
        if len(hit) != 1: return f'{name}() is not in the object once'
        got = [i for i in hit[0] if i != 'bti c']
        if got != want: return f'{name}() is {got}'
    n = sum(i == 'dsb sy' for v in fs.values() for i in v)
    return '' if n == 3 else f'{n} dsb sy in the object, not 3'
listing = run(LLVM + 'llvm-objdump', '-d', '--no-show-raw-insn', OUT / 'Y700UsbOtg/Y700UsbOtgSpmi.o')
if why := stores(listing): sys.exit(f'Y700UsbOtgSpmi.o: {why}')
for name, a, b in (('another data register', '[x0, #0x10]', '[x0, #0x14]'), ('a missing barrier', 'dsb\tsy', 'nop')):
    if a in listing and not stores(listing.replace(a, b, 1)): sys.exit(f'compile.py: the store audit passed {name}: it cannot fail')
print('ok   Y700UsbOtgSpmi.o: two device stores: command() = str w1, [x0]; store() = str w2, [x0, #16], then str w1, [x0]')

# 4, 5. The sources.
def sources(spmi, glue, session, policy):
    if sorted(re.findall(r'__asm__ volatile \("((?:[^"\\]|\\.)*)"', spmi)) != sorted(['mrs %0, cntvct_el0'] * 2 + ['ldr %w0, [%1]', r'str %w1, [%0]\n\tdsb sy', r'str %w2, [%0, #16]\n\tdsb sy\n\tstr %w1, [%0]\n\tdsb sy']): return 'other inline assembly'
    if re.findall(r'(?<!void )\bstore \(([^;]*)\);', spmi) != ['p->channel, otgWriteCommand (reg), value']: return 'store() is not called once, with the write command'
    if re.findall(r'(?<!void )\bcommand \(([^;]*)\);', spmi) != ['p->observer, otgReadCommand (reg, bytes)']: return 'command() is not called once, with a read command'
    w = spmi[spmi.index('bool otgSpmiWrite'):]
    if not 0 < w.index('otgWriteRefused (gLevel, saved, periph, reg, uint8_t (now), value)') < w.index('return false;') < w.index('store ('): return 'the policy does not come before the store'
    if re.findall(r'withRange \(([^;]*)\);', spmi) != ['pa & ~0xfffULL, 0x1000']: return 'a mapping is not one page'
    if re.findall(r'mapPage \((?!uint64_t pa)(.*?)\)\)\)\s*return false', spmi) != ['at', 'kOwnerChannels + uint64_t (apid) * 0x1000']: return 'other pages are mapped'
    if 'const bool writes = (p.periph == kTypec && level >= kLevelRole) || (p.periph == kDcdc && level >= kLevelPower);' not in spmi: return 'the written peripherals changed'
    o = spmi[spmi.index('bool otgSpmiOpen'):]
    if not o.index('if (!writes) continue;') < o.index('if (owner) {') < o.index('kOwnerChannels +'): return 'the owner is not checked before the channel is mapped'
    for name, text in (('Y700UsbOtg.cpp', glue), ('Y700UsbOtgSession.h', session), ('Y700UsbOtgPolicy.h', policy)):
        bad = re.search(r'withRange|->map|volatile \w+ ?\*|reinterpret_cast<(?!void)|0x0*c[45]\d{5}', text) or (name != 'Y700UsbOtg.cpp' and re.search(r'__asm__', text))
        if bad: return f'{name}: {bad.group(0)}'
    return ''
files = [bare(HERE / f) for f in ('Y700UsbOtgSpmi.cpp', 'Y700UsbOtg.cpp', 'Y700UsbOtgSession.h', 'Y700UsbOtgPolicy.h')]
if why := sources(*files): sys.exit(f'sources: {why}')
for name, i, a, b in (('a second store', 0, 'gUnfinished = channel;', 'gUnfinished = channel; store (channel, 0, 0);'), ('no policy', 0, 'otgWriteRefused (gLevel', 'false && otgWriteOk (gLevel'), ('more pages', 0, '~0xfffULL, 0x1000', '~0xfffULL, 0x4000'),
                      ('a third written block', 0, '(p.periph == kTypec && level', '(p.periph != kDcdc && level'), ('no owner check', 0, 'if (owner) {', 'if (false) {'), ('a mapping in the glue', 1, 'IOSleep (gAt * 1000);', 'IODeviceMemory::withRange (0, 1);'),
                      ('assembly in the session', 2, 'dump ();', '__asm__ ("nop");')):
    f = list(files); assert a in f[i], a; f[i] = f[i].replace(a, b, 1)
    try: passed = not sources(*f)
    except ValueError: passed = False
    if passed: sys.exit(f'compile.py: the source audit passed {name}: it cannot fail')
print('ok   sources: one policy-checked store() with the write command, one read command(), single pages, the owner checked first')
