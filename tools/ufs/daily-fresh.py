#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""daily-fresh.py: task W4 (docs/status/w4.md). The daily collection's provenance: every one of our drivers in it must come from a
fresh build of the tree the image is made from, never from objects an older tree left in out/ (w3-daily carried m2h's Y700Wifi and
Y700WifiNet objects although main had WF10 and WF11: it joined at legacy 54 Mbit/s).

  daily-fresh.py fingerprint ROOT
      sha256 of every file the daily build reads from this tree (SOURCES below), names and contents.
  daily-fresh.py port-check ROOT PORT
      the kernel worktree's numbered local patches (local/NNNN-*) are exactly ROOT/kernel/NNNN-*.patch (0002 left out, as tools/setup-port.sh), byte for byte.
  daily-fresh.py record ROOT --stamp FILE --start EPOCH --commit SHA --fingerprint HEX --kind KIND --collection KC --list LIST
                        --kernel-dir DIR --work B [--wifi-from SHA]
      after tools/ufs/daily-build.sh rebuilt the kernel, every driver and the collection: writes FILE (JSON) with, per collection
      member of ours, its description, every object's sha256 and the source commit and tree fingerprint it was built from.
  daily-fresh.py check ROOT --stamp FILE --collection KC --list LIST --kernel-dir DIR --work B [--commit SHA]
      the image script's gate. Fails (exit 1, naming the member) when the tree changed since the build (fingerprint), when a member's
      object is not the one the build made (sha256), older than the build's start, missing from the record, or when the collection is
      not the one linked from them, or older than any of them. Prints one line per member: bundle, objects sha256, source commit.
"""
import argparse, hashlib, json, os, re, sys, time
from pathlib import Path

# What tools/ufs/daily-build.sh's builds read from the tree (the drivers' sources and build scripts, the kernel patches, the board data,
# the collection linker and its list). Documentation, tests other than tests/collection.py, and the image scripts are not in it.
SOURCES = ('drivers', 'kernel', 'data', 'tools/build-drivers.sh', 'tools/build-kernel.sh', 'tools/where.sh', 'tools/link-collection.sh',
           'tools/mkcollection.py', 'tests/collection.py', 'tools/ufs/link-store.sh', 'tools/ufs/link-deskufs.sh', 'tools/ufs/daily-build.sh',
           'tools/ufs/daily-fresh.py', 'tools/ufs/collection-deskwifi-nofw-storerw.txt', 'tools/wifi/link-desk.sh',
           'tools/wifi/collection-deskwifi-nofw.txt')
# KIND -> the descriptions tools/ufs/link-store.sh links (its wifi rw line: the store build first, then the bridge, then the rest).
KINDS = {'wifi-rw': ('out/drivers/Y700UfsStoreRW.json', 'out/drivers/NativeRamBlockStoreRW.json', 'out/drivers/NativeGopDisplay.json',
                     'out/drivers/Y700NullEthernet.json', 'out/drivers/Y700SoftwareAES.json', 'out/drivers/Y700KeyStore.json',
                     'out/y700-usb/net/Y700Usb.json', 'out/drivers/Y700A830.json', 'out/y700-touch/Y700Touch.json',
                     'out/drivers/Y700CpuPerf.json', 'out/y700-wifi-net/nofw/Y700WifiNet.json')}
# D1: the RAM-data-disk desktop collection, what FW=0 tools/wifi/link-desk.sh links (the read-only Y700Ufs and NativeRamBlock).
KINDS['wifi-ram'] = ('out/drivers/Y700Ufs.json', 'out/drivers/NativeRamBlock.json') + KINDS['wifi-rw'][2:]
# Not built from this tree: the reference's prebuilt stand-in (mkcollection.py STAND_IN), recorded and checked by sha256 only.
STAND_IN = ('com.unixnu.driver.ARMPlatformStandIn', 'out/m0-erhai-2/native-kexts/ARMPlatformStandIn', ('ARMPlatformStandIn.o', 'NativeKextGlue.o'))
OURS = re.compile(r'^(com\.y700\.|com\.unixnu\.)')
KERNEL = 'builder/out/k27/kernel.macho'
KERNEL_MARK = 'builder/out/k27/kernel.inputs.sha256'   # written by every kernel build (kernel.macho keeps the cache's time)


def sha(p: Path) -> str:
    h = hashlib.sha256()
    with p.open('rb') as f:
        for b in iter(lambda: f.read(1 << 20), b''): h.update(b)
    return h.hexdigest()


def fingerprint(root: Path) -> str:
    h = hashlib.sha256()
    for s in SOURCES:
        p = root / s
        if not p.exists(): raise SystemExit(f'fingerprint: {s} is missing')
        files = [p] if p.is_file() else sorted(q for q in p.rglob('*') if q.is_file() and '__pycache__' not in q.parts and q.suffix != '.pyc')
        for q in files:
            if q.is_symlink(): raise SystemExit(f'fingerprint: {q.relative_to(root)} is a symbolic link')
            h.update(f'{q.relative_to(root)}\0{sha(q)}\n'.encode())
    return h.hexdigest()


def port_check(root: Path, port: Path) -> None:
    d = port / 'kernel/patches/xnu-12377.121.6'
    want = sorted(f for f in (root / 'kernel').glob('[0-9][0-9][0-9][0-9]-*.patch') if not f.name.startswith('0002-'))
    local = [l.strip() for l in (d / 'series').read_text().splitlines() if re.match(r'local/[0-9]{4}-', l.strip())]   # the reference's own have no number
    if local != [f'local/{f.name}' for f in want]:
        raise SystemExit(f'port-check: {d}/series local patches {local} are not kernel/ {[f.name for f in want]}')
    for f in want:
        if (d / 'local' / f.name).read_bytes() != f.read_bytes(): raise SystemExit(f'port-check: local/{f.name} differs from kernel/{f.name}')
    print(f'port-check: {len(want)} local patches = kernel/')


def listed(lst: Path) -> list:
    """Our members of LIST that have code (lines 'bundle version [(no code)]')."""
    out = []
    for l in lst.read_text().splitlines():
        w = l.split()
        if w and OURS.match(w[0]) and '(no code)' not in l: out.append(w[0])
    return out


def here(root: Path, p: Path) -> Path:
    """A path the build container wrote (/w is this tree, tools/build-drivers.sh's descriptions name their objects so) as a host path."""
    return root / p.relative_to('/w') if p.is_absolute() and p.parts[:2] == ('/', 'w') else p


def member(root: Path, desc: str) -> tuple:
    j = root / desc; spec = json.loads(j.read_text()); objs = here(root, j.parent / spec['objects'])
    files = [here(root, objs.parent / o) for o in json.loads(objs.read_text())]
    for f in files:
        if f.is_absolute() and root not in f.resolve().parents: raise SystemExit(f'{desc}: object {f} is outside the tree')
    return spec['bundle'], j, files


def objects_sha(objs: dict) -> str:
    return hashlib.sha256(''.join(f'{n} {s}\n' for n, s in sorted(objs.items())).encode()).hexdigest()


def gather(root: Path, kind: str, lst: Path, work: Path) -> tuple:
    members = {}
    for desc in KINDS[kind]:
        bundle, j, files = member(root, desc)
        if bundle in members: raise SystemExit(f'{bundle}: two descriptions')
        objs = {}
        for f in files:
            if not f.is_file(): raise SystemExit(f'{bundle}: object {f} is missing')
            objs[str(f.relative_to(root))] = sha(f)
        members[bundle] = dict(description=desc, description_sha256=sha(j), objects=objs, objects_sha256=objects_sha(objs),
                               mtime=min([f.stat().st_mtime for f in files] + [j.stat().st_mtime]),
                               newest=max([f.stat().st_mtime for f in files] + [j.stat().st_mtime]))
    want = set(listed(lst)) - {STAND_IN[0]}
    if set(members) != want:
        raise SystemExit(f'the list\'s members of ours {sorted(want)} are not the ones the build makes {sorted(members)}: '
                         f'missing {sorted(want - set(members))}, extra {sorted(set(members) - want)}')
    si = {o: sha(work / STAND_IN[1] / o) for o in STAND_IN[2]} if STAND_IN[0] in listed(lst) else {}
    return members, si


def record(a) -> None:
    root = Path(a.root).resolve(); start = float(a.start)
    if fingerprint(root) != a.fingerprint: raise SystemExit('record: the tree changed during the build (fingerprint): refused')
    members, si = gather(root, a.kind, Path(a.list), Path(a.work))
    for b, m in members.items():
        if m['mtime'] < start: raise SystemExit(f'record: {b}: an object or its description is older than this build\'s start: not rebuilt')
    kc = Path(a.collection); kd = Path(a.kernel_dir)
    if (kd / KERNEL_MARK).stat().st_mtime < start: raise SystemExit('record: the kernel was not rebuilt in this build')
    if kc.stat().st_mtime < max(m['newest'] for m in members.values()): raise SystemExit(f'record: {kc} is older than a member: not relinked')
    for m in members.values(): m['source_commit'] = a.commit; m['source_fingerprint'] = a.fingerprint; del m['newest']
    st = dict(task='W4', kind=a.kind, source_commit=a.commit, wifi_from=a.wifi_from or None, fingerprint=a.fingerprint, start=start,
              recorded=time.time(), kernel=dict(sha256=sha(kd / KERNEL), inputs=(kd / KERNEL_MARK).read_text().strip()),
              stand_in=si, collection=dict(path=str(kc), sha256=sha(kc), list=a.list, list_sha256=sha(Path(a.list))), members=members)
    Path(a.stamp).write_text(json.dumps(st, indent=1, sort_keys=True) + '\n'); os.chmod(a.stamp, 0o600)
    print(f'record: {a.stamp}: {len(members)} members, collection {st["collection"]["sha256"]}, commit {a.commit}')


def check(a) -> None:
    root = Path(a.root).resolve(); st = json.loads(Path(a.stamp).read_text()); bad = []
    fp = fingerprint(root)
    if fp != st['fingerprint']: bad.append(f'the tree is not the one the collection was built from (fingerprint {fp[:16]}… vs the build\'s '
                                           f'{st["fingerprint"][:16]}…): run tools/ufs/daily-build.sh again')
    if a.commit and a.commit != st['source_commit']: bad.append(f'built from {st["source_commit"]}, expected {a.commit}')
    members, si = gather(root, st['kind'], Path(a.list), Path(a.work))
    if si != st['stand_in']: bad.append('the reference\'s ARMPlatformStandIn objects changed since the build')
    if set(members) != set(st['members']): bad.append(f'members {sorted(members)} are not the recorded {sorted(st["members"])}')
    for b, m in sorted(members.items()):
        r = st['members'].get(b)
        if not r: continue
        if m['description_sha256'] != r['description_sha256']: bad.append(f'{b}: its description {m["description"]} is not the built one')
        for n, s in sorted(m['objects'].items()):
            if r['objects'].get(n) != s: bad.append(f'{b}: object {n} differs from the fresh build (stale or rebuilt elsewhere)')
        if set(m['objects']) != set(r['objects']): bad.append(f'{b}: object set differs from the fresh build')
        if m['mtime'] < st['start']: bad.append(f'{b}: an object is older than the build ({time.ctime(m["mtime"])} < {time.ctime(st["start"])})')
        if r['source_commit'] != st['source_commit'] or r['source_fingerprint'] != st['fingerprint']: bad.append(f'{b}: another source')
    kd = Path(a.kernel_dir)
    if sha(kd / KERNEL) != st['kernel']['sha256']: bad.append('the kernel is not the one the collection was linked with')
    kc = Path(a.collection)
    if sha(kc) != st['collection']['sha256']: bad.append(f'{kc} is not the collection the fresh build linked')
    if kc.stat().st_mtime < max(m['newest'] for m in members.values()): bad.append(f'{kc} is older than one of its members')
    if sha(Path(a.list)) != st['collection']['list_sha256']: bad.append(f'{a.list} changed since the build')
    if bad: print('daily-fresh: NOT FRESH:\n  ' + '\n  '.join(bad), file=sys.stderr); sys.exit(1)
    for b, m in sorted(members.items()): print(f'{b} {m["objects_sha256"]} {st["source_commit"][:12]}')
    print(f'daily-fresh: fresh: {len(members)} members built from {st["source_commit"]}'
          f'{" (Wi-Fi from " + st["wifi_from"] + ")" if st.get("wifi_from") else ""}, tree {fp[:16]}…, kernel {st["kernel"]["sha256"][:16]}…')


def main() -> None:
    p = argparse.ArgumentParser(); s = p.add_subparsers(dest='cmd', required=True)
    f = s.add_parser('fingerprint'); f.add_argument('root')
    q = s.add_parser('port-check'); q.add_argument('root'); q.add_argument('port')
    for n in ('record', 'check'):
        c = s.add_parser(n); c.add_argument('root'); c.add_argument('--stamp', required=True); c.add_argument('--collection', required=True)
        c.add_argument('--list', required=True); c.add_argument('--kernel-dir', required=True); c.add_argument('--work', required=True)
        c.add_argument('--commit', required=(n == 'record'))
        if n == 'record':
            c.add_argument('--start', required=True); c.add_argument('--fingerprint', required=True)
            c.add_argument('--kind', required=True, choices=sorted(KINDS)); c.add_argument('--wifi-from')
    a = p.parse_args()
    if a.cmd == 'fingerprint': print(fingerprint(Path(a.root).resolve()))
    elif a.cmd == 'port-check': port_check(Path(a.root).resolve(), Path(a.port))
    elif a.cmd == 'record': record(a)
    else: check(a)


if __name__ == '__main__': main()
