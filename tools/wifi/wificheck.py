#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Task WF: the tablet's live device tree must describe exactly the Wi-Fi path Y700Wifi was built for: the windows of the core's WifiHw.h
(reference A 403128f) and of our glue, the pins and rails of data/y700-wifi-board.toml, the endpoint and its SMMU stream.
tools/mkadt.py --wifi calls chosen_value() (WIFI=1 in tools/bundle.sh, tablet only); Y700Wifi runs no stage without /chosen/y700-wifi equal
to what it was built for. `wificheck.py LIVE_DTB` prints the facts or the reason for refusing; `wificheck.py --selftest LIVE_DTB` checks
that altered copies are refused (in memory only).

The reader and the window rules are tools/gpuprobe/livecheck.py's (exact paths, enabled nodes and parents, whole compatible strings, 2+2
cells, translation through ranges, exact (base, size))."""
import os, struct, sys, tomllib
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'gpuprobe'))
from livecheck import fdt, one_cell, pairs, translate, cells, Refused  # noqa: E402

PCIE, PORT, EP, PMU = '/soc@0/pcie@1c00000', '/soc@0/pcie@1c00000/pcie@0', '/soc@0/pcie@1c00000/pcie@0/wifi@0', '/wcn7860-pmu'
TLMM = '/soc@0/pinctrl@f100000'
WANT = {   # key: (path, compatible, reg-name or None, (physical base, size)); WifiHw.h kParf/kDbi/kAtu/kConfig/kPhy/kGcc/kTlmm/kSmmu/...
    'parf': (PCIE, 'qcom,pcie-sm8750', 'parf', (0x1c00000, 0x3000)),
    'dbi': (PCIE, 'qcom,pcie-sm8750', 'dbi', (0x40000000, 0xf1d)),
    'atu': (PCIE, 'qcom,pcie-sm8750', 'atu', (0x40001000, 0x1000)),
    'config': (PCIE, 'qcom,pcie-sm8750', 'config', (0x40100000, 0x100000)),
    'phy': ('/soc@0/phy@1c06000', 'qcom,sm8750-qmp-gen3x2-pcie-phy', None, (0x1c06000, 0x2000)),
    'gcc': ('/soc@0/clock-controller@100000', 'qcom,sm8750-gcc', None, (0x100000, 0x1f4200)),
    'tlmm': (TLMM, 'qcom,sm8750-tlmm', None, (0xf100000, 0x102000)),
    'smmu': ('/soc@0/iommu@15000000', 'qcom,sm8750-smmu-500', None, (0x15000000, 0x100000)),
    'drv2': ('/soc@0/rsc@16500000', 'qcom,rpmh-rsc', 'drv-2', (0x16520000, 0x10000)),
    'cmddb': ('/reserved-memory/aop-cmd-db@81c60000', 'qcom,cmd-db', None, (0x81c60000, 0x20000)),
    'aoss': ('/soc@0/power-management@c300000', 'qcom,sm8750-aoss-qmp', None, (0xc300000, 0x400)),
    'ipcc': ('/soc@0/mailbox@406000', 'qcom,sm8750-ipcc', None, (0x406000, 0x1000)),
}
ORDER = ('parf', 'dbi', 'atu', 'config', 'phy', 'gcc', 'tlmm', 'smmu', 'drv2', 'cmddb', 'aoss', 'ipcc')   # /chosen/y700-wifi, then the pins
BOARD = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'data', 'y700-wifi-board.toml')


def phandles(tree):
    out = {}
    for p, props in tree.items():
        if 'phandle' in props: out[one_cell(props, 'phandle', p)] = p
    return out


def gpio(tree, path, key, ph):
    """A <&tlmm N flags> property -> N, refusing anything that is not one specifier on the TLMM."""
    c = cells(tree[path].get(key, b''), f'{path} {key}')
    if len(c) != 3 or ph.get(c[0]) != TLMM: raise Refused(f'{path} {key}: not one TLMM pin')
    return c[1]


def place(blob, board=None):
    tree = fdt(blob)
    root = tree.get('/')
    if root is None or one_cell(root, '#address-cells', '/') != 2 or one_cell(root, '#size-cells', '/') != 2:
        raise Refused('the root does not have 2 address and 2 size cells')
    got = {}
    for key, (path, compat, regname, want) in WANT.items():
        props = tree.get(path)
        if props is None: raise Refused(f'{key}: no node {path}')
        if compat.encode() not in props.get('compatible', b'').split(b'\0'): raise Refused(f'{key}: {path} is not compatible with {compat}')
        for up in [path] + ['/'.join(path.split('/')[:i]) or '/' for i in range(path.count('/'), 0, -1)]:
            if tree.get(up, {}).get('status', b'okay\0') not in (b'okay\0', b'ok\0'): raise Refused(f'{key}: {up} is not enabled')
        parent = path.rsplit('/', 1)[0] or '/'
        pp = tree[parent]
        if one_cell(pp, '#address-cells', parent) != 2 or one_cell(pp, '#size-cells', parent) != 2:
            raise Refused(f'{key}: {parent} does not have 2 address and 2 size cells')
        regs = pairs(props.get('reg', b''), f'{key}: {path} reg')
        if regname is None: i = 0
        else:
            names = props.get('reg-names', b'').split(b'\0')[:-1]
            if names.count(regname.encode()) != 1 or len(names) != len(regs): raise Refused(f'{key}: {path} has no single reg named {regname}')
            i = names.index(regname.encode())
        got[key] = translate(tree, parent, *regs[i], f'{key}: {path}')
        if got[key] != want: raise Refused(f'{key}: {path} is {got[key][0]:#x}+{got[key][1]:#x}, Y700Wifi was built for {want[0]:#x}+{want[1]:#x}')
    # The endpoint, its pins and its stream.
    for p in (PORT, EP, PMU):
        if p not in tree: raise Refused(f'no node {p}')
        if tree[p].get('status', b'okay\0') not in (b'okay\0', b'ok\0'): raise Refused(f'{p} is not enabled')
    if tree[EP].get('compatible') != b'pci17cb,110e\0': raise Refused(f'{EP} is not pci17cb,110e')
    if tree[PMU].get('compatible') != b'qcom,wcn7860-pmu\0': raise Refused(f'{PMU} is not qcom,wcn7860-pmu')
    ph = phandles(tree)
    w = (board or tomllib.load(open(BOARD, 'rb')))['wifi']
    pins = {'wlan_en': gpio(tree, PMU, 'wlan-enable-gpios', ph), 'perst': gpio(tree, PORT, 'reset-gpios', ph), 'wake': gpio(tree, PORT, 'wake-gpios', ph)}
    for k, v in pins.items():
        if v != w[k]: raise Refused(f'{k}: the tree has TLMM {v}, data/y700-wifi-board.toml {w[k]}')
    imap = cells(tree[PCIE].get('iommu-map', b''), f'{PCIE} iommu-map')
    # (requester base, &apps_smmu, stream, mask, length): the SMMU has #iommu-cells = 2
    if one_cell(tree[WANT['smmu'][0]], '#iommu-cells', 'apps SMMU') != 2 or len(imap) % 5: raise Refused(f'{PCIE} iommu-map: not 5-cell entries')
    entries = [(imap[i], ph.get(imap[i + 1]), imap[i + 2], imap[i + 3], imap[i + 4]) for i in range(0, len(imap), 5)]
    if (0x100, WANT['smmu'][0], 0x1401, 0, 1) not in entries: raise Refused(f'{PCIE} iommu-map does not send requester 0x100 to stream 0x1401')
    # The PMU's six supplies: the regulator each names must be the board file's, in the board file's order.
    by_supply = {r['supply']: r['regulator'] for r in w['rails']}
    for supply in ('vddio', 'vddio1p2', 'vddaon', 'vdddig', 'vddrfa1p2', 'vddrfa1p8'):
        c = cells(tree[PMU].get(f'{supply}-supply', b''), f'{PMU} {supply}-supply')
        if len(c) != 1 or c[0] not in ph: raise Refused(f'{PMU}: {supply}-supply is not one phandle')
        name = tree[ph[c[0]]].get('regulator-name', b'').rstrip(b'\0').decode()
        if name != by_supply[supply]: raise Refused(f'{supply}: the tree says {name}, data/y700-wifi-board.toml {by_supply[supply]}')
    return got, pins


def chosen_value(blob):
    """The bytes of /chosen/y700-wifi: the twelve bases in ORDER, WLAN_EN, PERST#, WAKE#, then flags 0."""
    got, pins = place(blob)
    return struct.pack('<16Q', *(got[k][0] for k in ORDER), pins['wlan_en'], pins['perst'], pins['wake'], 0)


def selftest(blob):
    place(blob)
    damaged = [(b'pci17cb,110e\0', b'pci17cb,1107\0'), (b'qcom,sm8750-tlmm\0', b'qcom,sm8650-tlmm\0'), (b'qcom,wcn7860-pmu\0', b'qcom,wcn7850-pmu\0'),
               (b'vreg_s4d_0p85\0', b'vreg_s4d_0p95\0'), (b'qcom,sm8750-aoss-qmp\0', b'qcom,sm8750-aoss-qmq\0')]
    for old, new in damaged:
        assert blob.count(old) >= 1, old
        try: place(blob.replace(old, new, 1))
        except Refused: continue
        sys.exit(f'self-test: an altered tree passed ({old!r} -> {new!r})')
    board = tomllib.load(open(BOARD, 'rb')); board['wifi']['perst'] = 103
    try: place(blob, board); sys.exit('self-test: a board with another PERST# passed')
    except Refused: pass
    print(f'ok   wificheck: the live tree passes, {len(damaged) + 1} altered trees or boards refused')


if __name__ == '__main__':
    if sys.argv[1:2] == ['--selftest']: selftest(open(sys.argv[2], 'rb').read()); sys.exit()
    try: got, pins = place(open(sys.argv[1], 'rb').read())
    except Refused as e: sys.exit(f'refused: {e}')
    print(' '.join(f'{k}={got[k][0]:#x}+{got[k][1]:#x}' for k in ORDER), ' '.join(f'{k}={v}' for k, v in pins.items()))
