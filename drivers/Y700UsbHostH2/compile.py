#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Task U4 H2: compile Y700UsbHostH2 into /w/out/drivers with reference A's compile step (drivers/Y700UsbHostH2/build.sh runs it in reference
A's build container), then test and audit it. Ported from drivers/Y700UsbHost/compile.py (task U3). The build stops unless all of these hold:
  1. tests/h2_test.cpp, built here for the build machine, passes: the switch, the xHCI bring-up, the No-Op, the way back and the stop against
     the register model (reference A's tests), the whole session through the write list with no refusal, the session from this tablet's H1
     words, the write list's refusals one by one, the protocol walk, the kext's own session code under faults, the hand-off's word.
  2. No smc/hvc/svc/eret, msr, tlbi, ic, at in any object; of the data-cache maintenance only dc civac (the DMA region's clean). No symbol
     (defined or used) whose name speaks of PMIC, SPMI, regulators, GPIO, RPMh, SCM, QMP messages, votes, resets or interrupt registration.
  3. The sources: inline assembly only in Y700UsbHostH2.cpp, and there only the spellings in ASM_OK; one store helper (wr32), called only by
     KernelHal::wr (which asks h2WriteRefused first) and KernelHal::memWr (the DMA region), KernelHal reached only as ClockLatch<KernelHal>;
     every header the driver compiles from this repository is in HEADERS and has no assembly, mapping, volatile, pointer cast, pointer alias,
     store through a pointer, memory copy or (but UsbHandoff.h's own word) atomic store; the policy names no GCC, TLMM, PMIC, SMMU or QMP
     register as storable. A regression check on spellings (Codex round 2 P2-9), not a proof: the review reads the code.
  The source audits are first run on made-up inputs that must fail, so an audit that cannot fail stops the build."""
import json, os, re, subprocess, sys
from pathlib import Path
sys.path.insert(0, '/project/tools/build-support'); import drivers as ref
OUT, HERE = Path('/w/out/drivers'), Path('/w/drivers/Y700UsbHostH2')
LLVM = '/usr/lib/llvm-21/bin/'
def run(*a): return subprocess.run([str(x) for x in a], check=True, capture_output=True, text=True).stdout

# 1. The portable parts, on this machine.
pt = OUT / 'Y700UsbHostH2-h2_test'; OUT.mkdir(parents=True, exist_ok=True)
run(LLVM + 'clang++', '-std=c++17', '-O1', '-Wall', '-Wextra', '-Werror', '-I', HERE, HERE / 'tests/h2_test.cpp', '-o', pt)
# Codex round 4: the headers the compiler itself opens for the portable code (the kext includes the same two) are exactly the audited ones.
DEPS = {Path(d).resolve() for d in run(LLVM + 'clang++', '-std=c++17', '-MM', '-I', HERE, HERE / 'tests/h2_test.cpp').replace('\\\n', ' ').split(':', 1)[1].split()}
r = subprocess.run([str(pt)], capture_output=True, text=True); print(r.stdout.strip())
if r.returncode: sys.exit('h2_test failed')

# 3 first (cheap): the sources.
ASM_OK = {'ldr %w0, [%1]', 'str %w0, [%1]', 'dsb sy', 'mrs %0, ctr_el0', 'dc civac, %0', 'mrs %0, cntfrq_el0', 'mrs %0, midr_el1'}
def asm_audit(cpp, others):
    found = re.findall(r'__asm__ volatile\s*\("([^"]*)"', cpp)
    if bad := [a for a in found if a not in ASM_OK]: return f'inline assembly not in ASM_OK: {bad}'
    if len(re.findall(r'__asm__|asm\s+volatile|asm\s*\(', cpp)) != len(found): return 'an inline assembly form the audit does not parse'
    for name, t in others.items():
        if re.search(r'__asm__|asm\s+volatile|asm\s*\(|->\s*map\s*\(|withRange|volatile\s+uint|IOMemoryMap', t): return f'{name}: assembly, a mapping or a volatile access'
    return None
# Codex round 2 P2-9: the same rules for every header the driver compiles from this repository, and the list of them closed.
HEADERS = {'Y700UsbHostXhci.h': HERE / 'Y700UsbHostXhci.h', 'Y700UsbHostH2Policy.h': HERE / 'Y700UsbHostH2Policy.h', 'Y700UsbHostH2Session.h': HERE / 'Y700UsbHostH2Session.h',
           'Y700UsbHostHw.h': HERE.parent / 'Y700UsbHost/Y700UsbHostHw.h', 'Y700UsbHostSurvey.h': HERE.parent / 'Y700UsbHost/Y700UsbHostSurvey.h',
           'UsbHandoff.h': HERE.parent / 'Y700Usb/UsbHandoff.h'}
ALIAS = re.compile(r'\btypedef\b[^;]*\*|\busing\s+\w+\s*=[^;]*\*|\b(add_pointer|decltype)\b')
COPY = re.compile(r'\b(memcpy|memset|memmove|bcopy|bzero|copyout|copyin|OSWrite\w*|_OSWrite\w*|ml_\w*write\w*|__builtin_mem\w*|__builtin_arm_\w+)\s*\(')
DEREF = re.compile(r'(?:^|[;{}()])\s*\*\s*[\w(][^;=<>!]*(?<![=<>!])(?:=(?!=)|\+=|\|=|&=|\^=)', re.M)
ATOMIC = re.compile(r'__atomic_(?!load_n\b)\w+\s*\(\s*&?([\w.>-]+)|__sync_\w+|\bOS(?:Atomic|BitOr|BitAnd|CompareAndSwap|Add|Increment|Decrement)\w*')
POINTER = re.compile(r'(?<!const )\b(?:unsigned|signed|int|long|short|char|bool|void|auto|u?int(?:8|16|32|64|ptr)_t)\s*(?:const\s*)?\*+\s*(?:const\s+|restrict\s+|__restrict\s+)?(\w*)')
# Codex round 5: whatever the type of the base (auto, a template parameter), an indexed store only into these arrays of the sources' own structs.
INDEXED = re.compile(r'([\w.>)-]+)\s*\[[^\]\n]*\]\s*(?:=(?!=)|\+=|-=|\|=|&=|\^=|\+\+|--)|(?:\+\+|--)\s*([\w.>-]+)\s*\[')
def indexed(code, names):
    decl = re.sub(r'\b(?:uint32_t|uint64_t|char|Protocol|Window)\s+\w+\[\d*\]\s*=', '', code)   # an array's own initialiser
    return [m.group(0) for m in INDEXED.finditer(decl) if (m.group(1) or m.group(2)) not in names]
def templated(code):   # T *p with T a template parameter
    names = {n for head in re.findall(r'\btemplate\s*<([^>]*)>', code) for n in re.findall(r'(?:class|typename)\s*(?:\.\.\.)?\s*(\w+)', head)}
    return re.findall(r'\b(?:' + '|'.join(names) + r')\s*(?:const\s*)?\*+\s*\w+', code) if names else []
def strip(t): return re.sub(r'"(?:[^"\\\n]|\\.)*"', '""', re.sub(r'//[^\n]*', '', re.sub(r'/\*.*?\*/', '', t, flags=re.S)))
def header_audit(headers):
    for name, t in headers.items():
        code = strip(t)
        if re.search(r'\basm\b|__asm', code): return f'{name}: assembly'
        if re.search(r'\bvolatile\b', code): return f'{name}: volatile'
        if re.search(r'\b(reinterpret_cast|const_cast)\b|\bstatic_cast<[^>]*\*\s*>|\(\s*(const\s+)?[A-Za-z_][\w:]*\s*\*+\s*\)\s*[\w(&]', code): return f'{name}: a pointer cast'
        if ALIAS.search(code): return f'{name}: a pointer type alias'
        if COPY.search(code): return f'{name}: a memory copy or fill'
        if re.search(r'\bwr32\b|\buintptr_t\b|withRange|IOMemoryMap|getVirtualAddress', code): return f'{name}: an address or a mapping'
        # Codex round 3: a raw pointer to a number (p[0] = 1 needs one) only as the three out-parameters, and those never indexed.
        if bad := [m.group(0) for m in POINTER.finditer(code) if m.group(1) not in ('waited', 'usbsts', 'ports')]: return f'{name}: a raw pointer: {bad}'
        if bad := indexed(code, ('last', 'x.protocols', 'x.cap', 'e.d')): return f'{name}: an indexed store: {bad}'
        if bad := templated(code): return f'{name}: a pointer to a template parameter: {bad}'
        if re.search(r'(?<![\w.>])(waited|usbsts|ports)\s*\[', code): return f'{name}: an indexed out-parameter'
        if any(name != 'UsbHandoff.h' or m.group(1) != 'word' for m in ATOMIC.finditer(code)): return f'{name}: an atomic store'
        # *x = ... only through the out-parameters of these names (uint32_t * the callers give: their own locals)
        if bad := [m.group(0).strip(' \n;{}()') for m in DEREF.finditer(code) if not re.match(r'[;{}()\s]*\*(waited|usbsts|ports)\s*(=|\|=)', m.group(0))]: return f'{name}: a store through a pointer: {bad}'
    return None
def include_audit(cpp, headers):   # every #include that resolves inside this repository must be one of HEADERS, by its real path
    known, files = {p.resolve() for p in HEADERS.values()}, {HERE / 'Y700UsbHostH2.cpp': cpp, **{HEADERS[n]: t for n, t in headers.items()}}
    for path, text in files.items():
        if re.search(r'%:|\?\?=', text): return f'{path.name}: a digraph or trigraph'
        text = re.sub(r'/\*.*?\*/', ' ', re.sub(r'//[^\n]*', '', text.replace('\\\n', '')), flags=re.S)
        for form, inc in re.findall(r'^\s*#\s*(?:include|import|include_next)\s*(["<])([^">]+)[">]', text, re.M):
            found = [q.resolve() for d in (path.parent, HERE, HERE.parent / 'Y700UsbHost') if (q := d / inc).exists()]
            if (form == '"' and not found) or any(q not in known for q in found): return f'{path.name}: a header outside the audit: {inc}'
        if len(re.findall(r'^\s*#\s*(?:include|import)', text, re.M)) != len(re.findall(r'^\s*#\s*include\s*["<]', text, re.M)): return f'{path.name}: an include the audit does not parse'
    return None
def store_audit(cpp):
    calls = [m.start() for m in re.finditer(r'\bwr32\s*\(', cpp)]
    if len(calls) != 3: return f'wr32 appears {len(calls)} times (its definition and the two Hal stores expected)'
    if len(re.findall(r'\bKernelHal\b', strip(cpp))) != 2 or cpp.count('ClockLatch<KernelHal> gHal;') != 1: return 'KernelHal used other than as ClockLatch<KernelHal> gHal'
    hal = cpp[cpp.find('struct KernelHal {'):cpp.find('ClockLatch<KernelHal> gHal;')]
    if not hal or hal.count('wr32(') != 2: return 'wr32 called outside KernelHal'
    wr = hal[hal.find('void wr(uint64_t pa, uint32_t v)'):hal.find('void delayUs')]
    if 'h2WriteRefused(pa, v, bases, now)' not in wr or wr.find('h2WriteRefused') > wr.find('wr32(') or 'if (why)' not in wr: return 'KernelHal::wr does not ask h2WriteRefused before its store'
    # Codex P1: the refusal branch must end the function before the store (an "if (why) { log }" that falls through is a store anyway).
    m = re.search(r'if \(why\) \{(.*?)\n    \}', wr, re.S)
    if not m or not re.search(r'\n      return;\s*$', m.group(1)) or m.end() > wr.find('wr32('): return 'KernelHal::wr: the refusal branch does not return before the store'
    if not re.search(r'void memWr\(uint32_t off, uint32_t v\)\s*\{\s*if \(off \+ 4 <= gDma\.bytes\) wr32\(uintptr_t\(gDma\.va\) \+ off, v\);', hal): return 'KernelHal::memWr is not the bounded DMA store'
    # Codex P1: no other way to an MMIO or DMA word than rd32/wr32. volatile only on the inline assembly and the shared SMMU word; no C-style
    # pointer cast; the C++ pointer casts only the three listed; the DMA pointers only behind uintptr_t (rd32/wr32) or bzero/cleanToPoc.
    code = re.sub(r'//[^\n]*', '', cpp)
    if [l for l in re.findall(r'[^\n]*\bvolatile\b[^\n]*', code) if '__asm__ volatile(' not in l and l.strip() != 'extern volatile uint32_t sm8750_apps_smmu_owner;']:
        return 'volatile outside the inline assembly and the shared SMMU word'
    if re.search(r'\(\s*(const\s+)?(volatile\s+)?[A-Za-z_][\w:]*\s*\*+\s*\)\s*[\w(]', code): return 'a C-style pointer cast'
    casts = re.findall(r'(?:reinterpret|static|const)_cast<[^>]*\*\s*>\([^;]*?\)', code)   # up to the first ')' (enough to tell them apart)
    allowed = ('static_cast<uint8_t *>(b->getBytesNoCopy()', 'reinterpret_cast<uint8_t *>(m->getVirtualAddress()', 'reinterpret_cast<void *>(uintptr_t(')
    if [c for c in casts if not c.startswith(allowed)]: return f'a pointer cast not in the list: {[c for c in casts if not c.startswith(allowed)]}'
    plain = strip(cpp)
    if ALIAS.search(plain): return 'a pointer type alias'
    if bad := [m.group(0) for m in COPY.finditer(plain) if not plain[m.start():].startswith(('bzero(cached, bytes)', 'memcpy(&base, d->getBytesNoCopy(), sizeof(base))'))]: return f'a memory copy or fill not in the list: {bad}'
    if bad := [m.group(0) for m in ATOMIC.finditer(plain) if m.group(1) != 'sm8750_apps_smmu_owner']: return f'an atomic store: {bad}'
    if bad := indexed(plain, ()): return f'an indexed store: {bad}'
    if re.search(r'\bauto\s*&?\s*\w+\s*=(?!\s*\[)[^;]*\b(gDma\.va|cached|\w+\.va)\b', plain): return 'a deduced pointer'
    if bad := [m.group(0) for m in POINTER.finditer(plain) if m.group(1) not in ('va', 'cached', 'ret', '')]: return f'a raw pointer not in the list: {bad}'
    if re.search(r'(?<![\w.>])(va|ret)\s*\[', plain): return 'an indexed pointer'
    if bad := [m.group(0) for m in DEREF.finditer(plain) if not re.match(r'[;{}()\s]*\*ret\s*=', m.group(0))]: return f'a store through a pointer: {bad}'
    if re.search(r'gDma\.va\s*[\[+\-]|[=(,;{]\s*\*\s*gDma\.va|\bcached\s*[\[+\-]|[=(,;{]\s*\*\s*cached\b', code): return 'the DMA region touched other than through rd32/wr32, bzero, cleanToPoc'
    return None
def policy_audit(pol):
    body = pol[pol.find('inline const char *h2WriteRefused'):]
    if bad := re.findall(r'\bk(Gcc\w*|Tlmm\w*|Gpio\w*|Smmu\w*|Qmp\w*|Tcsr\w*|Pmic\w*)', body): return f'the write list names {sorted(set(bad))}'
    if 'return "not in the H2 write list";' not in body: return 'the write list has no refusing default'
    return None
cpp, others = (HERE / 'Y700UsbHostH2.cpp').read_text(), {n: p.read_text() for n, p in HEADERS.items()}
pol = others['Y700UsbHostH2Policy.h']
def plus(name, text): return {**others, name: others[name] + '\n' + text}
# The audits must be able to fail.
MUT = (('asm', lambda: asm_audit(cpp + '\n__asm__ volatile("msr daifset, #2");', others)),
                  ('asm in the header', lambda: asm_audit(cpp, {**others, 'x': 'inline void f() { __asm__ volatile("dsb sy"); }'})),
                  ('a second store site', lambda: store_audit(cpp.replace('void delayUs(uint32_t us)', 'void poke(uintptr_t a) { wr32(a, 0); }\n  void delayUs(uint32_t us)', 1))),
                  ('the store before the check', lambda: store_audit(cpp.replace('const char *why = h2WriteRefused(pa, v, bases, now);', 'const char *why = nullptr;', 1))),
                  ('a cast store', lambda: store_audit(cpp + '\nvoid z(uintptr_t a) { *(volatile uint32_t *)a = 0; }')),
                  ('a C++ cast store', lambda: store_audit(cpp + '\nvoid z(uintptr_t a) { *reinterpret_cast<volatile uint32_t *>(a) = 0; }')),
                  ('a plain cast store', lambda: store_audit(cpp + '\nvoid z(uintptr_t a) { *reinterpret_cast<uint32_t *>(a) = 0; }')),
                  ('a DMA byte store', lambda: store_audit(cpp + '\nvoid z() { gDma.va[4] = 0; }')),
                  ('the refusal falling through', lambda: store_audit(cpp.replace('note("store REFUSED (not made): %#llx <- %08x: %s", (unsigned long long)pa, v, why);\n      return;', 'note("store REFUSED (not made): %#llx <- %08x: %s", (unsigned long long)pa, v, why);', 1))),
                  ('GCC in the list', lambda: policy_audit(pol.replace('  return "not in the H2 write list";', '  if (pa == kGcc) return nullptr;\n  return "not in the H2 write list";', 1))),
                  ('a pointer alias', lambda: store_audit(cpp + '\nusing Reg = uint32_t *;\nvoid z(uintptr_t a) { *Reg(a) = 0; }')),
                  ('a typedef alias', lambda: store_audit(cpp + '\ntypedef uint32_t *Reg;')),
                  ('a store through a pointer', lambda: store_audit(cpp + '\nvoid z(uint32_t *p) { *p = 0; }')),
                  ('a memcpy store', lambda: store_audit(cpp + '\nvoid z(void *p, uint32_t v) { memcpy(p, &v, 4); }')),
                  ('an atomic store', lambda: store_audit(cpp + '\nvoid z(uint32_t *p) { __atomic_store_n(p, 0, __ATOMIC_RELAXED); }')),
                  ('the unlatched Hal', lambda: store_audit(cpp + '\nKernelHal gOther;')),
                  *((f'{n}: {what}', lambda n=n, text=text: header_audit(plus(n, text))) for n in others for what, text in (
                      ('a volatile store', 'inline void z(unsigned long a) { *(volatile unsigned *)a = 0; }'),
                      ('a cast store', 'inline void z(unsigned long a) { *reinterpret_cast<uint64_t *>(a) = 0; }'),
                      ('a C-style cast', 'inline void z(unsigned long a) { ((uint8_t *)a)[0] = 0; }'),
                      ('an alias', 'using Reg = uint32_t *; inline void z(unsigned long a) { *Reg(a) = 0; }'),
                      ('a helper store', 'inline void z(uint32_t *p) { *p = 0; }'),
                      ('an indexed store', 'inline void z(unsigned *p) { p[0] = 1; }'),
                      ('a template pointer store', 'template<class T> void poke(T *p) { p[0] = 1; }'),
                      ('a deduced template store', 'template<class T> void poke(T p) { p[0] = 1; }'),
                      ('an auto pointer', 'inline void z(Xhci &x) { auto *p = x.cap; p[99] = 1; }'),
                      ('a copy', 'inline void z(void *p, uint32_t v) { __builtin_memcpy(p, &v, 4); }'),
                      ('an atomic store', 'inline void z(uint32_t *p) { __atomic_store_n(p, 0u, __ATOMIC_RELAXED); }'),
                      ('assembly', 'inline void z() { asm("dsb sy"); }'))),
                  ('an indexed store in the kext', lambda: store_audit(cpp + '\nvoid z(unsigned *p) { p[0] = 1; }')),
                  ('a deduced DMA pointer', lambda: store_audit(cpp + '\nvoid z() { auto p = gDma.va; p[0] = 1; }')),
                  ('an unlisted header', lambda: include_audit(cpp + '\n#include "Other.h"\n', others)),
                  ('a comment inside an include', lambda: include_audit(cpp + '\n#/**/include "../Y700Usb/Dwc3Regs.h"\n', others)),
                  ('a spliced include', lambda: include_audit(cpp + '\n#inc\\\nlude "../Y700Usb/Dwc3Regs.h"\n', others)),
                  ('a listed name in another folder', lambda: include_audit(cpp + '\n#include "../other/UsbHandoff.h"\n', others)),
                  ('a repository header in angle brackets', lambda: include_audit(cpp + '\n#include <../Y700Usb/Dwc3Regs.h>\n', others)))
for what, bad in MUT:
    if not bad(): sys.exit(f'audit self-test: the {what} mutation was not caught')
if (got := DEPS - {(HERE / 'tests/h2_test.cpp').resolve()}) != (want := {p.resolve() for p in HEADERS.values()}): sys.exit(f'the headers compiled and the audited ones differ: {sorted(map(str, got ^ want))}')
for f, why in (('headers', header_audit(others)), ('includes', include_audit(cpp, others)), ('Y700UsbHostH2.cpp', asm_audit(cpp, others)), ('Y700UsbHostH2.cpp', store_audit(cpp)), ('Y700UsbHostH2Policy.h', policy_audit(pol))):
    if why: sys.exit(f'{f}: {why}')
print(f'ok   sources: assembly only in Y700UsbHostH2.cpp (loads, stores, dsb, dc civac, three mrs); one store helper, behind the H2 write list; the list names no GCC/TLMM/SMMU/QMP/PMIC register; {len(others)} headers without a store of their own ({len(MUT)} mutations caught)')

# Codex round 6: and the kext's own compilation: clang itself writes every header it opens (CC_PRINT_HEADERS) while ref compiles.
KDEPS = Path('/tmp/y700usbhosth2.deps'); KDEPS.unlink(missing_ok=True); os.environ.update(CC_PRINT_HEADERS='1', CC_PRINT_HEADERS_FILE=str(KDEPS))
ref.sdk_headers()
SOURCES = ['Y700UsbHostH2.cpp']
ref.compile_driver('Y700UsbHostH2', [HERE / s for s in SOURCES], [HERE, HERE.parent / 'Y700UsbHost', ref.INCLUDE, Path('/build/builder/out/x12377/xnu-m/osfmk')], [],
                   descriptor=HERE / 'Y700UsbHostH2.json', destination=OUT)
del os.environ['CC_PRINT_HEADERS'], os.environ['CC_PRINT_HEADERS_FILE']
opened = {Path(re.sub(r'^\.+ ', '', l)).resolve() for l in KDEPS.read_text().splitlines() if l} if KDEPS.exists() else set()
ours = {p for p in opened if p.is_relative_to(HERE.parent.parent)}
if ours != (want := {p.resolve() for p in HEADERS.values()}): sys.exit(f'the kext compilation opened other repository files than the audited ones: {sorted(map(str, ours ^ want))}')
print(f'ok   headers: the kext compilation opened {len(opened)} files, from this repository only the {len(HEADERS)} audited headers')
d = OUT / 'Y700UsbHostH2.json'; spec = json.loads(d.read_text()); spec['objects'] = 'Y700UsbHostH2/objects.json'; d.write_text(json.dumps(spec, indent=2) + '\n')
lst = OUT / 'Y700UsbHostH2/objects.json'; lst.write_text(json.dumps([Path(p).name for p in json.loads(lst.read_text())], indent=1) + '\n')

# 2. Instructions and names.
NEVER = re.compile(r'^(smc|hvc|svc|eret|msr|tlbi|ic|at|sysl?)$')
FORBIDDEN = re.compile(r'pmic|spmi|regulator|gpio|rpmh|scm_|smc_?call|qmp_?send|aoss|vote|reset_?assert|armcpu_spi|registerInterrupt|enableInterrupt|'
                       r'piano_wcn|gcc_vote', re.I)
inherited = re.compile(r'^(IOService|IORegistryEntry|OSObject|OSMetaClassBase)::|^__ZNK?(9IOService|15IORegistryEntry|8OSObject|15OSMetaClassBase)')
for o in sorted((OUT / 'Y700UsbHostH2').glob('*.o')):
    code = run(LLVM + 'llvm-objdump', '-d', '--no-show-raw-insn', o)
    for l in code.splitlines():
        p = l.split()
        if len(p) < 2 or not p[0].endswith(':'): continue
        if NEVER.match(p[1]): sys.exit(f'{o.name}: forbidden instruction: {l.strip()}')
        if p[1] == 'dc' and not (len(p) > 2 and p[2].rstrip(',') == 'civac'): sys.exit(f'{o.name}: data-cache operation other than civac: {l.strip()}')
    if o.stem in ('glue', 'NativeKextGlue'): continue
    names = [l.split(None, 2)[-1] for l in (run(LLVM + 'llvm-nm', '-C', o) + run(LLVM + 'llvm-nm', o)).splitlines()]
    if bad := sorted({n for n in names if FORBIDDEN.search(n) and not inherited.search(n)}): sys.exit(f'{o.name}: forbidden names: {bad}')
print('ok   Y700UsbHostH2: no smc/hvc/svc/msr/tlbi/ic/at, dc only civac; no PMIC/SPMI/regulator/GPIO/RPMh/SCM/QMP/vote/interrupt names')
