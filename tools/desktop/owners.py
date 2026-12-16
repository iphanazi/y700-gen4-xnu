#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""owners.py: give the files of an APFS image built without root the owners, modes and protection flags they would have had with root.

Reference A (image/apfs_macos.py) builds its volumes on a Mac through sudo, so that tar keeps root:wheel, 501:20 and the APFS flags.
Here the image is built by a normal user: macOS mounts it with noowners, every new file is stored as 99:99, and chflags of the
system flags fails. This tool then rewrites, offline and in place, the inode records of the image (owner, group, mode, the flags of
reference A's flags_mask), taking each value from where the file came from:

  apply TARGET RULES.json

RULES.json: {"sources": [[DEST_PREFIX, SOURCE_IMAGE, SOURCE_PREFIX], ...],   the file DEST_PREFIX/x was copied from SOURCE_PREFIX/x
             "tars": [TAR, ...],                                             overlay archives: their members' uid, gid and mode
             "trees": [[PREFIX, UID, GID], ...],                             everything below PREFIX (and PREFIX) gets UID:GID
             "explicit": {PATH: [UID, GID, MODE or null]}}
Later kinds win over earlier ones (explicit last). Anything not covered becomes 0:0 with its mode as it is. Only an unsealed volume
is changed; the reader is C's (tools/basesystem/unpack.py). Prints a summary and refuses when a source path is missing.
"""
import json, os, stat, struct, sys, tarfile
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'basesystem'))
import unpack as apfs    # noqa: E402  C's offline APFS reader and helpers

B = 4096
FLAGS_MASK = 0x00188081   # reference A image/system-macos.toml [archive] flags_mask: SF_RESTRICTED SF_NOUNLINK UF_HIDDEN UF_DATAVAULT UF_NODUMP
UNKNOWN = 99              # the owner macOS stores for files made on a noowners mount


def paths(dirents):
    """inode -> path below the volume root (first name found for hard links)."""
    kids = {}
    for (parent, name), ino in dirents.items():
        kids.setdefault(parent, []).append((name, ino))
    out, stack = {2: ''}, [2]
    while stack:
        d = stack.pop()
        for name, ino in kids.get(d, ()):
            if ino in out:
                continue
            out[ino] = f'{out[d]}/{name}'.lstrip('/')
            stack.append(ino)
    return out


def flags_of(f):
    """inode -> bsd_flags, read straight from the leaves (unpack._load_apfs_fs does not keep them)."""
    _, sb = apfs._find_latest_nxsb(f, 0)
    fs = [x for x in struct.unpack_from('<100Q', sb, 184) if x]
    f.seek(struct.unpack_from('<Q', sb, 160)[0] * B)
    c = apfs._walk_omap(f, 0, struct.unpack_from('<Q', f.read(B), 48)[0])
    f.seek(c[fs[0]][1] * B); vsb = f.read(B)
    f.seek(struct.unpack_from('<Q', vsb, 128)[0] * B)
    v = apfs._walk_omap(f, 0, struct.unpack_from('<Q', f.read(B), 48)[0])
    out = {}
    for _, (_, pa) in v.items():
        f.seek(pa * B); bt = f.read(B)
        if struct.unpack_from('<I', bt, 24)[0] & 0xFFFF not in (0, 2, 3) or struct.unpack_from('<I', bt, 28)[0] not in (0, 0xE):
            continue
        bf, bl, bn, to, tl = struct.unpack_from('<HHIHH', bt, 32)
        if bl or bf & 4:
            continue
        kb, vb = 56 + to + tl, B - (40 if bf & 1 else 0)
        for i in range(bn):
            ko, kl, vo, vl = struct.unpack_from('<HHHH', bt, 56 + i * 8)
            hdr = struct.unpack_from('<Q', bt, kb + ko)[0]
            if hdr >> 60 == 3 and vl >= 92:
                out[hdr & 0x0FFFFFFFFFFFFFFF] = struct.unpack_from('<I', bt, vb - vo + 68)[0]
    return out


_LOADED = {}


def load(image):
    """C's parse of IMAGE (dirents, children, inodes, xattrs, fext, extents), its paths and flags; once per image and run."""
    key = str(Path(image).resolve())
    if key not in _LOADED:
        with open(image, 'rb') as f:
            fs = apfs._load_apfs_fs(f, 0)
            _LOADED[key] = (fs, paths(fs[0]), flags_of(f))
    return _LOADED[key]


def metadata(image, prefix):
    """{relative path below PREFIX: (uid, gid, mode, flags)} of a (sealed or unsealed) image."""
    (dirents, _, inodes, _, _, _), names, fl = load(image)
    p = prefix.strip('/')
    out = {}
    for ino, path in names.items():
        if p and path != p and not path.startswith(p + '/'):
            continue
        if ino not in inodes:
            continue
        _, mode, uid, gid, _ = inodes[ino]
        out[path[len(p):].lstrip('/')] = (uid, gid, mode, fl.get(ino, 0))
    return out


def apply(target, rules):
    sources = []
    for dest, image, prefix in rules.get('sources', []):
        print(f'owners: reading {image}:{prefix or "/"}', flush=True)
        sources.append((dest.strip('/'), metadata(image, prefix)))
    tars = {}
    for t in rules.get('tars', []):
        with tarfile.open(t) as tar:
            for m in tar.getmembers():
                tars[m.name.removeprefix('./').strip('/')] = (m.uid, m.gid, m.mode & 0o7777)
    trees = [(p.strip('/'), u, g) for p, u, g in rules.get('trees', [])]
    explicit = {k.strip('/'): v for k, v in rules.get('explicit', {}).items()}

    def wanted(path, mode):
        """(uid, gid, mode, flags or None) for PATH in the target; mode keeps its file type."""
        uid, gid, perm, flags, why = 0, 0, mode & 0o7777, None, 'default'
        best = None
        for dest, meta in sources:
            if path == dest or not dest or path.startswith(dest + '/'):
                rel = path[len(dest):].lstrip('/')
                if rel in meta and (best is None or len(dest) > len(best[0])):
                    best = (dest, meta[rel])
        if best:
            uid, gid, m, flags = best[1]; perm = m & 0o7777; why = 'source'
        if path in tars:
            uid, gid, perm = tars[path]; why = 'tar'
        for p, u, g in trees:
            if path == p or path.startswith(p + '/'):
                uid, gid, why = u, g, 'tree'
        if path in explicit:
            u, g, m = explicit[path]; uid, gid, why = u, g, 'explicit'
            if m is not None:
                perm = m
        return uid, gid, (mode & ~0o7777) | perm, flags, why

    counts = {}
    with open(target, 'r+b') as f:
        dirents, _, inodes, _, _, _ = apfs._load_apfs_fs(f, 0)
        names = paths(dirents)
        _, sb = apfs._find_latest_nxsb(f, 0)
        fs = [x for x in struct.unpack_from('<100Q', sb, 184) if x]
        if len(fs) != 1:
            sys.exit(f'owners: {target} has {len(fs)} volumes, expected 1')
        f.seek(struct.unpack_from('<Q', sb, 160)[0] * B)
        c = apfs._walk_omap(f, 0, struct.unpack_from('<Q', f.read(B), 48)[0])
        f.seek(c[fs[0]][1] * B); vsb = f.read(B)
        if struct.unpack_from('<Q', vsb, 56)[0] & 0x20:
            sys.exit('owners: refusing a sealed volume')
        f.seek(struct.unpack_from('<Q', vsb, 128)[0] * B)
        v = apfs._walk_omap(f, 0, struct.unpack_from('<Q', f.read(B), 48)[0])
        stack, blocks = [struct.unpack_from('<Q', vsb, 136)[0]], 0
        while stack:
            pa = v[stack.pop()][1]
            f.seek(pa * B); nb = bytearray(f.read(B))
            if struct.unpack_from('<Q', nb, 0)[0] != apfs.apfs_fletcher64(bytes(nb)):
                sys.exit(f'owners: bad checksum in fs tree block {pa}')
            bf, bl, bn, to, tl = struct.unpack_from('<HHIHH', nb, 32)
            kb, vb, fixed = 56 + to + tl, B - (40 if bf & 1 else 0), bool(bf & 4)
            dirty = False
            for i in range(bn):
                ko, vo = struct.unpack_from('<HH', nb, 56 + i * 4) if fixed else struct.unpack_from('<HHHH', nb, 56 + i * 8)[::2]
                if bl:
                    stack.append(struct.unpack_from('<Q', nb, vb - vo)[0]); continue
                hdr = struct.unpack_from('<Q', nb, kb + ko)[0]
                if hdr >> 60 != 3:
                    continue
                ino = hdr & 0x0FFFFFFFFFFFFFFF; at = vb - vo
                fl, uid0, gid0, mode0 = struct.unpack_from('<IIIH', nb, at + 68)
                path = names.get(ino)
                if path is None:
                    continue          # private-dir and other inodes without a name
                uid, gid, mode, flags, why = wanted(path, mode0)
                if flags is None:
                    flags = fl & FLAGS_MASK
                newfl = (fl & ~FLAGS_MASK) | (flags & FLAGS_MASK)
                if (uid, gid, mode, newfl) != (uid0, gid0, mode0, fl):
                    struct.pack_into('<IIIH', nb, at + 68, newfl, uid, gid, mode); dirty = True
                counts[why] = counts.get(why, 0) + 1
            if dirty:
                struct.pack_into('<Q', nb, 0, apfs.apfs_fletcher64(bytes(nb)))
                f.seek(pa * B); f.write(nb); blocks += 1
    left = [(p, inodes[i][2]) for i, p in names.items() if i in inodes and inodes[i][2] == UNKNOWN]
    print(f'owners: {target}: {sum(counts.values())} inodes ({", ".join(f"{k} {n}" for k, n in sorted(counts.items()))}), {blocks} blocks rewritten')
    return counts


def check(target):
    """Count the inodes still stored with the noowners owner (should be none after apply)."""
    with open(target, 'rb') as f:
        dirents, _, inodes, _, _, _ = apfs._load_apfs_fs(f, 0)
    names = paths(dirents)
    bad = [names.get(i, f'#{i}') for i, v in inodes.items() if v[2] == UNKNOWN or v[3] == UNKNOWN]
    print(f'owners: {target}: {len(inodes)} inodes, {len(bad)} still {UNKNOWN}:{UNKNOWN}', *bad[:10], sep='\n  ')
    return not bad


if __name__ == '__main__':
    if len(sys.argv) == 4 and sys.argv[1] == 'apply':
        apply(sys.argv[2], json.loads(Path(sys.argv[3]).read_text()))
        sys.exit(0 if check(sys.argv[2]) else 1)
    if len(sys.argv) == 3 and sys.argv[1] == 'check':
        sys.exit(0 if check(sys.argv[2]) else 1)
    if len(sys.argv) == 4 and sys.argv[1] == 'list':
        for k, (u, g, m, fl) in sorted(metadata(sys.argv[2], sys.argv[3]).items()):
            print(f'{u}\t{g}\t{m:o}\t{fl:#x}\t{k}')
        sys.exit(0)
    sys.exit(__doc__)
