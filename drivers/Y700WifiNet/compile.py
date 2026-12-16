#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Task WM: compile Y700WifiNet (reference A's PianoWifiEthernet kext: PianoWifiEthernet and PianoWifi80211, the macOS side of the
Wi-Fi path) into /w/out/y700-wifi-net with reference A's compile step (drivers/Y700WifiNet/build.sh runs it in reference A's build
container, after drivers/Y700Wifi/build.sh). In order; the build stops at the first failure:
  1. The sources: reference A's drivers/soc/wifi must hash to ORIGIN.toml's tree digest (the same tree WF's Y700Wifi is built from).
     It is copied with the rest of reference A's drivers/ and drivers/Y700WifiNet/net.patch is applied with --fuzz=0.
  2. The board header WifiHw.h includes: WF's board_header() (drivers/Y700Wifi/compile.py) from data/y700-wifi-board.toml.
  3. The source audit (audit_sources): every hunk marked Y700-WM, every boot argument through y700net::arg, the probe() gate on
     y700-wifi-net, PianoWifi80211.h, WifiApple80211.h and WifiAssocSnapshot.h each the reviewed source (pinned whole). `compile.py --self-test [PATCHED]` runs it against mutations.
  4. compile PianoWifiEthernet.cpp (reference A's tools/build-support/wifi-kexts.py: the one source of PianoWifiEthernet).
  5. The object audit: no smc, hvc or MMIO mapping in PianoWifiEthernet.o (it owns no hardware); every undefined symbol is the
     kernel's, Y700Wifi's (out/y700-wifi/Y700Wifi/*.o) or IONetworkingFamily's (by class name; the collection link resolves them).
  6. One kext of both: tests/collection.py allows a native kext's direct calls only into function starts it can see, and the
     collection keeps no symbol table for our own kexts, so PianoWifiEthernet's nine calls into Y700Wifi (piano_wifi_net_attach_queue
     and the rest) were refused as "instruction leaves own segments" when the two were separate kexts (as reference A has them).
     So out/y700-wifi-net/Y700WifiNet.json is WF's Y700Wifi objects (out/y700-wifi/Y700Wifi/*.o, unchanged, WF's NativeKextGlue.o
     the one glue) plus PianoWifiEthernet.o, with Y700Wifi.json's libraries and personality and ours (IONetworkingFamily, the two
     classes, the vtable check). A collection holds this kext instead of Y700Wifi, never both."""
import hashlib, json, re, runpy, shutil, subprocess, sys, tomllib
from pathlib import Path

HERE = Path(__file__).resolve().parent
MARK = 'Y700-WM'
UNCHANGED = ('PianoWifi/PianoWifi80211.h', 'PianoWifi/WifiApple80211.h', 'PianoWifi/WifiAssocSnapshot.h')   # all patched since WF12, each pinned whole
# PianoWifi80211.h's WM3 change (net.patch hunk 3): configd names the interface only at its own quiet time-out, about 240 s after it
# starts on the desk image, so reference A's 180 s wait for the ifnet ran out first (desk-wifi-join, 2026-12-14). WF12 (docs/status/wf12.md)
# added reference A 4763145's hunks (a SCAN_REQ naming a network the list does not name asks the core to probe for it first).
ATTACH_OLD = '  static constexpr unsigned kAttachTickMs = 200, kAttachTicks = 900;   // the ifnet waited for up to 180 s\n'
ATTACH_NEW = ("  // Y700-WM: 600 s, not reference A's 180 s. configd's InterfaceNamer names a new interface only once IOKit is quiet, which it never\n"
              "  // is on the Y700 desk image: it names en0 and this interface at its own time-out, about 240 s after it starts (desk-wifi-join,\n"
              "  // 2026-12-14: \"no BSD interface after 180 s\", then ifnet en2 about 60 s later, never answered). docs/wifi-macos.md 7.3.\n"
              "  static constexpr unsigned kAttachTickMs = 200, kAttachTicks = 3000;   // the ifnet waited for up to 600 s\n")
# WF11 (docs/status/wf11.md): WifiApple80211.h's three hunks: card capabilities 52 (MFP) and 75 (SAE, the passphrase with the PMK beside
# it), and the ASSOCIATE parser: SHA256_PSK 0x400, WPA3_SAE 0x1000, FT_SAE 0x2000 accepted and marked in the profile's reserved byte
# (1 PSK-SHA256, 2 SAE: drivers/Y700Wifi Y700WifiRsn.h), a WPA2 request's passphrase replaced by the PMK beside it (m2j's profile). The
# patched header is pinned whole (the reviewed source); these lines must each be there once.
APPLE_SHA = 'f39b60ab22750aee8120b2d0d82d978895db0f98df3ad7f85e63e938693b5747'   # WF12: + reference A 4763145's ScanAsk, scanAskNeedsProbe
P80_SHA = '2e43f2af9a09d2b677d62e3acaa3d3ae7ffeca619c32154cffadda2af26bcdfe'
SNAPSHOT_SHA = '6eb4e746067413e8f6cd7439508d66af0fd880e16e3d140f052062f728e914be'   # piano_wifi_scan_name declared (the core's copy of the header is the same file)
WF12_P80 = ('if (scanSet && scanAskNeedsProbe(*fState, ask)) {\n    IOLockUnlock(fLock);', 'probe = piano_wifi_scan_name(ask.ssid, ask.ssidLength);',
            'for (uint32_t i = 0; i < pianowifi::kSsidMax; ++i) ask.ssid[i] = 0;')
WF11_APPLE = ('constexpr uint8_t kCapMfp = 52, kCapSae = 75;',
              'constexpr uint8_t kCapBits[] = {kCapTkip, 2, 3, 6, 9, 10, kCapWpa, kCapWpa2, 17, 19, kCapMfp, kCapSae};',
              'const bool y700Sha256 = flags == 0x400, y700Sae = flags == 0x1000 || flags == 0x2000;   // Y700-WM (WF11)',
              'const bool wpa2Flags = flags == 0x02 || flags == 0x08 || flags == 0x10 || flags == 0x40 || y700Sha256 || y700Sae;',
              'const bool y700FallbackPmk = layout == sizeof(AssociateRequest27) && network->key_cipher == 10 && !y700Sae && le32(0x1d8) == 32;',
              'if (network->key_length) p.reserved = uint8_t((y700Sha256 || y700Sae ? 1u : 0u) | (y700Sae ? 2u : 0u));   // Y700-WM (WF11)')
FAMILY = re.compile(r'^__Z(?:TV|TI|TS|NK|N)?\d+(IONetwork\w*|IOEthernet\w*|IOOutputQueue|IOBasicOutputQueue|IOPacketQueue|IOKernelDebugger)')
NO_HARDWARE = ('IODeviceMemory', 'IOMemoryMap', 'ml_io_map', 'IOMapPages', 'PE_parse_boot_arg_str', 'piano_rpmh', 'IOPlatformExpert')


def body(text: str, signature: str) -> str:
    at = text.find(signature)
    if at < 0: return ''
    i = text.find('{', at)
    depth = 0
    for j in range(i, len(text)):
        depth += {'{': 1, '}': -1}.get(text[j], 0)
        if depth == 0: return text[i:j + 1]
    return ''


def audit_sources(eth: str, patch: str, unchanged: dict[str, str], origin: dict) -> list[str]:
    """Problems in the patched PianoWifiEthernet.cpp, the patch and the headers that must stay as reference A has them."""
    e = []
    hunks = re.split(r'\n(?=@@ )', patch)[1:]
    if len(hunks) != 13: e.append(f'net.patch: {len(hunks)} hunks, expected 13')   # WF11: 3 + WifiApple80211.h's 3; WF12: + 3, 3, 1
    if any(MARK not in h for h in hunks): e.append(f'net.patch: a hunk without {MARK}')
    files = re.findall(r'^\+\+\+ b/(\S+)$', patch, re.M)
    if files != ['PianoWifi/PianoWifiEthernet.cpp', 'PianoWifi/PianoWifi80211.h', 'PianoWifi/WifiApple80211.h', 'PianoWifi/WifiAssocSnapshot.h'] or patch.count('\n+++ ') != 4:
        e.append(f'net.patch: changes files other than PianoWifiEthernet.cpp, PianoWifi80211.h, WifiApple80211.h and WifiAssocSnapshot.h ({files})')
    # Every read goes through the mapper: the macro after the last #include that precedes code, one raw read, the gate.
    define = '#define PE_parse_boot_argn(name, value, size) y700net::arg((name), (value), (size))'
    at = eth.find(define)
    if at < 0: e.append('the PE_parse_boot_argn macro is gone: reads would not be mapped')
    elif eth.find('#include', at) != eth.find('#include "PianoWifi80211.h"'): e.append('an #include after the macro other than PianoWifi80211.h')
    raw = body(eth, 'inline bool rawArg(const char *name, void *value, int size)')
    if raw.strip() != '{ return PE_parse_boot_argn(name, value, size); }': e.append('rawArg: not the one raw read')
    if at >= 0 and len(re.findall(r'\bPE_parse_boot_arg\w*\s*\(', eth[:at])) != 1: e.append('a raw boot-argument read besides rawArg')
    if 'PE_parse_boot_arg_str' in eth: e.append('PE_parse_boot_arg_str is not mapped')
    mapper = body(eth, 'inline bool arg(const char *name, void *value, int size)')
    if 'strlcpy(mapped, "y700-wifi", sizeof mapped);' not in mapper or '!strncmp(name, "piano-wifi", 10)' not in mapper:
        e.append('arg: piano-wifi* is not read as y700-wifi*')
    if 'if (!strcmp(use, "y700-wifi-apple80211") && size == (int)sizeof(uint32_t))\n    return (*static_cast<uint32_t *>(value) = mode() == 2 ? 1 : 0), true;' not in mapper \
       or not 0 <= mapper.find('"y700-wifi-apple80211"') < mapper.find('if (rawArg(use, value, size)) return true;'):
        e.append('arg: apple80211 is not the mode alone (read before the boot line)')
    if 'if (mode() == 2 && size == (int)sizeof(uint32_t) && !strcmp(use, "y700-wifi-sheng"))' not in mapper or mapper.count('return (*static_cast') != 2:
        e.append('arg: the menu default is not exactly sheng, and only with y700-wifi-net=2')
    mode = body(eth, 'inline uint32_t mode()')
    if 'rawArg("y700-wifi-net", &m, sizeof m)' not in mode or 'return m <= 2 ? m : 0;' not in mode: e.append('mode: not y700-wifi-net 0..2')
    gate = body(eth, 'IOService *probe(IOService *provider, SInt32 *score) override')
    if not re.fullmatch(r'\{\s*if \(!y700net::mode\(\)\) return nullptr;\s*return IOEthernetController::probe\(provider, score\);\s*\}', gate):
        e.append('probe: PianoWifiEthernet starts without y700-wifi-net')
    p80 = unchanged.get('PianoWifi/PianoWifi80211.h', '')
    if 'return IO80211Controller::probe(provider, score);' not in p80: e.append('PianoWifi80211::probe no longer reaches the gate')
    if p80.count(ATTACH_NEW) != 1 or p80.count('kAttachTicks =') != 1: e.append('PianoWifi80211.h: the attach wait is not exactly ATTACH_NEW (600 s)')
    ap = unchanged.get('PianoWifi/WifiApple80211.h', '')
    if any(ap.count(x) != 1 for x in WF11_APPLE) or hashlib.sha256(ap.encode()).hexdigest() != APPLE_SHA:
        e.append('WifiApple80211.h: not the reviewed WF11 parser and capabilities')
    if any(p80.count(x) != 1 for x in WF12_P80) or p80.count('piano_wifi_scan_name(') != 1 or hashlib.sha256(p80.encode()).hexdigest() != P80_SHA:
        e.append('PianoWifi80211.h: not the reviewed header (reference A\'s with the attach wait and the scan for a name)')
    if hashlib.sha256(unchanged.get('PianoWifi/WifiAssocSnapshot.h', '').encode()).hexdigest() != SNAPSHOT_SHA:
        e.append('WifiAssocSnapshot.h: not the reviewed header')
    return e


def self_test(patched: str | None) -> None:
    origin = tomllib.loads((HERE / 'ORIGIN.toml').read_text())
    if not patched: print('--   source audit self-test skipped (no patched PianoWifi tree given)'); return
    root = Path(patched)
    eth, patch = (root / 'PianoWifi/PianoWifiEthernet.cpp').read_text(), (HERE / 'net.patch').read_text()
    unchanged = {n: (root / n).read_text() for n in UNCHANGED}
    if (p := audit_sources(eth, patch, unchanged, origin)): sys.exit(f'self-test: the real sources fail: {p}')
    def sub(old, new): return lambda e, p, u: (e.replace(old, new, 1), p, u)
    mutations = [
        ('gate gone', sub('    if (!y700net::mode()) return nullptr;\n', ''), 'probe'),
        ('macro gone', sub('#define PE_parse_boot_argn(name, value, size) y700net::arg((name), (value), (size))', ''), 'macro'),
        ('raw read before', sub('inline uint32_t mode()\n{', 'inline uint32_t mode()\n{\n  PE_parse_boot_argn("piano-wifi-en0", nullptr, 0);'), 'besides rawArg'),
        ('no mapping', sub('    strlcpy(mapped, "y700-wifi", sizeof mapped);', '    strlcpy(mapped, "piano-wifi", sizeof mapped);'), 'y700-wifi*'),
        ('sheng default always', sub('if (mode() == 2 && size == (int)sizeof(uint32_t) && !strcmp', 'if (size == (int)sizeof(uint32_t) && !strcmp'), 'menu default'),
        ('apple80211 from the line', sub('= mode() == 2 ? 1 : 0), true;', '= 1), true;'), 'mode alone'),
        ('apple80211 after the line', lambda e, p, u: (e.replace('  if (rawArg(use, value, size)) return true;\n', '', 1).replace('  // The front end follows', '  if (rawArg(use, value, size)) return true;\n  // The front end follows', 1), p, u), 'mode alone'),
        ('mode 3', sub('return m <= 2 ? m : 0;', 'return m;'), 'mode'),
        ('80211 changed', lambda e, p, u: (e, p, {**u, 'PianoWifi/PianoWifi80211.h': u['PianoWifi/PianoWifi80211.h'] + '\n'}), 'not the reviewed header'),
        ('hunk unmarked', lambda e, p, u: (e, p.replace(MARK, 'Y700', 2), u), 'without'),
        ('attach wait 180 s', lambda e, p, u: (e, p, {**u, 'PianoWifi/PianoWifi80211.h': u['PianoWifi/PianoWifi80211.h'].replace(ATTACH_NEW, ATTACH_OLD)}), 'attach wait'),
        ('attach wait other', lambda e, p, u: (e, p, {**u, 'PianoWifi/PianoWifi80211.h': u['PianoWifi/PianoWifi80211.h'].replace('kAttachTicks = 3000;', 'kAttachTicks = 30000;')}), 'attach wait'),
        ('80211 changed beside the wait', lambda e, p, u: (e, p, {**u, 'PianoWifi/PianoWifi80211.h': u['PianoWifi/PianoWifi80211.h'].replace('kScanDoneMs = 2000;', 'kScanDoneMs = 20;')}), 'not the reviewed header'),
        ('fourth file', lambda e, p, u: (e, p + '--- a/PianoWifi/WifiProfile.h\n+++ b/PianoWifi/WifiProfile.h\n', u), 'other than'),
        # WF12
        ('WF12 the radio asked with the lock held', lambda e, p, u: (e, p, {**u, 'PianoWifi/PianoWifi80211.h': u['PianoWifi/PianoWifi80211.h'].replace('if (scanSet && scanAskNeedsProbe(*fState, ask)) {\n    IOLockUnlock(fLock);', 'if (scanSet && scanAskNeedsProbe(*fState, ask)) {')}), 'not the reviewed header'),
        ('WF12 the name kept', lambda e, p, u: (e, p, {**u, 'PianoWifi/PianoWifi80211.h': u['PianoWifi/PianoWifi80211.h'].replace('for (uint32_t i = 0; i < pianowifi::kSsidMax; ++i) ask.ssid[i] = 0;', '')}), 'not the reviewed header'),
        ('WF12 held results probed for', lambda e, p, u: (e, p, {**u, 'PianoWifi/WifiApple80211.h': u['PianoWifi/WifiApple80211.h'].replace('ask.ssidLength && ask.scanType != kScanTypeCached && ', 'ask.ssidLength && ')}), 'WF11'),
        ('WF12 another boundary', lambda e, p, u: (e, p, {**u, 'PianoWifi/WifiAssocSnapshot.h': u['PianoWifi/WifiAssocSnapshot.h'] + '\n'}), 'WifiAssocSnapshot.h'),
        # WF11
        ('WF11 SHA256_8021X accepted', lambda e, p, u: (e, p, {**u, 'PianoWifi/WifiApple80211.h': u['PianoWifi/WifiApple80211.h'].replace('y700Sha256 = flags == 0x400,', 'y700Sha256 = flags == 0x400 || flags == 0x800,')}), 'WF11'),
        ('WF11 SAE bit for SHA256_PSK', lambda e, p, u: (e, p, {**u, 'PianoWifi/WifiApple80211.h': u['PianoWifi/WifiApple80211.h'].replace('(y700Sae ? 2u : 0u)', '(y700Sha256 || y700Sae ? 2u : 0u)')}), 'WF11'),
        ('WF11 the PMK beside the SAE passphrase', lambda e, p, u: (e, p, {**u, 'PianoWifi/WifiApple80211.h': u['PianoWifi/WifiApple80211.h'].replace('network->key_cipher == 10 && !y700Sae && le32(0x1d8) == 32', 'network->key_cipher == 10 && le32(0x1d8) == 32')}), 'WF11'),
        ('WF11 no SAE capability', lambda e, p, u: (e, p, {**u, 'PianoWifi/WifiApple80211.h': u['PianoWifi/WifiApple80211.h'].replace('17, 19, kCapMfp, kCapSae};', '17, 19, kCapMfp};')}), 'WF11'),
        ('WF11 a line beside the rules', lambda e, p, u: (e, p, {**u, 'PianoWifi/WifiApple80211.h': u['PianoWifi/WifiApple80211.h'].replace('constexpr uint32_t kCapBytes = 23;', 'constexpr uint32_t kCapBytes = 24;')}), 'WF11'),
    ]
    refused = 0
    for label, change, why in mutations:
        problems = audit_sources(*change(eth, patch, unchanged), origin)
        if not any(why in x for x in problems): sys.exit(f'self-test: mutation "{label}" not refused for "{why}": {problems}')
        refused += 1
    print(f'ok   source audit: the real sources pass, {refused} mutated copies refused for their reasons')


def build() -> None:
    sys.path.insert(0, '/project/tools/build-support'); import drivers as ref
    OUT, W = Path('/w/out/y700-wifi-net'), Path('/w')
    LLVM = '/usr/lib/llvm-21/bin/'
    run = lambda *a: subprocess.run([str(x) for x in a], check=True, capture_output=True, text=True).stdout
    origin = tomllib.loads((HERE / 'ORIGIN.toml').read_text())
    src = Path('/project/drivers/soc/wifi')
    lines = ''.join(f'{hashlib.sha256(p.read_bytes()).hexdigest()}  ./{p.relative_to(src)}\n'
                    for p in sorted((q for q in src.rglob('*') if q.is_file()), key=lambda q: str(q.relative_to(src)).encode()))
    if (digest := hashlib.sha256(lines.encode()).hexdigest()) != origin['net']['tree_sha256']: sys.exit(f'{src} is not the tree of ORIGIN.toml ({digest})')
    shutil.rmtree('/build/wifinet', ignore_errors=True); shutil.copytree('/project/drivers', '/build/wifinet/drivers')
    core = Path('/build/wifinet/drivers/soc/wifi')
    subprocess.run(['patch', '-p1', '--fuzz=0', '--no-backup-if-mismatch', '-i', HERE / 'net.patch'], cwd=core, check=True, capture_output=True)
    print(f'ok   sources: tree {digest[:16]}..., net.patch applied')
    gen = Path('/build/wifinet/gen'); gen.mkdir()
    wf = runpy.run_path(str(W / 'drivers/Y700Wifi/compile.py'))
    (gen / 'ErhaiWifiBoard.h').write_text(wf['board_header'](tomllib.loads((W / 'data/y700-wifi-board.toml').read_text())))
    wifi = core / 'PianoWifi'
    p = audit_sources((wifi / 'PianoWifiEthernet.cpp').read_text(), (HERE / 'net.patch').read_text(),
                      {n: (core / n).read_text() for n in UNCHANGED}, origin)
    if p: sys.exit(f'source audit: {p}')
    print('ok   source audit: every boot argument through y700net::arg, probe() gated on y700-wifi-net, PianoWifi80211.h reference A\'s but the 600 s attach wait and 4763145\'s scan for a name')
    includes = [gen, wifi, core / 'include', Path('/build/wifinet/drivers/soc/power/include'), ref.INCLUDE]
    ref.sdk_headers()
    shutil.rmtree(OUT, ignore_errors=True); OUT.mkdir(parents=True)
    ref.compile_driver('Y700WifiNet', [wifi / 'PianoWifiEthernet.cpp'], includes, descriptor=HERE / 'Y700WifiNet.json', destination=OUT)
    objects = [OUT / 'Y700WifiNet/PianoWifiEthernet.o']
    print('ok   compiled: PianoWifiEthernet.o')
    defined, undefined = set(), set()
    for o in objects:
        for l in run(LLVM + 'llvm-objdump', '-d', '--no-show-raw-insn', o).splitlines():
            f = l.split()
            if len(f) > 1 and f[1] in ('smc', 'hvc'): sys.exit(f'{o.name}: {f[1]}: {l.strip()}')
        defined |= set(run(LLVM + 'llvm-nm', '-j', '--defined-only', o).split())
        undefined |= set(run(LLVM + 'llvm-nm', '-j', '-u', o).split())
    need = sorted(undefined - defined)
    if (bad := [s for s in need if any(x in s for x in NO_HARDWARE)]): sys.exit(f'a hardware or mapping symbol in a kext that owns no hardware: {bad}')
    kernel = set(run(LLVM + 'llvm-nm', '-j', '--defined-only', '/build/builder/out/k27/kernel.macho').split())
    core_objs = sorted(Path('/w/out/y700-wifi/Y700Wifi').glob('*.o'))
    if not core_objs: sys.exit('no out/y700-wifi/Y700Wifi/*.o: run drivers/Y700Wifi/build.sh first (Y700WifiNet holds its objects)')
    exported = set()
    for o in core_objs: exported |= set(run(LLVM + 'llvm-nm', '-j', '-g', '--defined-only', o).split())
    rows, other = [], []
    for s in need:
        kind = 'kernel' if s in kernel else 'Y700Wifi' if s in exported else 'IONetworkingFamily' if FAMILY.match(s) else None
        if kind is None: other.append(s)
        rows.append(f'{kind or "?"} {s}')
    if other: sys.exit(f'undefined and not the kernel\'s, Y700Wifi\'s or IONetworkingFamily\'s: {other}')
    (OUT / 'imports.txt').write_text('\n'.join(rows) + '\n')
    # 6. One kext: WF's objects unchanged (their glue the one glue), PianoWifiEthernet.o, both descriptors' libraries and personalities.
    wf_spec = json.loads((W / 'out/y700-wifi/Y700Wifi.json').read_text())
    wf_names = json.loads((W / 'out/y700-wifi/Y700Wifi/objects.json').read_text())
    (OUT / 'Y700WifiNet/NativeKextGlue.o').unlink()
    for n in wf_names:
        if (OUT / 'Y700WifiNet' / n).exists(): sys.exit(f'{n}: in both Y700Wifi and Y700WifiNet')
        shutil.copyfile(W / 'out/y700-wifi/Y700Wifi' / n, OUT / 'Y700WifiNet' / n)
    names = [*wf_names, 'PianoWifiEthernet.o']
    (OUT / 'Y700WifiNet/objects.json').write_text(json.dumps(names, indent=1) + '\n')
    spec = json.loads((HERE / 'Y700WifiNet.json').read_text())
    spec['objects'] = 'Y700WifiNet/objects.json'
    spec['libraries'] = dict(sorted({**wf_spec['libraries'], **spec['libraries']}.items()))
    for key, personality in wf_spec['personalities'].items():
        if key in spec['personalities']: sys.exit(f'personality {key} in both descriptors')
        spec['personalities'][key] = dict(personality, CFBundleIdentifier=spec['bundle'])
    (OUT / 'Y700WifiNet.json').write_text(json.dumps(spec, indent=2) + '\n')
    # The same kext without WF's firmware holders as libraries (out/y700-wifi-net/nofw): the desk collection has no __TEXT gap for the
    # holders' 1 MiB parts ("Y700WifiFw6: no room", 2026-12-13), so tools/wifi/link-desk.sh FW=0 links this one. Its core finds no
    # y700-wifi-fw-N resources and serves no firmware (stage 4 cannot begin); the stages that need none and the macOS side are the same.
    nofw = dict(spec, objects='../Y700WifiNet/objects.json', libraries={k: v for k, v in spec['libraries'].items() if not k.startswith('com.y700.driver.Y700WifiFw')})
    (OUT / 'nofw').mkdir(); (OUT / 'nofw/Y700WifiNet.json').write_text(json.dumps(nofw, indent=2) + '\n')
    print(f'ok   one kext {spec["bundle"]}: {len(names)} objects (Y700Wifi\'s {len(wf_names)} unchanged + PianoWifiEthernet.o), '
          f'personalities {", ".join(spec["personalities"])}')
    from_core = sorted(s for s in need if s in exported and s not in kernel)
    print(f'ok   object audit: no smc, no hvc, no mapping; {len(need)} imports: '
          f'{sum(r.startswith("kernel ") for r in rows)} kernel, {len(from_core)} Y700Wifi ({", ".join(from_core)}), '
          f'{sum(r.startswith("IONetworkingFamily ") for r in rows)} IONetworkingFamily')


if __name__ == '__main__':
    if sys.argv[1:2] == ['--self-test']: self_test(sys.argv[2] if len(sys.argv) > 2 else None)
    else: build()
