#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""firmware-dir.py (task WM, on the Mac): the Wi-Fi firmware folder for tools/wifi/seed.py --firmware (docs/wifi-macos.md section 6.5).

  python3.14 tools/wifi/firmware-dir.py [--ssh 'ssh -o BatchMode=yes user@build-host'] [--out ~/.cache/y700-wm/firmware]

Reads, over ssh only (nothing is downloaded), the pinned sources of data/y700-wifi-board.toml [[wifi.firmware]] from the build host's
y700-macos/inputs/firmware/y700-wifi-20261213 (the tablet's own LENOVO/elden set, copied there by hand), checks each against its pin
as WF's drivers/Y700Wifi/compile.py does (its board_from_container cuts the board ELF out of board-2.bin; the boot loader pin of
amss20.bin), and writes OUT/<core name> (folder 700, files 600). OUT is vendor firmware: never git, never inside the repository. Prints
names, sizes and the first bytes of the pins only."""
import argparse, hashlib, importlib.util, io, os, shlex, subprocess, sys, tarfile, tomllib
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / 'tools'))
import localenv
INPUT = 'y700-macos/inputs/firmware/y700-wifi-20261213'


def wf_board_from_container():
    spec = importlib.util.spec_from_file_location('y700wifi_compile', REPO / 'drivers/Y700Wifi/compile.py')
    m = importlib.util.module_from_spec(spec); spec.loader.exec_module(m)
    return m.board_from_container


def main() -> int:
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument('--ssh', help='the command that reaches the build host (default: ssh and Y700_BUILD_SSH of tools/local.env)')
    a.add_argument('--out', type=Path, default=Path.home() / '.cache/y700-wm/firmware')
    a.add_argument('--build-root', type=Path, help='absolute work directory on the Linux build host')
    o = a.parse_args()
    if o.build_root and not o.build_root.is_absolute():
        a.error('--build-root must be an absolute path on the build host')
    o.ssh = o.ssh or 'ssh ' + localenv.need('Y700_BUILD_SSH', "ssh's arguments for the build host")
    out = o.out.expanduser().resolve()
    for d in (out, *out.parents):      # no git working tree at all (this checkout, another worktree, any repository)
        if (d / '.git').exists(): sys.exit(f'{out}: inside the git working tree {d}; vendor firmware never goes into one')
    pins = tomllib.loads((REPO / 'data/y700-wifi-board.toml').read_text())['wifi'].get('firmware', [])
    if not pins: sys.exit('data/y700-wifi-board.toml pins no firmware')
    sources = sorted({f['source'] for f in pins})
    folder = shlex.quote(str(o.build_root / Path(INPUT).relative_to('y700-macos'))) if o.build_root else '~/' + shlex.quote(INPUT)
    cmd = 'cd ' + folder + ' && tar cf - ' + ' '.join(shlex.quote(s) for s in sources)
    data = subprocess.run([*shlex.split(o.ssh), cmd], check=True, capture_output=True).stdout
    got = {}
    with tarfile.open(fileobj=io.BytesIO(data)) as t:
        for m in t.getmembers():
            if not m.isfile() or m.name not in sources: sys.exit(f'refused tar member {m.name}')
            got[m.name] = t.extractfile(m).read()
    if set(got) != set(sources): sys.exit('the build host did not send every pinned source')
    cut = wf_board_from_container()
    files = {}
    for f in pins:
        b = got[f['source']]
        if 'container_sha256' in f:
            if hashlib.sha256(b).hexdigest() != f['container_sha256']: sys.exit(f'{f["source"]}: not the pinned board-2.bin')
            b = cut(b, f['board'])
        if len(b) != int(f['size']) or hashlib.sha256(b).hexdigest() != f['sha256']: sys.exit(f'{f["name"]} ({f["source"]}): not the pinned file')
        if 'sbl_sha256' in f and hashlib.sha256(b[:512 * 1024]).hexdigest() != f['sbl_sha256']: sys.exit(f'{f["name"]}: boot loader pin')
        files[f['name']] = b
    if not out.exists(): out.mkdir(mode=0o700, parents=True)
    for q in out.iterdir():
        if q.name not in files: sys.exit(f'{out}: holds {q.name}, which is not a pinned file; use an empty folder')
    os.chmod(out, 0o700)
    for name, b in files.items():
        tmp = out / f'.{name}.{os.getpid()}'
        fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW, 0o600)
        with os.fdopen(fd, 'wb') as w: w.write(b)
        os.replace(tmp, out / name)
        print(f'ok   {name}: {len(b)} bytes, sha256 {hashlib.sha256(b).hexdigest()[:16]}... as pinned')
    print(f'written: {out} ({len(files)} files, {sum(map(len, files.values()))} bytes): tools/wifi/seed.py --firmware {out}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
