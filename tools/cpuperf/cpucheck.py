#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Task C1: the tablet's live device tree must describe exactly the SCMI channel, CPUCP doorbell, perf domains and CPU temperature sensors
Y700CpuPerf was built for (drivers/Y700CpuPerf/Y700CpuPerfHw.h has the same numbers; the driver compares /chosen/y700-cpuperf with them again).

tools/mkadt.py --cpuperf calls chosen_value(); run alone (cpucheck.py LIVE_DTB) it prints what it found or the reason for refusing.
Uses tools/gpuprobe/livecheck.py's parser (a malformed blob, a node or property seen twice: refused) and its rules (exact paths, enabled,
whole compatible strings, 2+2 cells where the reg is translated). What must hold:
  - /firmware/scmi: compatible arm,scmi, enabled; mbox-names "tx", "rx"; mboxes = <&M 0 &M 2> with M the node /soc@0/mailbox@16430000
    (qcom,sm8750-cpucp-mbox) whose second reg entry is 0x17830000 + 0x8000: tx channel 0, doorbell 0x17830000 + 0x100 + 8 * 0 + 4;
    shmem = <&T &R> with T /soc@0/sram@17b4e000/scp-sram-section@0 (arm,scmi-shmem) reg <0 0x200>, under /soc@0/sram@17b4e000 (mmio-sram,
    reg 0x17b4e000 + 0x400, 1 + 1 cells, ranges <0 0x0 0x17b4e000 0x400>): the tx channel at 0x17b4e000 + 0x200.
  - /firmware/scmi/protocol@13: reg 0x13, a phandle P. Exactly eight /cpus/cpu@* nodes, MPIDR 0x0..0x500 and 0x10000, 0x10100; each has
    power-domain-names with "perf" and that entry of power-domains is <P 0> for Aff2 0 and <P 1> for Aff2 1.
  - /soc@0/thermal-sensor@c228000 and @c229000 (qcom,sm8750-tsens), first reg 0x1000 at that address, #qcom,sensors 15 and 7; the
    thermal zones cpu-0-*-thermal and cpuss-0-*-thermal use exactly sensors 1-14 of the first, cpu-1-* and cpuss-1-* exactly 1-6 of the
    second, and no zone named so uses another sensor."""
import importlib.util, re, struct, sys
from pathlib import Path
_spec = importlib.util.spec_from_file_location('y700_gpu_livecheck', Path(__file__).resolve().parent.parent / 'gpuprobe' / 'livecheck.py')
_g = importlib.util.module_from_spec(_spec); _spec.loader.exec_module(_g)
Refused, fdt, cells, one_cell, pairs, translate = _g.Refused, _g.fdt, _g.cells, _g.one_cell, _g.pairs, _g.translate

SHMEM, MBOX_TX, DOORBELL = 0x17b4e000, 0x17830000, 0x104
TSENS = ((0xc228000, 15, 0x7ffe), (0xc229000, 7, 0x7e))


def enabled(tree, path, what):
    if tree.get(path, {}).get('status', b'okay\0') not in (b'okay\0', b'ok\0'): raise Refused(f'{what}: {path} is not enabled')


def node(tree, path, compat, what):
    p = tree.get(path)
    if p is None: raise Refused(f'{what}: no node {path}')
    if compat and compat.encode() not in p.get('compatible', b'').split(b'\0'): raise Refused(f'{what}: {path} is not compatible with {compat}')
    enabled(tree, path, what)
    return p


def place(blob):
    """-> dict of what was found, equal to what the driver was built for, or raises Refused."""
    tree = fdt(blob)
    byhandle = {}
    for path, props in tree.items():
        if 'phandle' in props:
            h = one_cell(props, 'phandle', path)
            if h in byhandle: raise Refused(f'phandle {h:#x} twice')
            byhandle[h] = path
    scmi = node(tree, '/firmware/scmi', 'arm,scmi', 'scmi')
    if scmi.get('mbox-names') != b'tx\0rx\0': raise Refused('scmi: mbox-names is not "tx", "rx"')
    mb = cells(scmi.get('mboxes', b''), 'scmi mboxes')
    if len(mb) != 4 or mb[0] != mb[2] or (mb[1], mb[3]) != (0, 2): raise Refused(f'scmi: mboxes {mb} is not <&cpucp 0 &cpucp 2>')
    mpath = byhandle.get(mb[0])
    if mpath != '/soc@0/mailbox@16430000': raise Refused(f'scmi: the mailbox is {mpath}')
    m = node(tree, mpath, 'qcom,sm8750-cpucp-mbox', 'mailbox')
    if one_cell(m, '#mbox-cells', mpath) != 1: raise Refused('mailbox: #mbox-cells is not 1')
    regs = pairs(m.get('reg', b''), 'mailbox reg')
    if len(regs) != 2: raise Refused('mailbox: not two reg entries (rx, tx)')
    tx = translate(tree, '/soc@0', *regs[1], 'mailbox tx')
    if tx != (MBOX_TX, 0x8000): raise Refused(f'mailbox: tx registers at {tx[0]:#x}+{tx[1]:#x}, built for {MBOX_TX:#x}+0x8000')
    sh = cells(scmi.get('shmem', b''), 'scmi shmem')
    if len(sh) != 2: raise Refused('scmi: shmem is not two channels')
    tpath = byhandle.get(sh[0])
    sram = '/soc@0/sram@17b4e000'
    if tpath != sram + '/scp-sram-section@0': raise Refused(f'scmi: the tx channel is {tpath}')
    t = node(tree, tpath, 'arm,scmi-shmem', 'tx channel')
    s = node(tree, sram, 'mmio-sram', 'sram')
    if one_cell(s, '#address-cells', sram) != 1 or one_cell(s, '#size-cells', sram) != 1: raise Refused('sram: not 1 address and 1 size cell')
    if translate(tree, '/soc@0', *pairs(s.get('reg', b''), 'sram reg')[0], 'sram') != (SHMEM, 0x400): raise Refused('sram: not 0x17b4e000+0x400')
    if cells(s.get('ranges', b''), 'sram ranges') != (0, 0, SHMEM, 0x400): raise Refused('sram: ranges is not <0 0 0x17b4e000 0x400>')
    if cells(t.get('reg', b''), 'tx channel reg') != (0, 0x200): raise Refused('tx channel: reg is not <0 0x200>')
    rpath = byhandle.get(sh[1])
    if rpath != sram + '/scp-sram-section@200': raise Refused(f'scmi: the rx channel is {rpath}')
    rx = node(tree, rpath, 'arm,scmi-shmem', 'rx channel')
    if cells(rx.get('reg', b''), 'rx channel reg') != (0x200, 0x200): raise Refused('rx channel: reg is not <0x200 0x200> (apart from tx)')
    proto = node(tree, '/firmware/scmi/protocol@13', None, 'perf protocol')
    if one_cell(proto, 'reg', 'protocol@13') != 0x13: raise Refused('protocol@13: reg is not 0x13')
    P = one_cell(proto, 'phandle', 'protocol@13')
    cpus = sorted(p for p in tree if re.fullmatch(r'/cpus/cpu@[0-9a-f]+', p))
    want_cpus = ['/cpus/cpu@' + x for x in ('0', '100', '200', '300', '400', '500', '10000', '10100')]
    if cpus != sorted(want_cpus): raise Refused(f'cpus: {cpus}')
    for c in cpus:
        props = tree[c]; enabled(tree, c, c)
        reg = cells(props.get('reg', b''), f'{c} reg')
        if len(reg) != 2: raise Refused(f'{c}: reg is not two cells')
        mpidr = reg[0] << 32 | reg[1]
        if f'/cpus/cpu@{mpidr:x}' != c: raise Refused(f'{c}: reg {mpidr:#x} is not its name')
        names = props.get('power-domain-names', b'').split(b'\0')[:-1]
        pd = cells(props.get('power-domains', b''), f'{c} power-domains')
        if names.count(b'perf') != 1: raise Refused(f'{c}: no single "perf" power domain')
        # each entry is <phandle cells...>: psci has 0 cells, perf (protocol@13, #power-domain-cells 1) has 1; walk them in order
        at, entries = 0, []
        for _ in names:
            if at >= len(pd): raise Refused(f'{c}: power-domains shorter than its names')
            h = pd[at]; target = byhandle.get(h)
            n = one_cell(tree[target], '#power-domain-cells', target) if target else None
            if n is None: raise Refused(f'{c}: power domain phandle {h:#x} unknown')
            entries.append(pd[at:at + 1 + n]); at += 1 + n
        if at != len(pd): raise Refused(f'{c}: power-domains longer than its names')
        perf = entries[names.index(b'perf')]
        if perf != (P, (mpidr >> 16) & 0xff): raise Refused(f'{c}: perf domain {perf}, want <protocol@13 {(mpidr >> 16) & 0xff}>')
    zones = {}
    for path, props in tree.items():
        if not (mz := re.fullmatch(r'/thermal-zones/(cpu|cpuss)-([01])-[0-9-]+-thermal', path)): continue
        ts = cells(props.get('thermal-sensors', b''), f'{path} thermal-sensors')
        if len(ts) != 2: raise Refused(f'{path}: not one sensor')
        zones.setdefault(int(mz.group(2)), []).append((byhandle.get(ts[0]), ts[1]))
    masks = []
    for k, (base, count, mask) in enumerate(TSENS):
        path = f'/soc@0/thermal-sensor@{base:x}'
        p = node(tree, path, 'qcom,sm8750-tsens', f'tsens{k}')
        if translate(tree, '/soc@0', *pairs(p.get('reg', b''), f'{path} reg')[0], path) != (base, 0x1000): raise Refused(f'{path}: TM window is not {base:#x}+0x1000')
        if one_cell(p, '#qcom,sensors', path) != count: raise Refused(f'{path}: not {count} sensors')
        got = zones.get(k, [])
        if {z[0] for z in got} != {path}: raise Refused(f'cluster {k} zones use sensors of {sorted({str(z[0]) for z in got})}, not only {path}')
        m = 0
        for _, s in got: m |= 1 << s
        if m != mask or len(got) != bin(mask).count('1'): raise Refused(f'cluster {k} zones use sensors {m:#x}, built for {mask:#x}')
        masks.append(m)
    return dict(shmem=SHMEM, doorbell=MBOX_TX + DOORBELL, tsens0=TSENS[0][0], tsens1=TSENS[1][0], masks=masks[1] << 32 | masks[0])


def chosen_value(blob):
    """The bytes of /chosen/y700-cpuperf (drivers/Y700CpuPerf/Y700CpuPerfHw.h Place): shmem, doorbell, tsens0, tsens1, masks, flags 0."""
    g = place(blob)
    return struct.pack('<6Q', g['shmem'], g['doorbell'], g['tsens0'], g['tsens1'], g['masks'], 0)


if __name__ == '__main__':
    try:
        g = place(open(sys.argv[1], 'rb').read())
    except Refused as e:
        sys.exit(f'refused: {e}')
    print(' '.join(f'{k}={v:#x}' for k, v in g.items()))
