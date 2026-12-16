#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Task G1 (docs/gpu-g1.md section 4): the GPU facts of the tablet's live device tree next to the values the two reference
drivers compile in, one line each: `same`, `DIFFERS` or `not in tree`. Read only.

  dtfacts.py LIVE_DTB              (the build host's inputs/y700-live.dtb)
  dtfacts.py --selftest LIVE_DTB   the live tree and altered copies of it, in memory only

Reference values: onepluspad-2pro-macos@403128f drivers/soc/gpu/erhai/ErhaiGpuInputs.h ("A", line given) and
tb322fc-unixnu-macos@8341b1c package/Tb322fcA830/Tb322fcGpuInputs.h ("T", line given). Interrupts are compared as GIC INTIDs
(SPI + 32). Nodes are found at fixed paths and through phandles, never by searching names; tools/gpuprobe/livecheck.py's
reader refuses a malformed tree, and a missing or malformed property is a refusal, not a traceback. Exit 1 when a node is missing,
a property is malformed, or the masters are not as S3 needs them: exactly the GPU (SIDs 0, 1) and the GMU (SID 5) behind the GPU
SMMU and nothing else for them, UFS exactly at SID 0x60 and the display exactly at SID 0x800 mask 2 on the apps SMMU (every node
with an iommus property is read); other differences
are printed, not fatal (docs/gpu-g1.md decides)."""
import os, struct, sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'gpuprobe'))
from livecheck import fdt, Refused  # noqa: E402

GPU, GMU, SMMU = '/soc@0/gpu@3d00000', '/soc@0/gmu@3d37000', '/soc@0/iommu@3da0000'
APPS_SMMU, UFS, DISPLAY = '/soc@0/iommu@15000000', '/soc@0/ufs@1d84000', '/soc@0/display-subsystem@ae00000'
# name: (A value, A line, T value, T line)
REF = {
    'gpu reg': ((0x3d00000, 0x40000), 9, (0x3d00000, 0x40000), 7),
    'cx_mem (CX_MISC)': ((0x3d9e000, 0x2000), 12, (0x3d9e000, 0x2000), 10),
    'cx_dbgc': ((0x3d61000, 0x3000), 11, (0x3d61000, 0x3000), 9),
    'gmu reg': ((0x3d37000, 0x68000), 13, (0x3d37000, 0x68000), 11),
    'gpucc reg': ((0x3d90000, 0x9800), 15, (0x3d90000, 0x9800), 13),
    'gcc reg': ((0x100000, 0x1f4200), 16, (0x100000, 0x1f4200), 14),
    'gpu smmu reg': ((0x3da0000, 0x40000), 17, (0x3da0000, 0x40000), 15),
    'cmd-db': ((0x81c60000, 0x20000), 18, (0x81c60000, 0x20000), 16),
    'smem': ((0x81d00000, 0x200000), 19, (0x81d00000, 0x200000), 17),
    'zap region': ((0x9b09a000, 0x2000), 20, (0x9b09a000, 0x2000), 18),
    'qfprom': ((0x221c8000, 0x1000), 21, (0x221c8000, 0x1000), 19),
    'speed bin (offset, bits)': ((0x138, 9), 35, (0x138, 9), 45),
    'chip id (compatible)': (0x44050001, 24, 0x44050001, 31),
    'gpu irq': (332, 25, 332, 32),
    'cx host irq': (112, 26, 112, 33),
    'gmu hfi, gmu irqs': ((336, 337), 27, (336, 337), 34),
    'smmu global irq': (706, 29, 706, 36),
    'smmu cb0..3 irqs': ((710, 711, 712, 713), 31, (710, 711, 712, 713), 38),
    'scm wait-queue irq': (0, 45, 994, 39),
    'sids gpu, lpac / gmu': ((0, 1, 5), 32, (0, 1, 5), 41),
    'rsc drv-2': ((0x16520000, 0x10000), 41, (0x16520000, 0x10000), 26),
    'aoss msgram': ((0xc300000, 0x400), 42, (0xc300000, 0x400), 27),
    'ipcc': ((0x406000, 0x1000), 43, (0x406000, 0x1000), 28),
    'tsens (gpuss)': ((0xc22a000, 0x1ff), 44, (0xc22a000, 0x1ff), 29),
    'gmu levels (kHz, vlvl)': (((500000, 0x40), (650000, 0x80)), 54, ((500000, 0x40), (650000, 0x80)), 62),
}


def u32(v):
    return list(struct.unpack('>%dI' % (len(v) // 4), v))


def strs(v):
    return v.rstrip(b'\0').decode().split('\0') if v else []


def report(t):
    """The comparison as lines, and the exit status (1 when a node is missing). Raises on a malformed property."""
    out = []
    ph = {u32(p['phandle'])[0]: k for k, p in t.items() if 'phandle' in p}
    missing = [n for n in (GPU, GMU, SMMU, APPS_SMMU, UFS, DISPLAY) if n not in t]
    if missing:
        return ['missing nodes: ' + ', '.join(missing)], 1

    def regs(node):
        r = u32(t[node]['reg'])
        if not r or len(r) % 4:
            raise ValueError(f'{node} reg is not whole (address, size) pairs of 2 + 2 cells')
        return [(r[i] << 32 | r[i + 1], r[i + 2] << 32 | r[i + 3]) for i in range(0, len(r), 4)]

    def named(node, name):
        return regs(node)[strs(t[node]['reg-names']).index(name)]

    def irqs(node):
        i = u32(t[node]['interrupts'])
        if not i or len(i) % 3:
            raise ValueError(f'{node} interrupts is not whole triples')
        return tuple(i[k + 1] + 32 for k in range(0, len(i), 3) if i[k] == 0)

    def path_of(addr_hint, compat):
        for k, p in t.items():
            if k.startswith('/soc@0/') and k.count('/') == 2 and compat in strs(p.get('compatible', b'')) and k.endswith(addr_hint):
                return k

    zap = t[GPU + '/zap-shader']
    zreg = regs(ph[u32(zap['memory-region'])[0]])[0]
    cell = t[ph[u32(t[GPU]['nvmem-cells'])[0]]]
    compat = [c for c in strs(t[GPU]['compatible']) if c.startswith('qcom,adreno-') and c[12:].isalnum() and len(c) == 20]
    gpu_iommus, gmu_iommus = u32(t[GPU]['iommus']), u32(t[GMU]['iommus'])
    if len(gpu_iommus) < 6 or len(gmu_iommus) < 3:
        raise ValueError('gpu/gmu iommus shorter than expected')
    rsc = path_of('rsc@16500000', 'qcom,rpmh-rsc')
    gmu_opp = sorted((u32(p['opp-hz'])[1] // 1000, u32(p['opp-level'])[0]) for k, p in t.items()
                     if k.startswith(GMU + '/opp-table/') and 'opp-hz' in p)
    gpu_irqs = irqs(GPU)
    names = strs(t[GPU].get('interrupt-names', b''))
    if names and len(names) == len(gpu_irqs) and 'cx_host_irq' in names:
        cx_host = gpu_irqs[names.index('cx_host_irq')]
    else:
        cx_host = 112 if 112 in gpu_irqs[1:] else None
    live = {
        'gpu reg': regs(GPU)[0], 'cx_mem (CX_MISC)': named(GPU, 'cx_mem'), 'cx_dbgc': named(GPU, 'cx_dbgc'),
        'gmu reg': regs(GMU)[0], 'gpucc reg': regs(ph[u32(t[GMU]['clocks'])[0]])[0], 'gcc reg': regs('/soc@0/clock-controller@100000')[0],
        'gpu smmu reg': regs(SMMU)[0], 'cmd-db': regs('/reserved-memory/aop-cmd-db@81c60000')[0],
        'smem': regs('/reserved-memory/smem@81d00000')[0], 'zap region': zreg, 'qfprom': regs('/soc@0/efuse@221c8000')[0],
        'speed bin (offset, bits)': (u32(cell['reg'])[0], u32(cell['bits'])[1]),
        'chip id (compatible)': int(compat[0][12:], 16) if compat else None,
        'gpu irq': gpu_irqs[0], 'cx host irq': cx_host, 'gmu hfi, gmu irqs': irqs(GMU),
        'smmu global irq': irqs(SMMU)[0], 'smmu cb0..3 irqs': irqs(SMMU)[1:5],
        'scm wait-queue irq': irqs('/firmware/scm')[0] if 'interrupts' in t.get('/firmware/scm', {}) else None,
        'sids gpu, lpac / gmu': (gpu_iommus[1], gpu_iommus[4], gmu_iommus[1]),
        'rsc drv-2': named(rsc, 'drv-2') if rsc else None, 'aoss msgram': regs('/soc@0/power-management@c300000')[0],
        'ipcc': regs('/soc@0/mailbox@406000')[0], 'tsens (gpuss)': regs('/soc@0/thermal-sensor@c22a000')[0],
        'gmu levels (kHz, vlvl)': tuple(gmu_opp),
    }
    for name, (a, al, tv, tl) in REF.items():
        v = live[name]
        window = isinstance(v, tuple) and len(v) == 2 and all(isinstance(y, int) for y in v) and v[0] > 4096
        if v is None:
            verdict = 'not in tree'
        elif name == 'gmu levels (kHz, vlvl)':
            extra = [f'{k} kHz/{l:#x}' for k, l in v if (k, l) not in a]
            verdict = ('same' + (' (live adds ' + ', '.join(extra) + ')' if extra else '')) if set(a) <= set(v) else 'DIFFERS'
        elif window and v[0] == a[0] == tv[0] and v != a:
            verdict = f'same base; size live {v[1]:#x}, references {a[1]:#x}' + ('' if a == tv else f'/{tv[1]:#x}')
        else:
            verdict = 'same' if v == a and v == tv else 'DIFFERS'
        fmt = lambda x: '(' + ', '.join(hex(y) if isinstance(y, int) and (y > 4096 or window) else str(y) for y in x) + ')' \
            if isinstance(x, tuple) else (hex(x) if isinstance(x, int) and x > 4096 else str(x))
        out.append(f'{name:26} live {fmt(v) if v is not None else "-":34} A:{al} {fmt(a):26} T:{tl} {fmt(tv):26} {verdict}')
    out.append(f'gpu interrupts (INTID): {", ".join(map(str, gpu_irqs))}' + (f' names {", ".join(names)}' if names else ' (no interrupt-names)'))
    # Which SMMU each master sits behind: the GPU take-over (S3) touches only 0x3da0000. Every node with iommus is read; a
    # specifier must be whole (phandle + #iommu-cells cells, and #iommu-cells must be 2 as on both SMMUs of this SoC).
    masters = {}
    for node, props in sorted(t.items()):
        if 'iommus' not in props:
            continue
        i = u32(props['iommus'])
        pairs, k = [], 0
        while k < len(i):
            target = ph[i[k]]
            if u32(t[target].get('#iommu-cells', b''))[:1] != [2] or k + 3 > len(i):
                raise ValueError(f'{node} iommus specifier not phandle + 2 cells')
            pairs.append((target, i[k + 1], i[k + 2]))
            k += 3
        masters[node] = pairs
    out.append('masters behind each SMMU (iommus phandle -> node, SID):')
    for node in (GPU, GMU, UFS, DISPLAY, '/soc@0/usb@a600000'):
        if node in masters:
            out.append(f'  {node:36} ' + '; '.join(f'{smmu} SID {sid:#x} mask {m:#x}' for smmu, sid, m in masters[node]))
    behind_gpu = sorted(n for n, pairs in masters.items() if any(smmu == SMMU for smmu, _, _ in pairs))
    out.append(f'  every master behind {SMMU}: ' + ', '.join(behind_gpu))
    separate = behind_gpu == sorted([GPU, GMU]) and sorted(masters[GPU]) == [(SMMU, 0, 0), (SMMU, 1, 0)] and \
        masters[GMU] == [(SMMU, 5, 0)] and masters.get(UFS) == [(APPS_SMMU, 0x60, 0)] and \
        masters.get(DISPLAY) == [(APPS_SMMU, 0x800, 2)]
    out.append('gpu/gmu alone behind ' + SMMU + ', ufs (SID 0x60) and display (SID 0x800) behind ' + APPS_SMMU + ': ' + ('yes' if separate else 'NO'))
    gpu_levels = sorted((u32(p['opp-hz'])[1] // 1000, u32(p['opp-level'])[0], u32(p['opp-supported-hw'])[0])
                        for k, p in t.items() if k.startswith(GPU + '/opp-table/') and 'opp-hz' in p)
    out.append(f'gpu opp-table: {len(gpu_levels)} levels: ' + ', '.join(f'{k // 1000} MHz/{l:#x}/hw{h:#x}' for k, l, h in gpu_levels))
    out.append(f'zap-shader firmware-name: {strs(zap["firmware-name"])[0]}; region {zreg[0]:#x}+{zreg[1]:#x} '
               f'({"no-map" if "no-map" in t[ph[u32(zap["memory-region"])[0]]] else "MAPPED"})')
    return out, (0 if separate else 1)


def run(t):
    try:
        lines, rc = report(t)
    except (KeyError, IndexError, ValueError, struct.error, UnicodeDecodeError) as e:
        return [f'refused: a missing or malformed property ({type(e).__name__}: {e})'], 1
    return lines, rc


def selftest(path):
    """The live tree and altered copies of it (in memory only): each must give the expected answer, never a traceback."""
    import copy
    base = fdt(open(path, 'rb').read())
    cases = []
    t = copy.deepcopy(base); cases.append(('as is', t, 0, 'chip id (compatible)', 'DIFFERS'))
    t = copy.deepcopy(base)
    for k in [k for k in t if k.startswith(GMU + '/opp-table/opp-687500000')]:
        del t[k]
    cases.append(('two GMU levels', t, 0, 'gmu levels', 'same'))
    t = copy.deepcopy(base); t[GPU]['interrupts'] += struct.pack('>3I', 0, 80, 4)
    cases.append(('cx host irq added', t, 0, 'cx host irq', 'same'))
    t = copy.deepcopy(base); del t[GPU]['iommus']; cases.append(('gpu iommus missing', t, 1, 'refused', ''))
    t = copy.deepcopy(base); t[GPU]['reg'] = t[GPU]['reg'][:12]; cases.append(('gpu reg cut', t, 1, 'refused', ''))
    t = copy.deepcopy(base); i = u32(t[UFS]['iommus'])
    i[0] = u32(t[SMMU]['phandle'])[0]; t[UFS]['iommus'] = struct.pack('>%dI' % len(i), *i)
    cases.append(('ufs moved behind the gpu smmu', t, 1, 'gpu/gmu alone behind', 'NO'))
    t = copy.deepcopy(base); i = u32(t['/soc@0/usb@a600000']['iommus'])
    i[0] = u32(t[SMMU]['phandle'])[0]; t['/soc@0/usb@a600000']['iommus'] = struct.pack('>%dI' % len(i), *i)
    cases.append(('usb moved behind the gpu smmu', t, 1, 'gpu/gmu alone behind', 'NO'))
    t = copy.deepcopy(base); t[DISPLAY]['iommus'] = b''; cases.append(('display iommus empty', t, 1, 'gpu/gmu alone behind', 'NO'))
    t = copy.deepcopy(base); t[UFS]['iommus'] = b''; cases.append(('ufs iommus empty', t, 1, 'gpu/gmu alone behind', 'NO'))
    t = copy.deepcopy(base); i = u32(t[UFS]['iommus']); i[1] = 0x61; t[UFS]['iommus'] = struct.pack('>%dI' % len(i), *i)
    cases.append(('ufs on another sid', t, 1, 'gpu/gmu alone behind', 'NO'))
    t = copy.deepcopy(base); t[GMU]['iommus'] = t[GMU]['iommus'][:8]; cases.append(('gmu iommus cut', t, 1, 'refused', ''))
    t = copy.deepcopy(base); t[DISPLAY]['iommus'] = struct.pack('>3I', u32(t[APPS_SMMU]['phandle'])[0], 0x900, 0)
    cases.append(('display on another sid', t, 1, 'gpu/gmu alone behind', 'NO'))
    t = copy.deepcopy(base); t[GPU]['iommus'] += struct.pack('>3I', u32(t[APPS_SMMU]['phandle'])[0], 0x60, 0)
    cases.append(('gpu also mapped on the apps smmu', t, 1, 'gpu/gmu alone behind', 'NO'))
    bad = 0
    for name, tree, want_rc, key, word in cases:
        lines, rc = run(tree)
        hit = [l for l in lines if l.startswith(key)]
        good = rc == want_rc and hit and hit[0].rstrip().endswith(word) if word else rc == want_rc and hit
        print(('ok   ' if good else 'FAIL ') + name)
        bad |= not good
    print('dtfacts selftest: ' + ('all cases passed' if not bad else 'FAILED'))
    return 1 if bad else 0


if __name__ == '__main__':
    a = sys.argv[1:]
    try:
        if len(a) == 2 and a[0] == '--selftest':
            sys.exit(selftest(a[1]))
        if len(a) != 1 or a[0].startswith('-'):
            print(__doc__)
            sys.exit(2)
        lines, rc = run(fdt(open(a[0], 'rb').read()))
        print('\n'.join(lines))
        sys.exit(rc)
    except Refused as e:
        print(f'refused: {e}')
        sys.exit(1)
