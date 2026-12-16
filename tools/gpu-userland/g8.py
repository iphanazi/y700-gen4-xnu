#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""g8.py: checks for the GPU desktop's delivery (task M1, docs/gpu-userland.md 7). On the Mac, Homebrew python3.14; reads only.

  g8.py verify SYSTEMOS.img BUNDLE   the bundle inside the SystemOS image (System/Library/Extensions) is BUNDLE byte for byte, and both
                                     Mach-O files have the CDHashes of BUNDLE (mounted read-only with K1's apfs_macos.mount_apfs_image)
  g8.py tc TRUST.tc BUNDLE           every CDHash of BUNDLE is in the trust cache bundle (tools/desktop/trust.py's output)
  g8.py pair SEED TRUST.tc TEXT      the line for tools/ufs/desktop-seeds.sha256: SHA-256 of the seed, of the trust cache, then TEXT

verify and tc together are the rule that keeps root2.img and the trust cache from drifting apart: sign once (sign.sh), then build
SystemOS and the trust cache from that one signed bundle, and run both checks before assemble_root.py."""
import hashlib
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(HERE / 'desktop'))
sys.path.insert(0, str(HERE / 'basesystem'))
import apfs_macos      # noqa: E402
import unpack          # noqa: E402

PLACE = 'System/Library/Extensions/NativeAdrenoMetal.bundle'


def files(bundle):
    return sorted(p.relative_to(bundle) for p in bundle.rglob('*') if p.is_file() or p.is_symlink())


def cdhashes(bundle):
    return {p.relative_to(bundle).as_posix(): h for p, h in unpack.collect_cdhashes([bundle])}


def verify(image, bundle):
    want, ok = cdhashes(bundle), True
    with tempfile.TemporaryDirectory(prefix='m1-g8-') as tmp:
        with apfs_macos.mount_apfs_image(image, Path(tmp) / 'mnt') as mnt:
            inside = mnt / PLACE
            if not inside.is_dir():
                sys.exit(f'{image}: no {PLACE}')
            if files(inside) != files(bundle):
                print(f'file lists differ: {sorted(set(files(inside)) ^ set(files(bundle)))}'); ok = False
            for rel in files(bundle):
                same = (inside / rel).is_file() and (inside / rel).read_bytes() == (bundle / rel).read_bytes()
                mode = oct((inside / rel).stat().st_mode & 0o777) if (inside / rel).exists() else '-'
                print(f'{"same" if same else "DIFF"} {mode} {rel}'); ok &= same
            got = cdhashes(inside)
    for rel, h in sorted(want.items()):
        print(f'{"ok  " if got.get(rel) == h else "DIFF"} cdhash {h.hex()} {rel}'); ok &= got.get(rel) == h
    print('OK' if ok else 'FAILED')
    return ok


def tc(trust, bundle):
    raw = Path(trust).read_bytes()
    have = {h for _, _, hashes in unpack.parse_trust_bundle(raw) for h in hashes}
    ok = True
    for rel, h in sorted(cdhashes(bundle).items()):
        print(f'{"ok  " if h in have else "MISSING"} {h.hex()} {rel}'); ok &= h in have
    print('OK' if ok else 'FAILED')
    return ok


def pair(seed, trust, text):
    d = [hashlib.file_digest(open(p, 'rb'), 'sha256').hexdigest() for p in (seed, trust)]
    print(f'{d[0]} {d[1]} {text}')
    return True


if __name__ == '__main__':
    if len(sys.argv) < 4 or sys.argv[1] not in ('verify', 'tc', 'pair'):
        sys.exit(__doc__)
    cmd, *args = sys.argv[1:]
    if cmd == 'pair':
        ok = pair(args[0], args[1], ' '.join(args[2:]))
    else:
        ok = {'verify': verify, 'tc': tc}[cmd](Path(args[0]), Path(args[1]).resolve())
    sys.exit(0 if ok else 1)
