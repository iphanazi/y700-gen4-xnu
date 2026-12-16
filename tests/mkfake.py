# SPDX-License-Identifier: BSD-2-Clause-Patent
import struct, sys
code = open(sys.argv[1], 'rb').read(); va = 0xfffffff007004000; n = (len(code) + 4095) & ~4095
seg = lambda name, a, vs, o, fs, pr: struct.pack('<II16sQQQQiiII', 0x19, 72, name, a, vs, o, fs, pr, pr, 0, 0)
# The header page is mapped first, as in a real kernel; code follows; DATA has no file content.
thr = struct.pack('<IIII', 5, 288, 6, 68) + struct.pack('<33QIQ'[:4], *([0] * 33)) if False else struct.pack('<IIII', 5, 288, 6, 68) + struct.pack('<32Q', *([0] * 32)) + struct.pack('<Q', va + 4096) + struct.pack('<II', 0, 0)
cmds = seg(b'__TEXT', va, 4096 + n, 0, 4096 + len(code), 5) + seg(b'__DATA', va + 4096 + n, 0x100000, 0, 0, 3) + thr
h = struct.pack('<8I', 0xfeedfacf, 0x100000c, 0, 2, 3, len(cmds), 0, 0) + cmds
open(sys.argv[2], 'wb').write(h.ljust(4096, b'\0') + code)
