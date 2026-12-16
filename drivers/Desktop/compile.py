#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile the desktop collection's storage drivers (task K1, emulator only) into /w/out/drivers with reference A's compile step:
NativeVirtioBlock (read-only virtio-mmio disks: the OS and SystemOS images) and NativeRamBlock (the Data volume from the PackedRAMDisk
seed). drivers/Desktop/build.sh runs it in reference A's build container. Never link these into a collection that boots Apple's
RestoreRamDisk or BaseSystem."""
import hashlib, json, subprocess, sys, tomllib
from pathlib import Path
sys.path.insert(0, '/project/tools/build-support'); import drivers as ref
OUT, HERE, WORK = Path('/w/out/drivers'), Path('/w/drivers/Desktop'), Path('/build/builder')
o = tomllib.loads((HERE / 'ORIGIN.toml').read_text())['NativeRamBlock']
if hashlib.sha256(Path(o['file']).read_bytes()).hexdigest() != o['sha256']: sys.exit(f'{o["file"]} is not the version in drivers/Desktop/ORIGIN.toml')
ref.sdk_headers()
OSX = ['U:TARGET_OS_OSX', 'TARGET_OS_OSX=1']    # IOStorageFamily's ABI (the builder's scripts/build-native-ram-block.py): else 35 vtable slots differ
ref.compile_driver('NativeVirtioBlock', [HERE / 'NativeVirtioBlock.cpp'], [HERE, ref.INCLUDE, WORK / 'out/x12377/xnu-m/osfmk'], OSX,
                   descriptor=HERE / 'NativeVirtioBlock.json', destination=OUT)
ref.compile_driver('NativeRamBlock', [Path(o['file']), HERE / 'NativeUfsAbsent.cpp'], [ref.INCLUDE, WORK / 'out/x12377/xnu-m/osfmk'], OSX,
                   descriptor=HERE / 'NativeRamBlock.json', destination=OUT)
# W1 (docs/w1-ufs-data.md section 2): NativeRamBlock again, with NativeUfsStoreBridge.cpp instead of the stub, linked against Y700UfsStoreRO or Y700UfsStoreRW, which provide the
# store interface (reference A's own arrangement: UniXNU-native@2438556 tooling/k27/kext/NativeRamBlock.json with the NativeUfs library). Same
# bundle, same source; the collection lists that hold them pair each with its store build.
for flavour in ('RO', 'RW'):
    ref.compile_driver(f'NativeRamBlockStore{flavour}', [Path(o['file']), HERE / 'NativeUfsStoreBridge.cpp'], [ref.INCLUDE, WORK / 'out/x12377/xnu-m/osfmk', HERE.parent / 'Y700Ufs'], OSX,
                       descriptor=HERE / f'NativeRamBlockStore{flavour}.json', destination=OUT)
for name in ('NativeVirtioBlock', 'NativeRamBlock', 'NativeRamBlockStoreRO', 'NativeRamBlockStoreRW'):        # objects relative to OUT, as mkcollection.py --native wants (Y700Services does the same)
    d = OUT / f'{name}.json'; spec = json.loads(d.read_text()); spec['objects'] = f'{name}/objects.json'; d.write_text(json.dumps(spec, indent=2) + '\n')
    lst = OUT / name / 'objects.json'; lst.write_text(json.dumps([Path(p).name for p in json.loads(lst.read_text())], indent=1) + '\n')
    for obj in sorted((OUT / name).glob('*.o')):
        code = subprocess.run(['/usr/lib/llvm-21/bin/llvm-objdump', '-d', '--no-show-raw-insn', obj], check=True, capture_output=True, text=True).stdout
        if bad := [l for l in code.splitlines() if l.split()[1:2] in (['smc'], ['hvc'])]: sys.exit(f'{obj.name}: {bad[0]}')
print('ok   NativeVirtioBlock, NativeRamBlock, NativeRamBlockStoreRO/RW: no smc/hvc')
