#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build y700-memory.json (the format of erhai-memory.py) from the boot probe's UEFI map and the live device tree.

Aloha's device tree has no /ddr-regions, so the banks are the two SM8750 DRAM apertures of a 16 GiB unit."""
import argparse, json, re, runpy
from pathlib import Path
p = argparse.ArgumentParser(); p.add_argument('--reference', type=Path, required=True); p.add_argument('--probe', type=Path, required=True)
p.add_argument('--fdt', type=Path, required=True); p.add_argument('--linux-log', type=Path, required=True); p.add_argument('--output', type=Path, required=True)
a = p.parse_args()
m = runpy.run_path(str(a.reference / 'tools/erhai-memory.py'))
rows = []; on = False
for line in a.probe.read_text().splitlines():
    if line.startswith('memory map:'): on = True; continue
    f = line.split()
    if on and len(f) == 5 and f[1].startswith('0x'): rows.append((int(f[0]), int(f[1], 16), int(f[2], 16) + 1, int(f[4], 16)))
    elif on: break
assert len(rows) == 157, len(rows)
WB = 8
ram = [[s, e] for t, s, e, at in rows if at & WB and t not in (11, 12, 13)]        # write-back memory is DRAM
keep = [[s, e] for t, s, e, at in rows if at & WB and t in (0, 8, 9, 10, 5, 6)]     # reserved, ACPI and runtime services
dt, res = m['nodes'](a.fdt.read_bytes())
for path, prop in dt.items():
    if path.startswith('/reserved-memory/') and path.count('/') == 2 and 'reg' in prop and prop.get('status', b'okay\0').rstrip(b'\0') in (b'ok', b'okay'):
        res.extend(m['pairs'](prop['reg']))
# independent check: everything Linux calls RAM is RAM here, and the high memory agrees exactly
lin = [[int(x, 16), int(y, 16) + 1] for x, y in re.findall(r'node +0: \[mem (0x[0-9a-f]+)-(0x[0-9a-f]+)\]', a.linux_log.read_text())]
assert not m['subtract'](lin, ram), m['subtract'](lin, ram)
hi = lambda r: [x for x in m['merge'](r) if x[0] >= 1 << 32]
assert hi(lin) == hi(ram), (hi(lin), hi(ram))
banks = [[0x80000000, 0x100000000], [0x880000000, 0xC00000000]]
assert sum(y - x for x, y in banks) == 16 << 30
log_area = [[0xaff800000, 0xb00000000]]    # 8 MiB retained log area: 7 MiB 16x voted copies + 64 KiB pstore + loader page
L = m['physical_layout'](banks, m['merge'](ram), keep + res + log_area)
a.output.write_text(json.dumps({k: L[k] for k in ('banks', 'granted', 'reserved')}, indent=2) + '\n')
assert m['load'](a.output) == L
for k in ('main', 'excluded', 'outside'): print(k, [(hex(x), hex(y)) for x, y in L[k]])
print('main MiB', sum(y - x for x, y in L['main']) >> 20, 'outside MiB', sum(y - x for x, y in L['outside']) >> 20)
