#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""stuck.py BOOT-qemu.BIN vector|gic|call CPU: edits a bundle for the emulator so that starting CPU (1 to 7) fails.
vector: it stops right after CPU_ON, before the kernel. gic: it has no redistributor, so ArmCpu parks it. call: the CPU_ON call itself never
returns, whatever the CPU."""
import struct, sys
f, case, cpu = sys.argv[1], sys.argv[2], int(sys.argv[3]); d = bytearray(open(f, 'rb').read()); w = lambda *v: struct.pack(f'<{len(v)}I', *v)
def once(b, start=0):
    i = d.find(b, start); assert i >= 0 and (start or d.find(b, i + 1) < 0), (case, b.hex(), i); return i
def branch(a, b): return 0x14000000 | ((b - a) // 4 & 0x3ffffff)
if case == 'vector':                                      # reset_vector: mrs x15, mpidr_el1; and x0, x15, #0xffffff -> a detour in the vector's padding
    at = once(w(0xd53800af, 0x92405de0)) + 4; gap = d.rfind(w(0x14000000), 0, at) + 4   # behind its last "b ."
    assert at - gap < 0x100 and d[gap:gap + 16] == w(0xd503201f) * 4, d[gap:gap + 16].hex()
    d[gap:gap + 16] = w(0x92405de0, 0xf100001f | cpu << 10, 0x54000000, branch(gap + 12, at + 4)); d[at:at + 4] = w(branch(at, gap))
elif case == 'gic': i = once(struct.pack('<Q', 0xf60000)); d[i:i + 8] = struct.pack('<Q', cpu * 0x20000)
elif case == 'call': i = once(w(0x52800060, 0x72b88000)); i = d.find(w(0xd4000002), i, i + 32); assert i > 0; d[i:i + 4] = w(0x14000000)   # mov x0, 0xc4000003; hvc
else: sys.exit(__doc__)
open(f, 'wb').write(d)
