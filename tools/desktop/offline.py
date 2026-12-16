#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""offline.py: read a subtree of an APFS image without mounting it (task K1).

The OS image's System/Library/Templates/Data/private/var/db/dslocal/nodes/Default is a directory of mode 0600: on a mount that is not
root's, even with noowners, nobody can search it. Reference A reads and copies it as root (image/apfs_macos.py). Without sudo it is
read here with C's offline reader (tools/basesystem/unpack.py): its files' bytes, modes and owners, as a tar archive or as a dict."""
import io, stat, struct, tarfile
from pathlib import Path
import owners
apfs = owners.apfs
B = 4096


def entries(image, prefix):
    """(relative path, mode, uid, gid, bytes or link target or None) for PREFIX and everything below it, parents first."""
    (dirents, children, inodes, xattrs, fext, extents), names, _ = owners.load(image)
    root = apfs._resolve_apfs_path(dirents, prefix)
    f = open(image, 'rb')

    def stream(sid, size):
        out = b''.join((f.seek(p * B), f.read(n))[1] for _, n, p in sorted(fext.get(sid, []) or extents.get(sid, [])))
        return out[:size] if size is not None else out

    def content(ino):
        priv, mode, _, _, size = inodes[ino]
        if stat.S_ISLNK(mode):
            return xattrs[(ino, 'com.apple.fs.symlink')][1].rstrip(b'\0').decode()
        if not stat.S_ISREG(mode):
            return None
        if (ino, 'com.apple.decmpfs') in xattrs:
            rsrc = None
            if (ino, 'com.apple.ResourceFork') in xattrs:
                fl, data = xattrs[(ino, 'com.apple.ResourceFork')]
                rsrc = data if fl & 2 else stream(*struct.unpack_from('<QQ', data, 0))
            return apfs._decompress_decmpfs(xattrs[(ino, 'com.apple.decmpfs')][1], rsrc)
        return stream(priv, size)

    out, stack = [], [(root, '')]
    while stack:
        ino, rel = stack.pop(0)
        _, mode, uid, gid, _ = inodes[ino]
        out.append((rel, mode, uid, gid, content(ino)))
        if stat.S_ISDIR(mode):
            stack += [(c, f'{rel}/{n}'.lstrip('/')) for n, c in sorted(children.get(ino, []))]
    f.close()
    return out


def files(image, prefix):
    """{relative path: bytes} of the regular files below PREFIX."""
    return {rel: data for rel, mode, _, _, data in entries(image, prefix) if stat.S_ISREG(mode)}


def tar(image, prefix, dest, path):
    """A tar archive of PREFIX's subtree, its members named DEST/relative path, with the image's owners and modes, except that
    directories are at least 0700: the build still writes into them (the seed's account); owners.py gives them their own modes."""
    with tarfile.open(path, 'w') as t:
        for rel, mode, uid, gid, data in entries(image, prefix):
            m = tarfile.TarInfo(f'{dest}/{rel}'.rstrip('/'))
            m.mode, m.uid, m.gid = stat.S_IMODE(mode), uid, gid
            if stat.S_ISDIR(mode):
                m.type = tarfile.DIRTYPE; m.mode |= 0o700; t.addfile(m)
            elif stat.S_ISLNK(mode):
                m.type, m.linkname = tarfile.SYMTYPE, data; t.addfile(m)
            elif stat.S_ISREG(mode):
                m.size = len(data); t.addfile(m, io.BytesIO(data))
    return path
