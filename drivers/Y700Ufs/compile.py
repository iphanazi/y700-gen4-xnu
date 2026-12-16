#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Task K4: compile Y700Ufs into /w/out/drivers with reference A's compile step (drivers/Y700Ufs/build.sh runs it in reference A's build
container), then audit it. The build stops unless all of these hold:
  1. tests/gate_test.cpp, built here for the build machine, passes: the choke point admits exactly the read-only command list.
  2. No smc/hvc in any object; no symbol (defined or used) whose name speaks of writing the medium, unmapping, cache sync, format, purge,
     erase, RPMB, or of PMIC, SPMI, regulators, GPIO or interrupts.
  3. The probe's object (Y700UfsProbe.o) stores only to its own stack (every store's base register is sp or x29), and uses only the
     mapping and logging calls listed in PROBE_CALLS: it cannot write a register even by mistake.
  4. In the read mode's source the controller is stored to in exactly one place (hcSet), the doorbell is rung in exactly one place,
     after gateCommand in the same function (submit), and START STOP UNIT is sent from one place, only as Y700UfsGate.h's kWakeCdb."""
import json, re, subprocess, sys
from pathlib import Path
sys.path.insert(0, '/project/tools/build-support'); import drivers as ref
OUT, HERE = Path('/w/out/drivers'), Path('/w/drivers/Y700Ufs')
LLVM = '/usr/lib/llvm-21/bin/'
def run(*a): return subprocess.run([str(x) for x in a], check=True, capture_output=True, text=True).stdout

# W1: the flavour (drivers/Y700Ufs/build.sh FLAVOUR=): plain (K4's read-only Y700Ufs, unchanged), store-ro (Y700UfsStoreRO: the store's
# interface, no write code compiled in) or store-rw (Y700UfsStoreRW: the write window). docs/w1-ufs-data.md section 2.
FLAVOUR = sys.argv[1] if len(sys.argv) > 1 else 'plain'
if FLAVOUR not in ('plain', 'store-ro', 'store-rw'): sys.exit(f'unknown flavour {FLAVOUR}')

# 1. The gate, on this machine: the read-only list (both builds) and, with Y700_UFS_DATA_WRITES=1, the write window; the Data partition check.
OUT.mkdir(parents=True, exist_ok=True)
for writes in (0, 1):
    gt = OUT / f'Y700Ufs-gate_test{writes}'
    run(LLVM + 'clang++', '-std=c++17', '-O1', '-Wall', '-Wextra', '-Werror', f'-DY700_UFS_DATA_WRITES={writes}', '-I', HERE, HERE / 'tests/gate_test.cpp', '-o', gt)
    r = subprocess.run([str(gt)], capture_output=True, text=True); print(r.stdout.strip())
    if r.returncode: sys.exit('gate_test failed')
pt = OUT / 'Y700Ufs-gpt_test'
run(LLVM + 'clang++', '-std=c++17', '-O1', '-Wall', '-Wextra', '-Werror', '-I', HERE, HERE / 'tests/gpt_test.cpp', '-o', pt)
r = subprocess.run([str(pt)], capture_output=True, text=True); print(r.stdout.strip())
if r.returncode: sys.exit('gpt_test failed')
mt = OUT / 'Y700Ufs-manifest_test'                # the SHNGROOT manifest parser (Y700RoManifest.h)
run(LLVM + 'clang++', '-std=c++17', '-O1', '-Wall', '-Wextra', '-Werror', '-I', HERE, HERE / 'tests/manifest_test.cpp', '-o', mt)
r = subprocess.run([str(mt)], capture_output=True, text=True); print(r.stdout.strip())
if r.returncode: sys.exit('manifest_test failed')

ref.sdk_headers()
if FLAVOUR != 'plain':                            # W1: the store builds compile and get their own audit there; K4's audits 3-5 below run for them too
    exec(compile((HERE / 'compile_store.py').read_text(), str(HERE / 'compile_store.py'), 'exec'))
else:
  NAME = 'Y700Ufs'
  SOURCES = ['Y700Ufs.cpp', 'Y700UfsProbe.cpp', 'Y700UfsRead.cpp', 'Y700RoBlock.cpp', 'Y700RoVirtio.cpp', 'Y700CpuClock.cpp']
  OSX = ['U:TARGET_OS_OSX', 'TARGET_OS_OSX=1']    # IOStorageFamily's ABI, as drivers/Desktop/compile.py: else 35 vtable slots of IOBlockStorageDevice differ
  ref.compile_driver('Y700Ufs', [HERE / s for s in SOURCES], [HERE, ref.INCLUDE, Path('/build/builder/out/x12377/xnu-m/osfmk')], OSX,
                     descriptor=HERE / 'Y700Ufs.json', destination=OUT)
  d = OUT / 'Y700Ufs.json'; spec = json.loads(d.read_text()); spec['objects'] = 'Y700Ufs/objects.json'; d.write_text(json.dumps(spec, indent=2) + '\n')
  lst = OUT / 'Y700Ufs/objects.json'; lst.write_text(json.dumps([Path(p).name for p in json.loads(lst.read_text())], indent=1) + '\n')

  # 2. Instructions and names.
  FORBIDDEN = re.compile(r'write(?!combine)|unmap|synchron|synccache|sync_?cache|format|purge|erase|rpmb|discard|trim|spmi|pmic|regulator|gpio|'
                         r'armcpu_spi|interrupt|startstop|start_stop|wakeup?device', re.I)
  for o in sorted((OUT / 'Y700Ufs').glob('*.o')):
      code = run(LLVM + 'llvm-objdump', '-d', '--no-show-raw-insn', o)
      if bad := [l for l in code.splitlines() if l.split()[1:2] in (['smc'], ['hvc'])]: sys.exit(f'{o.name}: {bad[0]}')
      if o.stem in ('glue', 'NativeKextGlue') or o.stem not in [Path(s).stem for s in SOURCES]: continue
      # Our class's vtable names every virtual method of IOService (registerInterrupt and so on); inherited, never called. Those of the base
      # classes are exempt from the name check, everything else (our own symbols and every other call) is not.
      names = [l.split(None, 2)[-1] for l in (run(LLVM + 'llvm-nm', '-C', o) + run(LLVM + 'llvm-nm', o)).splitlines()]
      inherited = re.compile(r'^(IOService|IORegistryEntry|OSObject|OSMetaClassBase)::|^__ZNK?(9IOService|15IORegistryEntry|8OSObject|15OSMetaClassBase)')
      # The block layer's own IOBlockStorageDevice overrides carry such names: they refuse (checked in its source below), and writeBytes copies a
      # read into the caller's memory. Nothing else is exempt.
      refusing = re.compile(r'Y700RoBlock::(doAsyncReadWrite|doFormatMedia|doGetFormatCapacities|doSynchronizeCache|doSynchronize|doUnmap|getWriteCacheState|'
                            r'setWriteCacheState|reportWriteProtection)|__ZNK?11Y700RoBlock\d+(doAsyncReadWrite|doFormatMedia|doGetFormatCapacities|doSynchronizeCache|doSynchronize|'
                            r'doUnmap|getWriteCacheState|setWriteCacheState|reportWriteProtection)|IOMemoryDescriptor::writeBytes|__ZN18IOMemoryDescriptor10writeBytes|'
                            r'IOBlockStorageDevice::|__ZNK?20IOBlockStorageDevice') if o.stem == 'Y700RoBlock' else None
      if bad := sorted({n for n in names if FORBIDDEN.search(n) and not inherited.search(n) and not (refusing and refusing.search(n))}):
          sys.exit(f'{o.name}: forbidden names: {bad}')
  print('ok   Y700Ufs: no smc/hvc, no write/unmap/sync/format/purge/RPMB/PMIC/SPMI/GPIO/interrupt names')

# 3. The probe object.
probe = OUT / NAME / 'Y700UfsProbe.o'
PROBE_CALLS = re.compile(r'^(_IOLog|__ZN14IODeviceMemory9withRange\w*|__ZN18IOMemoryDescriptor3map\w*|__ZNK11IOMemoryMap17getVirtualAddress\w*|'
                         r'__ZN11IOMemoryMap17getVirtualAddress\w*|__ZNK8OSObject7release\w*|__ZN8OSObject7release\w*|___stack_chk_\w+)$')
used = run(LLVM + 'llvm-nm', '-u', '-j', probe).split()
if bad := [s for s in used if not PROBE_CALLS.match(s)]: sys.exit(f'Y700UfsProbe.o calls what the probe may not: {bad}')
stores, fn = 0, '?'
STORE = re.compile(r'^\s*[0-9a-f]+:\s+(st[a-z0-9]*)\s+(.*)$')
for line in run(LLVM + 'llvm-objdump', '-d', '--no-show-raw-insn', probe).splitlines():
    if m := re.match(r'^[0-9a-f]+ <(.*)>:', line): fn = m.group(1); continue
    if not (m := STORE.match(line)): continue
    stores += 1; base = re.search(r'\[(\w+)', m.group(2))
    if not base or base.group(1) not in ('sp', 'x29'): sys.exit(f'Y700UfsProbe.o: a store not to the stack in {fn}: {line.strip()}')
print(f'ok   Y700UfsProbe.o: {stores} stores, all to the stack (sp/x29); calls only {sorted(set(used))}')

# 3b. The CPU clock estimate (y700-cpu-mhz): no device at all. It calls only the scheduler, the timer, the log and the boot arguments, and
# has no instruction that reaches a system register other than the timer's (mrs of cntvct/cntpct comes from mach_absolute_time, not here).
clock = OUT / NAME / 'Y700CpuClock.o'
CLOCK_CALLS = re.compile(r'^(_IOLog|_IOSleep|_thread_bind|_thread_block|_cpu_to_processor|_processor_info|_ml_get_topology_info|_mach_absolute_time|'
                         r'_absolutetime_to_nanoseconds|_kernel_thread_start|_thread_deallocate|_thread_terminate|_current_thread|_PE_parse_boot_argn|'
                         r'_cpu_number|_OSCompareAndSwap|___stack_chk_\w+)$')
used = run(LLVM + 'llvm-nm', '-u', '-j', clock).split()
if bad := [s for s in used if not CLOCK_CALLS.match(s)]: sys.exit(f'Y700CpuClock.o calls what it may not: {bad}')
if bad := [l for l in run(LLVM + 'llvm-objdump', '-d', '--no-show-raw-insn', clock).splitlines() if re.search(r'\s(msr|mrs|sys|sysl|dc|ic|tlbi|at)\s', l)]:
    sys.exit(f'Y700CpuClock.o: a system instruction: {bad[0].strip()}')
print(f'ok   Y700CpuClock.o: no system register, no device; calls only {sorted(set(used))}')

# 4. The read mode's source.
src = (HERE / 'Y700UfsRead.cpp').read_text()
raw = re.findall(r'reinterpret_cast<volatile uint32_t \*> \(gHost\.hc \+ offset\) = ', src)
if len(raw) != 1: sys.exit(f'Y700UfsRead.cpp: {len(raw)} raw controller stores, want exactly 1 (hcSet)')
if src.count('HcUse::Doorbell') != 1: sys.exit('Y700UfsRead.cpp: the doorbell must be rung in exactly one place')
body = src[src.index('IOReturn submit ('):]; body = body[:body.index('\n}\n')]
if 'HcUse::Doorbell' not in body or body.index('gateCommand (') > body.index('HcUse::Doorbell'): sys.exit('Y700UfsRead.cpp: the doorbell is not after gateCommand in submit()')
if re.search(r'IOMapReadOnly', (HERE / 'Y700UfsProbe.cpp').read_text()) is None: sys.exit('Y700UfsProbe.cpp: windows are not mapped read-only')
# The one wake (y700-ufs-wake=1): START STOP UNIT exists only as kWakeCdb in Y700UfsGate.h; the read mode has no CDB of its own with 0x1b.
if re.search(r'0x1[bB]\b', src): sys.exit('Y700UfsRead.cpp: a 0x1b literal (START STOP UNIT); use kWakeCdb')
if src.count('kWakeCdb') != 1: sys.exit('Y700UfsRead.cpp: kWakeCdb must be sent from exactly one place')
print('ok   Y700UfsRead.cpp: one controller store (hcSet, gateHcSet), one doorbell (submit, after gateCommand), one wake (kWakeCdb)')

# 5. The read-only block layer: the transport has only a read; every write-side override refuses; a write is refused before any transport call.
hdr = (HERE / 'Y700RoBlock.h').read_text(); st = hdr[hdr.index('struct Y700RoTransport'):]; st = st[:st.index('};')]
if re.search(r'(?i)write|sync|unmap|erase', st): sys.exit('Y700RoBlock.h: the transport has more than a read')
blk = (HERE / 'Y700RoBlock.cpp').read_text()
for fn in ('doFormatMedia (UInt64)', 'doSynchronizeCache ()', 'doSynchronize (UInt64, UInt64, IOOptionBits)',
           'doUnmap (IOBlockStorageDeviceExtent *, UInt32, IOStorageUnmapOptions)', 'setWriteCacheState (bool)'):
    if not re.search(re.escape(fn) + r' override \{ return kIOReturnNotWritable; \}', blk): sys.exit(f'Y700RoBlock.cpp: {fn} does not refuse')
if not re.search(r'reportWriteProtection \(bool \*value\) override \{ \*value = true;', blk): sys.exit('Y700RoBlock.cpp: not write-protected')
rw = blk[blk.index('IOReturn Y700RoBlock::doAsyncReadWrite'):]
if rw.index('getDirection () != kIODirectionIn) return kIOReturnNotWritable') > rw.index('transport.read'): sys.exit('Y700RoBlock.cpp: a write could reach the transport')
vio = (HERE / 'Y700RoVirtio.cpp').read_text()
if 'constexpr uint32_t kVirtioBlkTIn = 0;' not in vio or len(re.findall(r'\*request = \{', vio)) != 1 or '*request = { kVirtioBlkTIn, 0, sector };' not in vio:
    sys.exit('Y700RoVirtio.cpp: a virtio request other than VIRTIO_BLK_T_IN')
print('ok   Y700RoBlock: the transport only reads; format/sync/unmap/write cache refused; write-protected; writes refused before the transport; virtio only VIRTIO_BLK_T_IN')
