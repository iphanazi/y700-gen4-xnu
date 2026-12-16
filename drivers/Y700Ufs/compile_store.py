# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Task W1: the store builds of Y700Ufs (docs/w1-ufs-data.md section 2), run by compile.py (FLAVOUR store-ro or store-rw) in its namespace, after
its host tests. Compiles out/drivers/Y700UfsStoreRO or Y700UfsStoreRW, then stops the build unless:
  1. reference A's PersistOverlay.h, included from the read-only reference, is the reviewed version;
  2. no smc/hvc in any object;
  3. store-ro: no write code is compiled in: the active source text (the Y700_UFS_STORE / Y700_UFS_DATA_WRITES blocks evaluated, comments
     removed) has no WRITE(10) or SYNCHRONIZE CACHE opcode, no virtio write or flush request, no seal, no write path function, and the gate keeps
     "UTRD direction host to device" as a refusal; and no object defines or uses a write path symbol;
  4. store-rw: in the active text the WRITE(10) and SYNCHRONIZE CACHE(10) CDBs are built in exactly one place each per transport (UFS:
     ufsTransportWrite/ufsTransportSync; virtio: writeBlocks/syncAll, each after y700storeGateAsUfs); the store calls the transport's write and
     sync in exactly one place each (writeHeld after windowAdmits, syncHeld); the window is sealed only in y700_store_open (native_ufs_store_open through the bridge) and the T1 test;
     the controller is stored to only in hcSet, the doorbell rung once, after gateCommand with the data window; gateHcSet has no build switch;
     syncHeld checks the open window before the transport's sync; no UNMAP/FORMAT/MODE SELECT/SANITIZE/PURGE/RPMB/PMIC/SPMI/GPIO names of our own.
K4's audits 3-5 (the probe object, the CPU clock, the read mode's single controller store/doorbell/wake, the read-only block layer) then run in
compile.py for these builds too."""
import hashlib
WRITES = FLAVOUR == 'store-rw'
NAME = 'Y700UfsStoreRW' if WRITES else 'Y700UfsStoreRO'
PO = Path('/project/drivers/common/ramblock/PersistOverlay.h')
if hashlib.sha256(PO.read_bytes()).hexdigest() != 'f9bf8b39dc34ff542a7d69fc91db98ec9126ee85c060821eabdfe243bb07bc36':
    sys.exit(f'{PO} is not onepluspad-2pro-macos@403128f\'s PersistOverlay.h')
# The provider itself on this machine (tests/w1/store_host_test.cpp: faked kernel interfaces, an in-memory LUN 0, every scenario in its own process).
sht = OUT / f'{NAME}-store_host_test'
run(LLVM + 'clang++', '-std=c++17', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-unused-function', '-Wno-format', '-DY700_UFS_STORE=1',
    f'-DY700_UFS_DATA_WRITES={int(WRITES)}', '-I', '/w/tests/w1/kshim', '-I', HERE, '-I', PO.parent, '/w/tests/w1/store_host_test.cpp', '-o', sht, '-lpthread')
r = subprocess.run([str(sht)], capture_output=True, text=True); print((r.stdout.strip().splitlines() or ['(no output)'])[-1])  # -Wno-format: uint64_t is not unsigned long long here
if r.returncode: print(r.stdout); sys.exit('store_host_test failed')
STORE_SOURCES = ['Y700Ufs.cpp', 'Y700UfsProbe.cpp', 'Y700UfsRead.cpp', 'Y700RoBlock.cpp', 'Y700CpuClock.cpp', 'Y700UfsStore.cpp', 'Y700StoreVirtio.cpp']
OSX = ['U:TARGET_OS_OSX', 'TARGET_OS_OSX=1']
ref.compile_driver(NAME, [HERE / s for s in STORE_SOURCES], [HERE, ref.INCLUDE, Path('/build/builder/out/x12377/xnu-m/osfmk'), PO.parent],
                   OSX + ['Y700_UFS_STORE=1', f'Y700_UFS_DATA_WRITES={int(WRITES)}'], descriptor=HERE / f'{NAME}.json', destination=OUT)
d = OUT / f'{NAME}.json'; spec = json.loads(d.read_text()); spec['objects'] = f'{NAME}/objects.json'; d.write_text(json.dumps(spec, indent=2) + '\n')
lst = OUT / NAME / 'objects.json'; lst.write_text(json.dumps([Path(p).name for p in json.loads(lst.read_text())], indent=1) + '\n')

# 2. Instructions.
for o in sorted((OUT / NAME).glob('*.o')):
    code = run(LLVM + 'llvm-objdump', '-d', '--no-show-raw-insn', o)
    if bad := [l for l in code.splitlines() if l.split()[1:2] in (['smc'], ['hvc'])]: sys.exit(f'{o.name}: {bad[0]}')

# The active text of a source for this flavour: comments and strings' insides kept apart, the two build switches evaluated (other conditionals,
# such as include guards, are kept as they are).
def active (path):
    text = re.sub(r'/\*.*?\*/', ' ', path.read_text(), flags=re.S)
    text = re.sub(r'//[^\n]*', '', text)
    value = {'Y700_UFS_STORE': True, 'Y700_UFS_DATA_WRITES': WRITES}
    out, stack = [], []                                   # stack: (ours, taking) for each open conditional
    for line in text.splitlines():
        t = line.strip()
        m = re.match(r'#\s*if\s+(!?)\s*(Y700_UFS_STORE|Y700_UFS_DATA_WRITES)\s*$', t)
        if m: stack.append((True, value[m.group(2)] != bool(m.group(1)))); continue
        if re.match(r'#\s*if', t): stack.append((False, True)); out.append(line); continue
        if re.match(r'#\s*else', t):
            if stack and stack[-1][0]: stack[-1] = (True, not stack[-1][1]); continue
            out.append(line); continue
        if re.match(r'#\s*endif', t):
            if stack and stack.pop()[0]: continue
            out.append(line); continue
        if all(taking for _, taking in stack): out.append(line)
    return '\n'.join(out)
src = {s: active(HERE / s) for s in STORE_SOURCES + ['Y700UfsGate.h', 'Y700UfsStore.h', 'Y700UfsDataPlace.h']}
def count (name, pattern): return len(re.findall(pattern, src[name]))
def body (name, head):
    t = src[name]; i = t.index(head); return t[i:t.index('\n}\n', i)]
WRITE_SYMBOLS = re.compile(r'outCommand|ufsTransportWrite|ufsTransportSync|writeRun|writeHeld|syncHeld|syncLocked|eraseWindow|writeTest|writeBlocks|syncAll|windowSeal|windowFreeze|windowAdmits')
symbols = {o.name: run(LLVM + 'llvm-nm', '-C', o) + run(LLVM + 'llvm-nm', o) for o in sorted((OUT / NAME).glob('*.o'))}

if not WRITES:
    # 3. No write code at all.
    for name, text in src.items():
        for token in (r'\b0x2[aA]\b', r'\b0x35\b', r'kVirtioBlkTOut', r'kVirtioBlkTFlush', r'windowSeal', r'windowFreeze', r'windowAdmits', r'outCommand',
                      r'ufsTransportWrite', r'writeRun', r'eraseWindow', r'writeTest', r'\bout \? 0x20', r'gT\.write', r'gT\.sync'):
            if re.search(token, text): sys.exit(f'{NAME}: {name} has {token} in the read-only build')
    if 'return "UTRD direction host to device";' not in src['Y700UfsGate.h']: sys.exit(f'{NAME}: the gate admits a host-to-device transfer')
    # The virtio stand-in: every request names kVirtioBlkTIn, and request() itself refuses any other type in this build.
    calls = re.findall(r'(?<!::)\brequest \(([^,)]*)', src['Y700StoreVirtio.cpp'])
    if not calls or any(c.strip() != 'kVirtioBlkTIn' for c in calls if not c.startswith('uint32_t')): sys.exit(f'{NAME}: a virtio request other than T_IN: {calls}')
    if 'if (type != kVirtioBlkTIn) return kIOReturnNotWritable;' not in body('Y700StoreVirtio.cpp', 'IOReturn Y700StoreVirtio::request ('):
        sys.exit(f'{NAME}: request() does not refuse other types')
    for o, names in symbols.items():
        if m := WRITE_SYMBOLS.search(names): sys.exit(f'{NAME}: {o} has the write path symbol {m.group(0)}')
    print(f'ok   {NAME}: no WRITE(10)/SYNCHRONIZE CACHE/virtio write or flush/seal in the active source; no write path symbol; host-to-device refused')
else:
    # 4. One place for each.
    checks = [
        ('Y700UfsRead.cpp', r'\b0x2[aA]\b', 1), ('Y700UfsRead.cpp', r'\b0x35\b', 1), ('Y700StoreVirtio.cpp', r'\b0x2[aA]\b', 1), ('Y700StoreVirtio.cpp', r'\b0x35\b', 1),
        ('Y700UfsStore.cpp', r'gT\.write \(', 1), ('Y700UfsStore.cpp', r'gT\.sync \(', 1), ('Y700UfsStore.cpp', r'windowSeal \(', 2),
        ('Y700UfsRead.cpp', r'windowSeal', 0), ('Y700StoreVirtio.cpp', r'windowSeal', 0), ('Y700StoreVirtio.cpp', r'request \(kVirtioBlkTOut', 1),
        ('Y700StoreVirtio.cpp', r'request \(kVirtioBlkTFlush', 1),
        ('Y700UfsRead.cpp', r'reinterpret_cast<volatile uint32_t \*> \(gHost\.hc \+ offset\) = ', 1), ('Y700UfsRead.cpp', r'HcUse::Doorbell', 1),
    ]
    for name, pattern, want in checks:
        if count(name, pattern) != want: sys.exit(f'{NAME}: {name}: {count(name, pattern)} x {pattern}, want {want}')
    if '0x2a' not in body('Y700UfsRead.cpp', 'static IOReturn ufsTransportWrite (') or '0x35' not in body('Y700UfsRead.cpp', 'static IOReturn ufsTransportSync ('):
        sys.exit(f'{NAME}: the UFS write CDBs are not in ufsTransportWrite/ufsTransportSync')
    for fn in ('IOReturn Y700StoreVirtio::writeBlocks (', 'IOReturn Y700StoreVirtio::syncAll (', 'IOReturn Y700StoreVirtio::readBlocks ('):
        b = body('Y700StoreVirtio.cpp', fn)
        if 'y700storeGateAsUfs' not in b or b.index('y700storeGateAsUfs') > b.index('request ('): sys.exit(f'{NAME}: {fn} sends before the gate')
    wh = body('Y700UfsStore.cpp', 'bool writeHeld (')
    if wh.index('windowAdmits') > wh.index('gT.write ('): sys.exit(f'{NAME}: writeHeld writes before windowAdmits')
    for fn in ('int y700_store_open (', 'void writeTest ('):
        if 'windowSeal (' not in body('Y700UfsStore.cpp', fn): sys.exit(f'{NAME}: windowSeal is not in {fn}')
    sb = body('Y700UfsRead.cpp', 'IOReturn submit (')
    if sb.index('gateCommand (') > sb.index('HcUse::Doorbell') or 'window)' not in sb[sb.index('gateCommand ('):sb.index('HcUse::Doorbell')]:
        sys.exit(f'{NAME}: submit does not check the data window with gateCommand before the doorbell')
    g = (HERE / 'Y700UfsGate.h').read_text(); hc = g[g.index('static inline bool gateHcSet'):]     # the raw text: no build switch inside
    if '#if' in hc[:hc.index('\n}\n')]: sys.exit(f'{NAME}: gateHcSet changes with the build')
    sh = body('Y700UfsStore.cpp', 'bool syncHeld (')
    if sh.index('windowOpen (gWindow)') > sh.index('gT.sync ('): sys.exit(f'{NAME}: syncHeld syncs before checking the window')
    own = re.compile(r'unmap|format|modeselect|mode_select|sanitize|purge|rpmb|spmi|pmic|regulator|gpio', re.I)
    inherited = re.compile(r'^(IOService|IORegistryEntry|OSObject|OSMetaClassBase|IOBlockStorageDevice)::|^__ZNK?(9IOService|15IORegistryEntry|8OSObject|15OSMetaClassBase|20IOBlockStorageDevice)|Y700RoBlock::doFormatMedia|Y700RoBlock::doGetFormatCapacities|__ZNK?11Y700RoBlock\d+do(Get)?Format')
    refusing = re.compile(r'Y700RoBlock::(doUnmap|doFormatMedia|doGetFormatCapacities)\(|__ZNK?11Y700RoBlock\d+(doUnmap|doFormatMedia|doGetFormatCapacities)')
    for o, names in symbols.items():
        for n in (l.split(None, 2)[-1] for l in names.splitlines()):
            if o == 'Y700RoBlock.o' and refusing.search(n): continue   # the refusing overrides only: K4's audit 5 checks that they refuse
            if own.search(n) and not inherited.search(n): sys.exit(f'{NAME}: {o}: {n}')
    print(f'ok   {NAME}: WRITE(10)/SYNCHRONIZE CACHE built once per transport, after the gate; transport write/sync once (after windowAdmits); seal only in open and T1; '
          'one controller store, one doorbell after gateCommand with the window; gateHcSet unchanged; no smc/hvc')
