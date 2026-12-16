#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile the pure-software Y700Services kexts (Y700NullEthernet, Y700SoftwareAES, Y700KeyStore)
into /w/out/drivers using reference A's build container and compiler wrapper, then audit every
resulting Mach-O object file to prove zero hardware/MMIO/hypervisor/storage accesses."""
import json
import re
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, '/project/tools/build-support')
import drivers as ref

OUT = Path('/w/out/drivers')
HERE = Path('/w/drivers/Y700Services')

# Ensure IOKit/network and SDK headers are staged in ref.INCLUDE
ref.sdk_headers()

ref.compile_driver(
    'Y700NullEthernet',
    [HERE / 'Y700NullEthernet.cpp'],
    includes=[ref.INCLUDE],
    descriptor=HERE / 'Y700NullEthernet.json',
    destination=OUT,
)

ref.compile_driver(
    'Y700SoftwareAES',
    [HERE / 'Y700SoftwareAES.cpp'],
    includes=[HERE, ref.INCLUDE],
    defines=['NATIVE_AES_DARWIN26=1'],
    descriptor=HERE / 'Y700SoftwareAES.json',
    destination=OUT,
)

ref.compile_driver(
    'Y700KeyStore',
    [HERE / 'Y700KeyStore.cpp', HERE / 'Y700SepStandIn.cpp'],
    includes=[ref.INCLUDE],
    descriptor=HERE / 'Y700KeyStore.json',
    destination=OUT,
)

# Normalize descriptor "objects" paths to be relative to OUT (matching mkcollection.py --native convention)
for name in ('Y700NullEthernet', 'Y700SoftwareAES', 'Y700KeyStore'):
    desc_path = OUT / f'{name}.json'
    spec = json.loads(desc_path.read_text())
    spec['objects'] = f'{name}/objects.json'
    obj_list_path = OUT / name / 'objects.json'
    objs = [Path(p).name for p in json.loads(obj_list_path.read_text())]
    obj_list_path.write_text(json.dumps(objs, indent=1) + '\n')
    desc_path.write_text(json.dumps(spec, indent=2) + '\n')

# Safety audit on all compiled Y700Services objects:
# 1) No physical MMIO, PMIC, hypervisor/SMC, storage, backlight, touch, or audio references.
FORBIDDEN_SYMS = (
    'IODeviceMemory', 'IOMappedRead', 'IOMappedWrite', 'ml_', 'pmap_',
    'IOBlockStorage', 'IOStorage', 'IOMedia', 'AppleSEPManager',
    'serviceMatching', 'nameMatching', 'resourceMatching', 'propertyMatching',
    'registryEntryIDMatching', 'MatchingService', 'MatchingNotification',
    'installNotification', 'waitForService', 'IORegistryIterator',
)

# 2) Source check: every IORegistryEntry::fromPath call may ONLY query "/chosen" (read-only DT identity).
for cpp in sorted(HERE.glob('*.cpp')):
    src = cpp.read_text()
    for m in re.finditer(r'fromPath\s*\(([^)]*)\)', src):
        if '"/chosen"' not in m.group(1):
            sys.exit(f'{cpp.name}: unexpected fromPath argument: {m.group(0)}')

# 3) Object symbol & disassembly check (no smc/hvc instructions, no forbidden symbols).
for name in ('Y700NullEthernet', 'Y700SoftwareAES', 'Y700KeyStore'):
    for o in sorted((OUT / name).glob('*.o')):
        used = subprocess.run(
            ['/usr/lib/llvm-21/bin/llvm-nm', '-u', '-j', o],
            check=True, capture_output=True, text=True,
        ).stdout.split()
        bad = [s for s in used if any(x in s for x in FORBIDDEN_SYMS)]
        if bad:
            sys.exit(f'{o}: forbidden undefined symbol(s): {bad}')
        code = subprocess.run(
            ['/usr/lib/llvm-21/bin/llvm-objdump', '-d', '--no-show-raw-insn', o],
            check=True, capture_output=True, text=True,
        ).stdout
        bad_insns = [l for l in code.splitlines() if l.split()[1:2] in (['smc'], ['hvc'])]
        if bad_insns:
            sys.exit(f'{o}: forbidden instruction: {bad_insns[0]}')

print('ok   Y700Services object safety audit passed (0 forbidden symbols, 0 smc/hvc, only /chosen DT reads)')
