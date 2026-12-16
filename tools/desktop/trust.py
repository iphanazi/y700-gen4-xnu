#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""trust.py: the desktop's trust cache bundle (task K1): Apple's three trust caches of 26C5035r and one module of our own programs.

  trust.py APPLE_DIR OUT.tc [MACH-O or directory ...]

Apple's part is reference A's image/apple_trust.py (StaticTrustCache = OS, Cryptex1 SystemTrustCache, Cryptex1 AppTrustCache, IM4P
payloads of version 2); our module (NativeSoftMetal and the like) is C's build_trust_bundle (tools/basesystem/unpack.py), which puts
it first. The loader hands the bundle to the kernel as /chosen/memory-map TrustCache."""
import struct, sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent)); sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'basesystem'))
from apple_trust import field   # noqa: E402
import unpack                   # noqa: E402

FILES = (('141-22233-021.dmg.aea.trustcache', b'trst'), ('141-22145-021.dmg.aea.trustcache', b'trcs'), ('141-22106-021.dmg.trustcache', b'trca'))


def apple(directory):
    modules = []
    for name, kind in FILES:
        raw = (Path(directory) / name).read_bytes()
        seq, end = field(raw, 0, 0x30); magic, pos = field(seq, 0, 0x16); k, pos = field(seq, pos, 0x16); _, pos = field(seq, pos, 0x16)
        data, _ = field(seq, pos, 4)
        version, _, count = struct.unpack_from('<I16sI', data)
        if end != len(raw) or (magic, k) != (b'IM4P', kind) or version != 2 or len(data) != 24 + count * 24:
            sys.exit(f'{name}: not a version 2 trust cache of kind {kind}')
        print(f'{name}: {count} programs')
        modules.append(data)
    offsets, at = [], 4 + 4 * len(modules)
    for m in modules:
        offsets.append(at); at += len(m)
    return struct.pack(f'<{len(modules) + 1}I', len(modules), *offsets) + b''.join(modules)


if __name__ == '__main__':
    if len(sys.argv) < 3: sys.exit(__doc__)
    bundle = apple(sys.argv[1])
    extra = [h for p, h in unpack.collect_cdhashes([Path(x) for x in sys.argv[3:]])] if sys.argv[3:] else []
    for h in extra: print('ours', h.hex())
    if extra: bundle = unpack.build_trust_bundle(bundle, extra)
    Path(sys.argv[2]).write_bytes(bundle)
    print(sys.argv[2], len(bundle), 'bytes,', len(unpack.parse_trust_bundle(bundle)), 'modules')
