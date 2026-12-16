#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""userland.py (task WM, on the Mac): the Wi-Fi user space for the desktop's Data seed (docs/wifi-macos.md).

  python3.14 tools/wifi/userland.py [--ssh 'ssh -o BatchMode=yes user@build-host'] [--work ~/.cache/y700-wm/userland]

1. fetches, over ssh only (nothing is downloaded), reference A's drivers/soc/wifi (checked against drivers/Y700WifiNet/ORIGIN.toml's tree
   digest) and the UniXNU user-space files of tools/wifi/userland.toml (each checked by sha256);
2. applies tools/wifi/userland.patch (--fuzz=0) and compiles, for arm64 macOS 14 and later, ad-hoc signed:
   piano-wifi-supplicant, piano-wifi-port and y700-wifi-ifname (both modes), piano-wifi-controls and piano-wifi-join (the menu mode),
   and y700-wifi-firmware, the uploader for a desk collection without WF's holder kexts (docs/wifi-macos.md section 6.5); its file
   table is data/y700-wifi-board.toml [[wifi.firmware]] (WF's pins: core name, size, sha256; amss20.bin among them);
3. runs the supplicant's own --self-test (published PBKDF2 and RFC 3394 vectors, a whole four-way exchange against a model);
4. lays out WORK/root: the files and their modes as they go into the Data volume (tools/wifi/seed.py lists them for the recipe).
Prints names, hashes and results only."""
import argparse, hashlib, io, os, re, shlex, shutil, subprocess, sys, tarfile, tomllib
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
HERE = REPO / 'tools/wifi'
sys.path.insert(0, str(REPO / 'tools'))
import localenv
TARGET = ['-target', 'arm64-apple-macos14.0']
LIBEXEC = 'usr/local/libexec'
STAGED = 'Library/Y700/wifi'          # jobs that y700-wifi-setup.sh bootstraps (not loaded by launchd on its own)


def tree_digest(root: Path) -> str:
    lines = ''.join(f'{hashlib.sha256(p.read_bytes()).hexdigest()}  ./{p.relative_to(root)}\n'
                    for p in sorted((q for q in root.rglob('*') if q.is_file()), key=lambda q: str(q.relative_to(root)).encode()))
    return hashlib.sha256(lines.encode()).hexdigest()


def fetch(ssh: list[str], root: str, paths: list[str], into: Path) -> None:
    into.mkdir(parents=True, exist_ok=True)
    cmd = ('cd ' if root.startswith('/') else 'cd ~/') + shlex.quote(root) + ' && tar cf - ' + ' '.join(shlex.quote(p) for p in paths)
    data = subprocess.run([*ssh, cmd], check=True, capture_output=True).stdout
    with tarfile.open(fileobj=io.BytesIO(data)) as t:
        for m in t.getmembers():
            if not (m.isfile() or m.isdir()) or m.name.startswith('/') or '..' in Path(m.name).parts: sys.exit(f'refused tar member {m.name}')
        t.extractall(into, filter='data')


def cc(out: Path, sources: list[Path], includes: list[Path], frameworks: list[str], objc=False) -> None:
    subprocess.run(['clang', *TARGET, '-O2', '-Wall', '-Wextra', *(['-fobjc-arc'] if objc else []), *[f'-I{i}' for i in includes],
                    *map(str, sources), *[x for f in frameworks for x in ('-framework', f)], '-o', str(out)], check=True)
    subprocess.run(['codesign', '--force', '--sign', '-', '--identifier', 'com.y700.' + out.name, str(out)], check=True, capture_output=True)


def main() -> None:
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument('--ssh', help='the command that reaches the build host (default: ssh and Y700_BUILD_SSH of tools/local.env)')
    a.add_argument('--work', type=Path, default=Path.home() / '.cache/y700-wm/userland')
    a.add_argument('--build-root', type=Path, help='absolute work directory on the Linux build host')
    o = a.parse_args()
    if o.build_root and not o.build_root.is_absolute():
        a.error('--build-root must be an absolute path on the build host')
    o.ssh = o.ssh or 'ssh ' + localenv.need('Y700_BUILD_SSH', "ssh's arguments for the build host")
    ssh = shlex.split(o.ssh)
    pins = tomllib.loads((HERE / 'userland.toml').read_text())
    if o.build_root:
        for section in ('tools', 'contract'):
            relative = Path(pins[section]['root']).relative_to('y700-macos')
            pins[section]['root'] = str(o.build_root / relative)
    origin = tomllib.loads((REPO / 'drivers/Y700WifiNet/ORIGIN.toml').read_text())
    work = o.work.expanduser()
    mark = work / '.y700-wm-userland'
    if work.exists() and not mark.is_file(): sys.exit(f'{work} exists and is not a folder this program made: choose another --work')
    shutil.rmtree(work, ignore_errors=True); work.mkdir(parents=True); os.chmod(work, 0o700); mark.write_text('tools/wifi/userland.py\n')
    ref = work / 'ref-wifi'
    fetch(ssh, pins['contract']['root'], ['.'], ref)
    if (d := tree_digest(ref)) != origin['net']['tree_sha256']: sys.exit(f'reference A drivers/soc/wifi is not ORIGIN.toml\'s tree ({d})')
    print(f'ok   contract: reference A drivers/soc/wifi, tree {d[:16]}...')
    src = work / 'src'
    fetch(ssh, pins['tools']['root'], list(pins['tools']['sha256']), src)
    got = sorted(str(p.relative_to(src)) for p in src.rglob('*') if not p.is_dir())
    if got != sorted(pins['tools']['sha256']) or any(p.is_symlink() for p in src.rglob('*')): sys.exit('the fetched tools are not exactly the pinned files')
    for name, want in pins['tools']['sha256'].items():
        if hashlib.sha256((src / name).read_bytes()).hexdigest() != want: sys.exit(f'{name}: not the pinned file')
    print(f'ok   tools: {len(pins["tools"]["sha256"])} files of UniXNU {pins["tools"]["commit"][:8]} as pinned')
    (src / 'package').mkdir()
    shutil.copytree(ref / 'PianoWifi', src / 'package/PianoWifi')     # the includes "../../../package/PianoWifi/*.h" resolve to our core's
    subprocess.run(['patch', '-p1', '--fuzz=0', '--no-backup-if-mismatch', '-s', '-i', str(HERE / 'userland.patch')], cwd=src, check=True)
    print('ok   tools/wifi/userland.patch applied')
    root = work / 'root'
    lib, staged, daemons = root / LIBEXEC, root / STAGED / 'LaunchDaemons', root / 'Library/LaunchDaemons'
    for d in (lib, staged, daemons): d.mkdir(parents=True)
    n, t = src / 'tooling/native', src / 'tooling/userland'
    cc(lib / 'piano-wifi-supplicant', [n / 'piano-wifi-supplicant/piano-wifi-supplicant.c'], [], [])
    cc(lib / 'piano-wifi-port', [n / 'piano-wifi-port.c'], [src / 'package/PianoWifi'], [])
    cc(lib / 'piano-wifi-controls', [n / 'piano-wifi-controls/piano-wifi-controls.c'], [n], ['CoreFoundation', 'SystemConfiguration', 'IOKit'])
    cc(lib / 'piano-wifi-join', [n / 'piano-wifi-join/piano-wifi-join.m'], [n], ['Foundation', 'CoreWLAN', 'Security', 'CoreLocation', 'IOKit', 'CoreFoundation'], objc=True)
    shutil.copyfile(t / 'piano-airportd-kick/piano-airportd-kick.sh', lib / 'piano-airportd-kick')
    for plist in (n / 'piano-wifi-supplicant/com.unixnu.piano-wifi-supplicant.plist', n / 'piano-wifi-controls/com.unixnu.piano-wifi-controls.plist',
                  n / 'piano-wifi-join/com.unixnu.piano-wifi-join.plist', t / 'piano-airportd-kick/com.unixnu.piano-airportd-kick.plist'):
        shutil.copyfile(plist, staged / plist.name)
    cc(lib / 'y700-wifi-ifname', [HERE / 'y700-wifi-ifname.c'], [], ['CoreFoundation', 'IOKit'])
    pins = tomllib.loads((REPO / 'data/y700-wifi-board.toml').read_text())['wifi'].get('firmware', [])
    names = [f['name'] for f in pins]
    if 'amss20.bin' not in names or len(set(names)) != len(names) or not all(
            re.fullmatch(r'[A-Za-z0-9._-]+', f['name']) and int(f['size']) > 0 and re.fullmatch(r'[0-9a-f]{64}', f['sha256']) for f in pins):
        sys.exit('data/y700-wifi-board.toml [[wifi.firmware]]: unique plain names with amss20.bin among them, sizes and sha256 pins')
    inc = work / 'inc'; inc.mkdir()
    (inc / 'WifiFiles.inc').write_text(''.join(f'{{"{f["name"]}", {int(f["size"])}, "{f["sha256"]}"}},\n' for f in pins))
    cc(lib / 'y700-wifi-firmware', [HERE / 'y700-wifi-firmware.c'], [inc], ['CoreFoundation', 'IOKit'])
    shutil.copyfile(HERE / 'com.y700.wifi-firmware.plist', staged / 'com.y700.wifi-firmware.plist')
    print(f'ok   y700-wifi-firmware for {len(pins)} pinned files (/Library/Firmware/Y700Wifi)')
    (root / 'Library/Scripts').mkdir()
    shutil.copyfile(HERE / 'y700-wifi-setup.sh', root / 'Library/Scripts/y700-wifi-setup.sh')
    shutil.copyfile(HERE / 'com.y700.wifi-setup.plist', daemons / 'com.y700.wifi-setup.plist')
    r = subprocess.run([str(lib / 'piano-wifi-supplicant'), '--self-test'], capture_output=True, text=True)
    if r.returncode or 'PASS: 0 failure(s)' not in r.stdout: sys.exit('supplicant self-test failed:\n' + r.stdout[-2000:])
    print(f'ok   supplicant self-test: {r.stdout.count("  ok  ")} checks passed')
    for p in sorted(root.rglob('*')):
        if p.is_file():
            print(f'{hashlib.sha256(p.read_bytes()).hexdigest()}  {p.relative_to(root)}')


if __name__ == '__main__':
    main()
