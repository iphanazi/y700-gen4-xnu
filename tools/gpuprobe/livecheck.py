#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Task G0: the tablet's live device tree must describe exactly the physical windows Y700GpuProbe was built for
(drivers/Y700GpuProbe/Y700GpuProbeHw.h has the same numbers, and the driver compares /chosen/y700-gpu with them again).

tools/mkadt.py --gpu calls place(); run alone (livecheck.py LIVE_DTB) it prints the nine bases or the reason for refusing, for tests/gpuprobe.sh.

What is checked, and why each part (a raw reg match alone could pass with wrong addresses):
  - the blob is well formed: every token inside the structure block, every name inside the strings block, no node path and no property
    name twice within a node (a duplicate reg or ranges could make another reader see another address);
  - each node is at its exact path (no search by name anywhere in the tree), enabled (status absent, "okay" or "ok"), and has the wanted
    compatible as one whole string of its NUL-separated list (not a suffix);
  - the root and each parent (/soc@0, /reserved-memory) have #address-cells = #size-cells = 2, and the node's reg is a whole number of
    (address, size) pairs of that layout;
  - the reg address is translated to a physical address through the parent's ranges (empty ranges: identity; otherwise exactly one entry
    may intersect the window, and it must hold all of it: child address -> parent address); the root has no translation;
  - the physical (base, size) pairs then equal the wanted ones exactly."""
import struct, sys

WANT = {   # key: (path, compatible, reg-name or None for the first reg entry, (physical base, size))
    'gcc': ('/soc@0/clock-controller@100000', 'qcom,sm8750-gcc', None, (0x100000, 0x1f4200)),
    'gpucc': ('/soc@0/clock-controller@3d90000', 'qcom,sm8750-gpucc', None, (0x3d90000, 0x9800)),
    'smmu': ('/soc@0/iommu@3da0000', 'qcom,adreno-smmu', None, (0x3da0000, 0x40000)),
    'gmu': ('/soc@0/gmu@3d37000', 'qcom,adreno-gmu', None, (0x3d37000, 0x68000)),
    'cxmisc': ('/soc@0/gpu@3d00000', 'qcom,adreno', 'cx_mem', (0x3d9e000, 0x2000)),
    'drv2': ('/soc@0/rsc@16500000', 'qcom,rpmh-rsc', 'drv-2', (0x16520000, 0x10000)),
    'cmddb': ('/reserved-memory/aop-cmd-db@81c60000', 'qcom,cmd-db', None, (0x81c60000, 0x20000)),
    'smem': ('/reserved-memory/smem@81d00000', 'qcom,smem', None, (0x81d00000, 0x200000)),
    'qfprom': ('/soc@0/efuse@221c8000', 'qcom,qfprom', None, (0x221c8000, 0x1000)),
}
ORDER = ('gcc', 'gpucc', 'smmu', 'gmu', 'cxmisc', 'drv2', 'cmddb', 'smem', 'qfprom')   # the order of /chosen/y700-gpu


class Refused(Exception):
    pass


def fdt(blob):
    """flattened device tree -> {path: {property: bytes}}; the root is '/'. Refuses a malformed blob or a path seen twice."""
    if len(blob) < 40 or blob[:4] != b'\xd0\x0d\xfe\xed': raise Refused('not a flattened device tree')
    _, total, ost, ostr = struct.unpack_from('>4I', blob); sstr, sst = struct.unpack_from('>II', blob, 32)
    if total > len(blob) or ost + sst > total or ostr + sstr > total: raise Refused('device tree header out of bounds')
    end, strings = ost + sst, blob[ostr:ostr + sstr]
    o, path, out = ost, [], {}
    try:
        while True:
            if o + 4 > end: raise Refused('device tree structure runs past its block')
            tok, = struct.unpack_from('>I', blob, o); o += 4
            if tok == 1:
                e = blob.index(b'\0', o, end); path.append(blob[o:e].decode()); o = (e + 4) & ~3
                p = '/' + '/'.join(path[1:])
                if p in out: raise Refused(f'node {p} appears twice')
                out[p] = {}
            elif tok == 2:
                path.pop()
            elif tok == 3:
                l, n = struct.unpack_from('>II', blob, o); o += 8
                if o + l > end or n >= len(strings): raise Refused('device tree property out of bounds')
                k = strings[n:strings.index(b'\0', n)].decode(); node = out['/' + '/'.join(path[1:])]
                if k in node: raise Refused(f"property {k} twice in {'/' + '/'.join(path[1:])}")
                node[k] = blob[o:o + l]; o = (o + l + 3) & ~3
            elif tok == 4:
                pass
            elif tok == 9:
                if path: raise Refused('device tree ends with nodes still open')
                return out
            else:
                raise Refused(f'unknown device tree token {tok}')
    except (struct.error, ValueError, IndexError) as e:
        raise Refused(f'malformed device tree: {e}')


def cells(v, what):
    if len(v) % 4: raise Refused(f'{what}: not a whole number of cells')
    return struct.unpack(f'>{len(v) // 4}I', v)


def one_cell(props, key, what):
    if key not in props: raise Refused(f'{what}: no {key}')
    c = cells(props[key], f'{what} {key}')
    if len(c) != 1: raise Refused(f'{what}: {key} is not one cell')
    return c[0]


def pairs(v, what):   # two address and two size cells per entry
    c = cells(v, what)
    if not c or len(c) % 4: raise Refused(f'{what}: not whole (address, size) pairs of 2 + 2 cells')
    return [(c[i] << 32 | c[i + 1], c[i + 2] << 32 | c[i + 3]) for i in range(0, len(c), 4)]


def translate(tree, parent, base, size, what):
    """A window in parent's address space -> the root's (physical) space, through each ancestor's ranges."""
    while parent != '/':
        props = tree[parent]
        if 'ranges' not in props: raise Refused(f'{what}: {parent} has no ranges, so its addresses are not physical')
        r = props['ranges']
        if r:
            c = cells(r, f'{parent} ranges')
            if len(c) % 6: raise Refused(f'{parent} ranges: not (child 2, parent 2, size 2) entries')
            ent = [(c[i] << 32 | c[i + 1], c[i + 2] << 32 | c[i + 3], c[i + 4] << 32 | c[i + 5]) for i in range(0, len(c), 6)]
            meet = [(cb, pb, sz) for cb, pb, sz in ent if cb < base + size and base < cb + sz]      # every entry that touches the window
            if len(meet) != 1: raise Refused(f'{what}: {len(meet)} entries of {parent} ranges intersect {base:#x}+{size:#x}')
            cb, pb, sz = meet[0]
            if not (cb <= base and base + size <= cb + sz): raise Refused(f'{what}: the {parent} ranges entry covers only part of {base:#x}+{size:#x}')
            base = base - cb + pb
        parent = parent.rsplit('/', 1)[0] or '/'
        grand = tree.get(parent)
        if grand is None: raise Refused(f'{what}: no node {parent}')
        if one_cell(grand, '#address-cells', parent) != 2 or one_cell(grand, '#size-cells', parent) != 2:
            raise Refused(f'{what}: {parent} does not have 2 address and 2 size cells')
    return base, size


def place(blob):
    """-> {key: (physical base, size)} equal to WANT, or raises Refused with the reason."""
    tree = fdt(blob)
    root = tree.get('/')
    if root is None or one_cell(root, '#address-cells', '/') != 2 or one_cell(root, '#size-cells', '/') != 2:
        raise Refused('the root does not have 2 address and 2 size cells')
    got = {}
    for key, (path, compat, regname, want) in WANT.items():
        props = tree.get(path)
        if props is None: raise Refused(f'{key}: no node {path}')
        if compat.encode() not in props.get('compatible', b'').split(b'\0'): raise Refused(f'{key}: {path} is not compatible with {compat}')
        for up in [path] + ['/'.join(path.split('/')[:i]) or '/' for i in range(path.count('/'), 0, -1)]:   # the node, then each parent up to /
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
        if got[key] != want: raise Refused(f'{key}: {path} is {got[key][0]:#x}+{got[key][1]:#x}, Y700GpuProbe was built for {want[0]:#x}+{want[1]:#x}')
    return got


def chosen_value(blob):
    """The bytes of /chosen/y700-gpu: the nine bases in ORDER, then flags 0."""
    got = place(blob)
    return struct.pack('<10Q', *(got[k][0] for k in ORDER), 0)


if __name__ == '__main__':
    try:
        got = place(open(sys.argv[1], 'rb').read())
    except Refused as e:
        sys.exit(f'refused: {e}')
    print(' '.join(f'{k}={got[k][0]:#x}+{got[k][1]:#x}' for k in ORDER))
