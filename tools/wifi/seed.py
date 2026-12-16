#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""seed.py (task WM, on the Mac): the recipe of a desktop Data seed with the Wi-Fi user space (docs/wifi-macos.md), for tools/desktop/build.py.

  python3.14 tools/wifi/seed.py --base ~/.cache/y700-s1/recipe-desk7s2.toml --out ~/.cache/y700-wm/recipe-desk7w.toml \
      [--profile ~/.cache/y700-wm/wifi-profile] [--firmware DIR] [--userland ~/.cache/y700-wm/userland/root] [--rotation-map FILE]

Writes OUT (mode 600, never git): BASE's text unchanged (it holds the seed account's password) and one [[file]] entry for every file
tools/wifi/userland.py laid out (programs 755, plists and scripts as they are), the owner's profile (tools/wifi/profile.py) as
Library/Y700/wifi/profile (root, 600), and with --firmware DIR = exactly WF's pinned firmware files (data/y700-wifi-board.toml, checked) as Library/Firmware/Y700Wifi/* (644; never git). Prints the
destinations and the two commands that build the seed and its trust cache: the Mach-O files are BASE's own (the GPU bundle, ...) and ours.
With --rotation-map FILE (WM3, tools/desktop/touch-rotation-map): this repository's tools/desktop/y700-rotated.js in place of BASE's
copy (the same path in the seed; BASE must have exactly one) and FILE as Library/Application Support/Y700/touch-rotation-map (644):
one or two lines of four rotations (K5h: the pointer's map, then optionally the gestures').
Never prints the profile, the recipe or the password."""
import argparse, hashlib, os, stat, sys, tomllib
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
MACHO = (b'\xcf\xfa\xed\xfe', b'\xca\xfe\xba\xbe', b'\xbe\xba\xfe\xca')


def entry(src: Path, dest: str, mode: int, uid=0, gid=0) -> str:
    return f'[[file]]\nvolume = "Data"\nsource = "{src}"\npath = "{dest}"\nmode = {mode}\nuid = {uid}\ngid = {gid}\n'


def main() -> int:
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument('--base', type=Path, required=True)
    a.add_argument('--out', type=Path, required=True)
    a.add_argument('--profile', type=Path)
    a.add_argument('--firmware', type=Path)
    a.add_argument('--userland', type=Path, default=Path.home() / '.cache/y700-wm/userland/root')
    a.add_argument('--rotation-map', type=Path)
    o = a.parse_args()
    base, out, root = o.base.expanduser(), o.out.expanduser(), o.userland.expanduser()
    text = base.read_text()
    recipe = tomllib.loads(text)
    if not (root / 'usr/local/libexec/piano-wifi-supplicant').is_file(): sys.exit(f'no {root}: run tools/wifi/userland.py first')
    for f in recipe.get('file', []):     # build.py resolves a relative source against the recipe's folder: the base's, not OUT's
        if 'source' in f and not Path(f['source']).is_absolute(): sys.exit(f'{base}: relative source {f["source"]}; give absolute paths')
    taken = {f['path'] for f in recipe.get('file', [])}
    rot_note = ''
    if o.rotation_map:
        # WM3: the rotation agent with its run-time map (tools/desktop/y700-rotated.js): BASE's entry keeps its path and mode, only its source
        # changes, and the map file is added. The map must be four of 0/90/180/270, as the agent reads it.
        agent, mp = 'Library/Application Support/Y700/y700-rotated.js', o.rotation_map.expanduser().resolve()
        mine = [f for f in recipe.get('file', []) if f.get('path') == agent]
        if len(mine) != 1 or 'source' not in mine[0]: sys.exit(f'{base}: --rotation-map needs exactly one {agent} entry with a source')
        old = f'source = "{mine[0]["source"]}"\n'
        if text.count(old) != 1: sys.exit(f'{base}: the source line of {agent} is not unique')
        # K5h: one line (the pointer's map) or two (and the gestures'), each four rotations, as the agent reads it
        raw = mp.read_bytes()
        if b'\r' in raw: sys.exit(f'{mp}: LF line ends only (the agent splits on LF)')
        lines = raw.decode('ascii', 'replace').split('\n')
        if lines[-1:] != [''] or not 2 <= len(lines) <= 3 or any(len(l.split()) != 4 or any(x not in ('0', '90', '180', '270') for x in l.split()) for l in lines[:-1]):
            sys.exit(f'{mp}: one or two lines of four rotations (0, 90, 180, 270)')
        new = text.replace(old, f'source = "{REPO / "tools/desktop/y700-rotated.js"}"\n')
        # Checked on the parsed result (Codex WM3 P2): the agent's entry has the new source, every other entry is unchanged.
        before, after = recipe.get('file', []), tomllib.loads(new).get('file', [])
        want = [dict(f, source=str(REPO / 'tools/desktop/y700-rotated.js')) if f.get('path') == agent else f for f in before]
        if after != want: sys.exit(f'{base}: replacing the source of {agent} changed something else')
        text = new
        if 'Library/Application Support/Y700/touch-rotation-map' in taken: sys.exit(f'{base}: has a touch-rotation-map already')
        rot_note = entry(mp, 'Library/Application Support/Y700/touch-rotation-map', 0o644)
    add, ours = [f'\n# WM (tools/wifi/seed.py): the Wi-Fi user space of tools/wifi/userland.py ({root})\n'], []
    for p in sorted(q for q in root.rglob('*') if q.is_file()):
        dest = str(p.relative_to(root))
        if dest in taken: sys.exit(f'{dest}: already in {base}')
        macho = p.read_bytes()[:4] in MACHO
        mode = 0o755 if macho or dest.endswith('.sh') or '/libexec/' in dest else 0o644
        add.append(entry(p, dest, mode)); ours += [p] if macho else []
    if rot_note: add += ['# WM3: the rotation agent\'s map (tools/desktop/y700-rotated.js reads it at every poll)\n', rot_note]
    if o.profile:
        prof = o.profile.expanduser(); st = prof.lstat()
        if not stat.S_ISREG(st.st_mode) or stat.S_IMODE(st.st_mode) != 0o600: sys.exit(f'{prof}: a regular file with mode 600 (tools/wifi/profile.py make)')
        add.append('# the owner\'s join profile (tools/wifi/profile.py; y700-wifi-setup.sh copies it to /private/var/db/piano-wifi/profile)\n')
        add.append(entry(prof, 'Library/Y700/wifi/profile', 0o600))
    if o.firmware:
        # Exactly WF's pinned set under the core's names (data/y700-wifi-board.toml [[wifi.firmware]]: name, size, sha256), each checked here.
        pins = {f['name']: f for f in tomllib.loads((REPO / 'data/y700-wifi-board.toml').read_text())['wifi'].get('firmware', [])}
        fw = o.firmware.expanduser().resolve()     # build.py resolves relative sources against the recipe's folder: write absolute paths
        for need in ('usr/local/libexec/y700-wifi-firmware', 'Library/Y700/wifi/LaunchDaemons/com.y700.wifi-firmware.plist'):
            if not (root / need).is_file(): sys.exit(f'--firmware without the uploader: no {root / need} (run tools/wifi/userland.py again)')
        have = {q.name for q in fw.iterdir()}
        if not pins or have != set(pins): sys.exit(f'{fw}: must hold exactly the pinned firmware files {sorted(pins)}')
        for name, pin in sorted(pins.items()):
            q = fw / name
            if q.is_symlink() or not q.is_file() or q.stat().st_size != int(pin['size']) or hashlib.sha256(q.read_bytes()).hexdigest() != pin['sha256']:
                sys.exit(f'{q}: not the pinned file (size {pin["size"]}, sha256 {pin["sha256"][:16]}...)')
        add.append('# the Wi-Fi firmware for y700-wifi-firmware (the tablet\'s own set, WF\'s pins; never git)\n')
        add += [entry(fw / name, f'Library/Firmware/Y700Wifi/{name}', 0o644) for name in sorted(pins)]
    if not out.parent.exists(): out.parent.mkdir(mode=0o700, parents=True)
    if stat.S_IMODE(out.parent.stat().st_mode) & 0o077: sys.exit(f'{out.parent}: must be mode 700 (the recipe holds a password)')
    tmp = out.with_name(f'.{out.name}.{os.getpid()}')
    fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW, 0o600)
    try:
        with os.fdopen(fd, 'w') as f: f.write(text + ''.join(add))
        os.replace(tmp, out)
    except BaseException:
        tmp.unlink(missing_ok=True); raise
    theirs = [Path(f['source']) for f in recipe.get('file', []) if 'source' in f and Path(f['source']).is_file() and Path(f['source']).read_bytes()[:4] in MACHO]
    print(f'written: {out} (mode 600): {base.name} plus {sum(x.startswith("[[file]]") for x in add)} entries'
          + (f'; y700-rotated.js from {REPO / "tools/desktop"}' if rot_note else ''))
    for line in add:
        if line.startswith('[[file]]'): print('  ', line.split('path = "')[1].split('"')[0])
    work = out.parent / out.stem.replace('recipe-', '')
    print('then:')
    print(f'  python3.14 tools/desktop/build.py data --data-mib 24576 --apple ~/.cache/y700-k1/apple --work {work} --recipe {out}')
    print(f'  python3.14 tools/desktop/trust.py ~/.cache/y700-k1/apple {work}/desktop.tc ' + ' '.join(str(p) for p in [*theirs, *ours]))
    return 0


if __name__ == '__main__':
    sys.exit(main())
