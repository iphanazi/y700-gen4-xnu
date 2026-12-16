#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""rc1-report.py KLOG USB ARGS [NAME]: task RC1 (docs/status/rc1.md), the rules rc1 and (WF12, docs/status/wf12.md: NAME daily2...) daily2 of
tools/on-tablet.sh judge. For daily2 the store is judged by the shell (w1t3-daily's rule), not here. One tablet run tries many things, so
every part is judged and printed, whatever the others say. KLOG: the decoded retained log; USB: the USB console's text (may be missing);
ARGS: the image's boot line (may be empty: then the drivers' own lines say what the image was).

Each line starts with OK, FAILED, NOT TRIED (the run does not say: nobody did it) or NOTE. Then, for the judge: '@failed REASON', '@todo
REASON' and '@wpa3' (a WPA3 join was authorized). Nothing private is printed: no network name, no address, no raw line that could hold one."""
import re, sys
from pathlib import Path

ONE_THREAD_MS = 41          # docs/status/d1.md: a whole-panel copy by one thread, measured; by six 8-9 ms
MOTION_FPS = 5.0            # a stats window with fewer new frames a second says nothing about motion
DESK_MIB = 1024             # the BO pool before G10: GPU memory must go past it for the run to say something
failed, todo = [], []


def read(p):
    return Path(p).read_bytes().decode('utf-8', 'replace').splitlines() if p and Path(p).is_file() else []


klog, usb, args = read(sys.argv[1]), read(sys.argv[2]), sys.argv[3]
name = sys.argv[4] if len(sys.argv) > 4 else 'rc1'
daily, old = name.startswith('daily2'), name.startswith('daily2-wf11')     # old: the fallback, without WF12's Wi-Fi


def best(pattern):
    """The matches of PATTERN in the log that has more of them (the USB console on a tie): the retained log loses its middle and decays,
    the USB console starts late and ends with the cable."""
    r = re.compile(pattern)
    a, b = ([m for m in map(r.search, log) if m] for log in (usb, klog))
    return a if len(a) >= len(b) else b


def both(pattern):
    r = re.compile(pattern)
    return any(r.search(l) for log in (usb, klog) for l in log)


def arg(name):
    v = [w[len(name) + 1:] for w in args.split() if w.startswith(name + '=')]
    return v[-1] if v else None


def say(word, text, why=None):
    print(f'{word}: {text}')
    if word == 'FAILED': failed.append(why or text)
    if word == 'NOT TRIED': todo.append(why or text)


def median(pairs):
    """The weighted median of (value, weight)."""
    pairs = sorted(pairs); half = sum(w for _, w in pairs) / 2; at = 0
    for v, w in pairs:
        at += w
        if at >= half: return v
    return 0


def image():
    want = [('data-persist', '2' if daily else '0'), ('y700-wifi', '8'), ('y700-wifi-net', '2'), ('y700-gpu-stage', '9')]
    if daily: want += [('y700-data-required', '1'), ('y700-dmt', '6'), ('y700-gpu-mem', None),      # Codex WF12: the PHY and the GPU mode of the name
                       ('y700-wifi-phy', {'daily2-vht': '2', 'daily2-ht40': '1', 'daily2-ht20': '4'}.get(name))]
    if args:
        bad = [f'{n}={v}' if v else f'no {n}' for n, v in want if arg(n) != v]
        if bad: say('FAILED', f'image: the boot line is not {"daily2" if daily else "rc1"}\'s (expected: {", ".join(bad)})')
    safe = arg('y700-gpu-mem') == 'pool' if args else both(r'Y700A830: gpu mem: pool \(')
    threads = int(arg('y700-dmt') or 0) if args else (6 if both(r'Y700Display: .*bands: y700-dmt') else 0)
    cap = {'0': 'legacy rates', '1': 'HT', '2': 'VHT at most', '4': 'HT at 20 MHz'}.get(arg('y700-wifi-phy') or '3')
    if daily:
        print(f'image: {name} ({"Wi-Fi as in rc1, without WF12" if old else "Wi-Fi with WF12"}{"; PHY capped: " + cap if cap else ""}; '
              f'{"GPU memory pool" if safe else "paged GPU memory"}, a copy by {threads or "one"} thread{"s" if threads else ""}; the Data store)')
        return safe, threads
    print(f'image: {"rc1-safe (GPU memory pool" if safe else "rc1 (paged GPU memory"}, '
          f'{"a copy by " + str(threads) + " threads" if threads else "a copy by one thread"})')
    return safe, threads


def wifi():
    ev = best(r'PianoWifi(?:80211)?: (?:en\d+: )?(?:PianoWifiMenuJoinProfile: menu join profile set'
              r'|level 7: the PHY: (?P<phy>\w+)'
              r'|level 7: the PHY link: (?P<link>\d+ Mbit/s, MCS \d+, \d+ MHz, \d+ stream\(s\))'
              r'|level 7: WF11: the candidate\'s security: AKM (?P<akm>\d+)'
              r'|level [78]: WF11: (?:SAE: )?(?P<bad>the access point\'s confirm does NOT verify|no completed four-way handshake'
              r'|the handshake gives up \(reason \d+\)|AKM \d+, but no PMK)'
              r'|level 7: the association answer: status (?P<status>\d+)'
              r'|(?P<refused>ASSOCIATE refused)'
              r'|association state (?P<auth>authorized) \(channel (?P<ch>\d+)(?:, (?P<mhz>\d+) MHz, phy (?P<kind>\d), mcs (?P<mcs>\d+), nss (?P<nss>\d+), '
              r'rssi -?\d+, rate (?P<rate>\d+))?'
              # WF12's lines and the level 8 status every 5 s: what the link did
              r'|level 7: WF12: (?P<back>status 30): the access point|level 7: WF12: our deauthentication goes out (?P<bye>protected|unprotected)'
              r'|level 8 [^:]*: WF12: since this association: (?P<uni>\d+) frame\(s\) to our address; DHCP sent (?P<dis>\d+) discover (?P<req>\d+) request, '
              r'got (?P<off>\d+) offer (?P<ack>\d+) ack \d+ nak \(first sent at (?P<t0>\d+) ms, first ack at (?P<t1>\d+) ms'
              r'|level 8 [^:]*: over the last \d+ ms: in (?P<kin>\d+) kbit/s \(\d+ frames\), out (?P<kout>\d+) kbit/s'
              r'|level 8 [^:]*: block-ack agreements [^:]*: this association (?P<ba>\d+) request\(s\), (?P<baok>\d+) accepted)'
              r'|(?P<dhcp>Y700WIFI DHCP: en\d+ has \d)')
    joins, refused, dhcp = [], 0, False
    for m in ev:
        g = m.groupdict()
        if 'menu join profile set' in m.group(0): joins.append(dict(phy='?', link='', akm=2, bad='', ok=False, dhcp=False, ch='', back=0, bye='', seen=None, best=(0, 0), ba=None)); continue
        if g['refused']: refused += 1; continue
        if g['dhcp']:
            dhcp = True
            if joins: joins[-1]['dhcp'] = True
            continue
        if not joins: continue
        j = joins[-1]
        for k in ('phy', 'link', 'bad'):
            if g[k]: j[k] = g[k]
        if g['akm']: j['akm'] = int(g['akm'])
        if g['status'] and g['status'] != '0': j['bad'] = f'the access point answered status {g["status"]}'
        if g['back']: j['back'] += 1
        if g['bye'] and not j['ok'] and len(joins) > 1: joins[-2]['bye'] = g['bye']     # the menu's next join is set before the last one is left
        elif g['bye']: j['bye'] = g['bye']
        if g['uni'] and j['ok']: j['seen'] = {k: int(g[k]) for k in ('uni', 'dis', 'req', 'off', 'ack', 't0', 't1')}
        if g['kin'] and j['ok']: j['best'] = (max(j['best'][0], int(g['kin'])), max(j['best'][1], int(g['kout'])))
        if g['ba'] and j['ok']: j['ba'] = (int(g['ba']), int(g['baok']))
        if g['auth']:
            j['ok'] = True; j['ch'] = g['ch']
            if g['kind']:     # the access point that was joined: the PHY lines above it may be another candidate's (rc1's join 2: HE 1201 printed for HT 144)
                j['phy'] = {'0': 'legacy', '1': 'HT', '2': 'VHT', '3': 'HE'}.get(g['kind'], '?')
                j['link'] = f'{g["rate"]} Mbit/s, MCS {g["mcs"]}, {g["mhz"]} MHz, {g["nss"]} stream(s)'
    kinds = {2: 'WPA2', 6: 'PSK-SHA256', 8: 'WPA3 (SAE)'}
    for n, j in enumerate(joins, 1):
        k = kinds.get(j['akm'], f'AKM {j["akm"]}')
        if j['ok']:
            d = (f'DHCP address: yes, after {j["seen"]["t1"]} ms' if j['seen'] and j['seen']['ack'] else 'DHCP address: yes' if j['dhcp'] else 'DHCP address: not logged (only the first one of a boot is)' if dhcp else 'DHCP address: none')
            print(f'Wi-Fi join {n}: {k}, joined; PHY {j["phy"]}, {j["link"] or "rate not logged"}, channel {j["ch"]}; {d}')
            w, b, (i, o) = j['seen'], j['ba'], j['best']
            if i or o or b or w:
                print(f'  the link: best 5 s {i / 1000:.1f} Mbit/s in, {o / 1000:.1f} out' + (f'; block-ack requests {b[0]}, accepted {b[1]}' if b else '')
                      + (f'; {w["uni"]} frames to us, DHCP {w["dis"]} discover {w["req"]} request, {w["off"]} offer {w["ack"]} ack' if w else '')
                      + (f'; waited {j["back"]} time(s) for the access point (status 30)' if j['back'] else '') + (f'; left {j["bye"]}' if j['bye'] else ''))
            if w and not w['ack'] and w['dis'] + w['req'] >= 3 and not j['dhcp']:
                say('FAILED', f'Wi-Fi: join {n} asked for an address {w["dis"] + w["req"]} times and got none (channel {j["ch"]}, {j["phy"]})')
        else: print(f'Wi-Fi join {n}: {k}, NOT joined{": " + j["bad"] if j["bad"] else ""}')
    if refused: say('NOTE', f'Wi-Fi: our driver refused {refused} join request(s) of macOS (ASSOCIATE refused)')
    if not joins:
        if refused: say('FAILED', 'Wi-Fi: no join request got past our driver')
        elif not both(r'PianoWifi80211: en\d+: the controller is registered'):
            say('FAILED', 'Wi-Fi: the controller never registered, so the menu could not work')
        else: say('NOT TRIED', 'Wi-Fi: no network was picked in the menu')
        return
    done = [j for j in joins if j['ok']]
    if done and not dhcp: say('FAILED', 'Wi-Fi: joined, but DHCP gave no address')
    if any(j['phy'] == 'legacy' for j in done): say('FAILED', 'Wi-Fi: a join ran at the legacy rates (no HT/HE)')
    if daily and not old:
        if any(j['bye'] == 'unprotected' and j['akm'] != 2 for j in joins): say('NOTE', 'Wi-Fi: a WPA3 network was left with an unprotected deauthentication (no key yet)')
        if any(j['back'] for j in joins): say('NOTE', 'Wi-Fi: an access point still held our last association (status 30): the join waited for it')
    if any(j['ok'] and j['akm'] == 2 for j in joins): say('OK', 'Wi-Fi: the WPA2 network was joined')
    elif any(j['akm'] == 2 for j in joins): say('FAILED', 'Wi-Fi: the WPA2 network was not joined')
    else: say('NOT TRIED', 'Wi-Fi: no WPA2 network was tried')
    sae = [j for j in joins if j['akm'] == 8]
    if any(j['ok'] for j in sae): say('OK', 'Wi-Fi: the WPA3 network was joined by SAE'); print('@wpa3')
    elif sae: say('FAILED', f'Wi-Fi: the WPA3 join failed{": " + sae[-1]["bad"] if sae[-1]["bad"] else ""}', 'Wi-Fi: the WPA3 join failed')
    elif any(j['ok'] and j['akm'] == 6 for j in joins): say('NOT TRIED', 'Wi-Fi: a network was joined by PSK-SHA256, none by SAE (WPA3)'); print('@wpa3')
    elif any(j['akm'] == 6 for j in joins): say('FAILED', 'Wi-Fi: the PSK-SHA256 join failed')
    else: say('NOT TRIED', 'Wi-Fi: no WPA3 network was tried')


def hidden():
    """WF12: the scans for a hidden network's name (Other Network...), and whether the name came back."""
    rows = best(r"PianoWifiNamedScanV1 a scan for a name of \d+ byte\(s\) the list did not name: the radio's scans -> (-?\d+) \([^)]*\) after (\d+) ms; "
                r'\d+ network\(s\) in the list, the name (NOT )?in it')
    if not rows: say('NOT TRIED', 'Wi-Fi: no hidden network was asked for (Other Network...)'); return
    ms, found = max(int(m.group(2)) for m in rows), [m for m in rows if m.group(1) == '0' and not m.group(3)]
    if found: say('OK', f'Wi-Fi: a hidden network answered its name ({len(found)} of {len(rows)} scans, the slowest {ms} ms)')
    elif any(m.group(1) != '0' for m in rows): say('FAILED', f'Wi-Fi: the scans for a hidden name did not run to their end ({len(rows)}, the slowest {ms} ms)')
    else:
        n = best(r'WF12: still nameless in the list: (\d+) on 5 GHz channels probed, (\d+) on 5 GHz channels we may not probe \(radar\), (\d+) on 2.4 GHz')
        say('FAILED', f'Wi-Fi: no access point answered the hidden name ({len(rows)} scans)' + (f'; still nameless: {n[-1].group(1)} on 5 GHz, '
            f'{n[-1].group(2)} on radar channels we may not probe, {n[-1].group(3)} on 2.4 GHz' if n else ''), 'Wi-Fi: no access point answered the hidden name')


def gpu(safe):
    if not both(r'Y700A830: stage 9 PASS'):
        say('FAILED', 'GPU: the bring-up did not finish (no "stage 9 PASS"'
            + (': S3 SMMU FAIL)' if both(r'Y700A830: .*S3 SMMU FAIL') else ')'), 'GPU: the bring-up did not finish')
        return
    allocs = len(best(r'Y700A830: gpu BoAlloc refused'))
    trouble = best(r'Y700A830: .*(GPU LOST|RECOVER [1-9]|recovery done|hang snapshot 1/3)')
    if trouble: say('FAILED', f'GPU: {len(trouble)} hang or recovery line(s), the first: {trouble[0].group(1)}', 'GPU: it hung or was restarted')
    if safe:
        rows = [tuple(map(int, m.groups())) for m in best(r'MEM pool (\d+) used (\d+) .*\bvm (\d+).*\| pool mode')]
        if not rows: say('FAILED', 'GPU memory: no "pool mode" figures in the log'); return
        used, peak = max(r[1] for r in rows), max(r[2] for r in rows)
        print(f'GPU memory: pool of {rows[-1][0]} MiB, at most {used} MiB used; all GPU memory now {rows[-1][2]} MiB, peak {peak} MiB; refused {allocs}')
        if allocs: say('FAILED', f'GPU memory: {allocs} allocation(s) refused')
    else:
        rows = [tuple(map(int, m.groups())) for m in best(r'MEM pool .*\| paged (\d+)/(\d+) MiB peak (\d+) pt (\d+) KiB refused (\d+) grow (\d+)')]
        if not rows:
            say('FAILED', 'GPU memory: no "paged" figures in the log' + (': it ran in pool mode' if both(r'\| pool mode') else '')); return
        cap, peak, refused, grow = rows[-1][1], max(r[2] for r in rows), max(r[4] for r in rows), max(r[5] for r in rows)
        print(f'GPU memory: paged; mapped {rows[-1][0]} MiB at the end, peak {peak} MiB, cap {cap} MiB; page tables {rows[-1][3]} KiB; '
              f'refused {refused + allocs} (mappings {refused}, allocations {allocs}), table growth failures {grow}')
        if grow: say('FAILED', f'GPU memory: {grow} page-table growth(s) failed')
        if refused + allocs:     # the last 1536 MiB (a quarter of a smaller cap) are WindowServer's alone
            if peak >= cap - min(1536, cap // 4) - 256: say('NOTE', 'GPU memory: refusals near the cap: the cap did its work (an app was refused, WindowServer kept)')
            else: say('FAILED', 'GPU memory: refusals although the cap was far away')
    if peak <= DESK_MIB: say('NOT TRIED', f'GPU memory: never past {DESK_MIB} MiB (peak {peak}): open more apps and tabs')
    elif not any(f.startswith('GPU') for f in failed): say('OK', f'GPU memory: past {DESK_MIB} MiB (peak {peak}) without a hang')


def display(threads):
    f = r'([0-9.]+)'
    w = [tuple(float(x or 0) for x in m.groups()) for m in best(
        rf'Y700Display: {f} s: frames (\d+) .*copy ms p50/p95/max (\d+)/(\d+)/{f} \(read \d+ write \d+\), fps {f}, busy \d+%(?:, bands (\d+): (\d+)/(\d+) serial)?')]
    if not w:
        say('FAILED', 'display: no statistics line' + (' (WindowServer drew nothing?)' if not both('NativeGopDisplay: first copy ') else '')); return
    mv = [r for r in w if r[5] >= MOTION_FPS]
    par, ser = int(sum(r[7] for r in w)), int(sum(r[8] for r in w))
    if not mv: say('NOT TRIED', f'display: {len(w)} statistics lines, but nothing moved (under {MOTION_FPS:.0f} fps): drag windows and scroll'); return
    p50, p95 = median([(r[2], r[1]) for r in mv]), median([(r[3], r[1]) for r in mv])
    print(f'display: while things moved ({len(mv)} of {len(w)} lines): copy p50 {p50:.0f} ms, p95 {p95:.0f} ms, slowest {max(r[4] for r in mv):.0f} ms; '
          f'fps {median([(r[5], 1) for r in mv]):.1f} (median), {max(r[5] for r in mv):.1f} (best)'
          + (f'; copies by {threads} threads {par}, by one {ser}' if threads else ''))
    if not threads: say('OK', 'display: statistics there, one copy thread (as before D1)')
    elif par <= ser: say('NOT TRIED', f'display: the gate mostly kept the copy on one thread ({par} of {par + ser} were parallel): this says little about the {threads}-thread copy')
    elif p50 > ONE_THREAD_MS / 2: say('FAILED', f'display: the {threads}-thread copy is not faster (p50 {p50:.0f} ms; one thread takes about {ONE_THREAD_MS})')
    else: say('OK', f'display: the {threads}-thread copy works (p50 {p50:.0f} ms; one thread takes about {ONE_THREAD_MS})')


def lock():
    off, on = False, 0
    for m in best(r'NativeGopDisplay: display (on|off)(?!\w)\s*$'):
        if m.group(1) == 'off': off = True
        elif off: off = False; on += 1
    if on: say('OK', f'lock and wake: the display went off and came back {on} time(s)')
    elif off: say('FAILED', 'lock and wake: the display went off and did not come back')
    else: say('NOT TRIED', 'lock and wake: the display never went off')


def store():
    if both(r'Y700UfsStore|Y700Ufs: (WRITE|SYNCHRONIZE)|NativeRamBlock: Data store state [1-9]') or (args and arg('data-persist') != '0'):
        say('FAILED', 'UFS store: the log shows the store, a UFS write or another data mode: see the Y700Ufs and NativeRamBlock lines')
    elif not both(r'NativeRamBlock: Data is volatile this boot \(state 0, data-persist=0\)'):
        say('FAILED', 'UFS store: the line that Data is on the RAM disk is missing')
    else: say('OK', 'UFS store: not touched (Data on the RAM disk, no UFS write)')
    full = [int(m.group(1)) + int(m.group(2)) for m in best(r'NativeRamBlock: volatile: .*writes refused: (\d+) no space, (\d+) no memory')]
    if full and max(full): say('NOTE', f'the RAM disk was full: {max(full)} writes refused (apps may have failed for that alone)')


def ending():
    if both(r'panic\('): say('FAILED', 'panic: the kernel panicked')
    else: say('OK', 'panic: none')
    # one decayed bit is enough to spoil a character (m2j: a NUL for the first space), so either half of the line will do
    if both(r'piano-reset-after:.\d+.s.reached|reached, PSCI SYSTEM_RESET'): say('OK', 'end: the timed reset')
    elif both(r'piano-psci-halt: PE_halt_restart\([01]\)'): say('OK', 'end: powered off or restarted from macOS')
    else: say('FAILED', 'end: neither the timed reset nor a power-off: the tablet froze, reset by itself, or somebody held the power button')


safe, threads = image()
wifi()
if daily and not old: hidden()
gpu(safe); display(threads); lock(); ending()
if not daily: store()
for x in failed: print('@failed', x)
for x in todo: print('@todo', x)
