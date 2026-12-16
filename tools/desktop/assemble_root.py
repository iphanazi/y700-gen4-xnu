# SPDX-License-Identifier: BSD-2-Clause-Patent
# Ported from yzddmr6/onepluspad-2pro-macos@403128f:image/assemble_root.py (byte for byte the same at 2dc0253). The rules are unchanged: a 4 KiB
# little-endian SHNGROOT v1 manifest, OS at 1 MiB, SystemOS at the next MiB boundary, whole zero 8 MiB pieces left as holes, the OS window's
# SHA-256 must equal the pin's plain_sha256. Y700 changes, marked "Y700:": the pin file is an argument (this repository has no pins/; the
# build host's is the reference's own, onepluspad-2pro-macos/pins/apple.lock.toml), an existing root.img or root.json is never replaced (checked
# first, and the results are published with link(), which refuses an existing name), and the result is printed.
"""Assemble the two APFS windows and their little-endian SHNGROOT v1 manifest (docs/tablet-desktop.md, step F).

  assemble_root.py --lock PINS.toml OS.dmg systemos.img OUTDIR      -> OUTDIR/root.img and OUTDIR/root.json"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import struct
import tempfile
import tomllib

MIB = 1 << 20


def assemble(os_image, systemos, outdir, lock):
    pin, = (m for m in tomllib.loads(lock.read_text())['member'] if m['component'] == 'OS')
    entries = []
    cursor = MIB
    header = bytearray(4096)
    outdir.mkdir(parents=True, exist_ok=True)
    for name in ('root.img', 'root.json'):                                      # Y700: never replace an earlier result silently
        if (outdir / name).exists():
            raise ValueError(f'{outdir / name} exists: move it away first')
    with tempfile.TemporaryDirectory(dir=outdir) as tmp:
        image = Path(tmp) / 'root.img'
        with image.open('wb') as dest:
            for name, path in [('OS', os_image), ('SystemOS', systemos)]:
                offset = cursor
                digest = hashlib.sha256()
                dest.seek(offset)
                with path.open('rb') as src:
                    start = src.read(4096)
                    if start[32:36] != b'NXSB':
                        raise ValueError(f'{name}: missing APFS container')
                    src.seek(0)
                    zero = bytes(8 * MIB)
                    while block := src.read(len(zero)):
                        digest.update(block)
                        if block == zero:
                            dest.seek(len(block), 1)
                        else:
                            dest.write(block)
                size = dest.tell() - offset
                if size % 4096 or (name == 'OS' and digest.hexdigest() != pin['plain_sha256']):
                    raise ValueError(f'{name}: invalid window size or digest')
                struct.pack_into('<32sQQII32s40x', header, 24 + 128 * len(entries), name.encode(),
                                 offset, size, 512, 1, digest.digest())
                entries.append(dict(name=name, offset=offset, size=size, sha256=digest.hexdigest()))
                cursor += (size + MIB - 1) // MIB * MIB
            struct.pack_into('<8sIIQ', header, 0, b'SHNGROOT', 1, len(entries), cursor)
            header[-32:] = hashlib.sha256(header[:-32]).digest()
            dest.truncate(cursor)
            dest.seek(0)
            dest.write(header)
        with image.open('rb') as src:
            root_sha = hashlib.file_digest(src, 'sha256').hexdigest()
        record = dict(image_bytes=cursor, image_sha256=root_sha, windows=entries,
                      manifest_sha256=hashlib.sha256(header).hexdigest())
        meta = Path(tmp) / 'root.json'
        meta.write_text(json.dumps(record, indent=2) + '\n')
        image.chmod(0o600)
        os.link(image, outdir / image.name)               # Y700: publish without replacing (fails if one appeared meanwhile)
        try:
            os.link(meta, outdir / meta.name)
        except OSError as e:                              # leave the published image alone (it may no longer be ours to delete)
            raise OSError(f'{outdir / image.name} published, but not {outdir / meta.name}: {e}') from e
        return record


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter, allow_abbrev=False)
    parser.add_argument('--lock', type=Path, required=True, help='Apple pin file with the OS member (plain_sha256)')   # Y700
    for name in ('os_image', 'systemos', 'outdir'):
        parser.add_argument(name, type=Path)
    args = parser.parse_args()
    print(json.dumps(assemble(args.os_image, args.systemos, args.outdir, args.lock), indent=2))   # Y700
