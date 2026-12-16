#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# gpuprobe.sh: task G0, on the build host in an agent's repo/, after drivers/Y700GpuProbe/build.sh and tools/gpuprobe/link.sh. The emulator side of
# the read-only GPU probe, which has no Adreno: Y700GpuProbe must touch nothing there.
#   1. KC=out/kc-gpuprobe.bin tests/disk.sh 1 (no boot argument): all cases pass; the log says "y700-gpu-probe not set, nothing touched".
#   2. y700-gpu-probe=1 with our disk out/root: the probe skips (no /chosen/y700-gpu), the boot finishes (ALL STEPS DONE), no panic.
#   3. tools/gpuprobe/livecheck.py passes the live tree and refuses altered ones (base, size, compatible suffix, bus ranges, cell layout,
#      status, missing ranges, reg-names, moved node, two overlapping ranges entries, a duplicate reg); tools/mkadt.py --gpu refuses the emulator and an altered tree without writing
#      anything; GPU=1 adds /chosen/y700-gpu to the tablet's tree and changes nothing else (both ADTs parsed and compared).
# Exits nonzero when a case fails. Leaves out/BOOT-qemu.BIN and out/BOOT-y700.BIN behind (bundle.sh rebuilds them every time).
set -u; cd "$(dirname "$0")/.."; bad=0; r=tests/run-in-container.sh; K=out/kc-gpuprobe.bin
ok() { echo "ok   $1"; }; no() { echo "FAIL $1"; bad=1; }
[ -s "$K" ] || { echo "no $K: tools/gpuprobe/link.sh"; exit 1; }
grep -qaF com.y700.driver.Y700GpuProbe "$K" || { echo "$K has no Y700GpuProbe"; exit 1; }
for f in out/kc.bin out/kc-graphics.bin; do [ ! -e "$f" ] || ! grep -qaF com.y700.driver.Y700GpuProbe "$f" || no "$f must not hold Y700GpuProbe"; done

# 1.
out=$(KC=$K tests/disk.sh 1 2>&1); echo "$out" | sed 's/^/     /'
echo "$out" | grep -q '^all passed$' && ok "disk.sh 1 with $K, probe off" || no "disk.sh 1 with $K"
grep -q 'Y700Gpu: y700-gpu-probe not set, nothing touched' out/klog.txt && ! grep -q 'Y700Gpu: probe start' out/klog.txt && ok "off: nothing touched" || no "off: log line"

# 2.
KC=$K DISK=out/root tools/bundle.sh qemu "y700-gpu-probe=1" > /dev/null || no "bundle with y700-gpu-probe=1"
rm -f out/klog.txt; $r bash tests/live-log.sh ${S:-60} > /dev/null 2>&1
grep -q 'Y700Gpu: no GPU hardware, probe skipped (no /chosen/y700-gpu in the device tree)' out/klog.txt && ok "on, emulator: probe skipped" || no "on, emulator: skip line"
grep -q 'ALL STEPS DONE' out/klog.txt && ! grep -qE 'panic\(|FAILED' out/klog.txt && ok "on, emulator: boot finished, no panic" || { no "on, emulator: boot"; tail -15 out/klog.txt; }
! grep -q 'Y700Gpu: probe start' out/klog.txt && ok "on, emulator: no register read" || no "on, emulator: the probe started"
grep 'Y700Gpu' out/klog.txt | sed 's/^/     /'

# 3. The live-tree check (tools/gpuprobe/livecheck.py, used by mkadt --gpu): the real tree passes; each altered tree is refused for the
# right reason. Then mkadt itself: --gpu refuses the emulator, and an altered tree, without writing anything; GPU=1 changes only the tablet's
# tree, and there only /chosen gains y700-gpu with the probe's addresses (both ADTs parsed, every node and property compared; /chosen's
# random-seed is new in every bundle, so only its length is compared).
cat > out/gpuprobe-mutate.py <<'P'
import struct, sys
def parse(blob):
    _, total, ost, ostr, orsv = struct.unpack_from('>5I', blob); o, toks = ost, []
    strings = blob[ostr:ostr + struct.unpack_from('>I', blob, 32)[0]]
    while True:
        t, = struct.unpack_from('>I', blob, o); o += 4
        if t == 1: e = blob.index(b'\0', o); toks.append([1, blob[o:e]]); o = (e + 4) & ~3
        elif t == 3:
            l, n = struct.unpack_from('>II', blob, o); o += 8; toks.append([3, strings[n:strings.index(b'\0', n)], blob[o:o + l]]); o = (o + l + 3) & ~3
        elif t in (2, 4): toks.append([t])
        elif t == 9: toks.append([9]); return toks, blob[orsv:ost], blob[:40]
def build(toks, rsv, head):
    strings, at, body = b'', {}, b''
    for t in toks:
        if t[0] == 1: body += struct.pack('>I', 1) + t[1] + b'\0' * (4 - len(t[1]) % 4)
        elif t[0] == 3:
            if t[1] not in at: at[t[1]] = len(strings); strings += t[1] + b'\0'
            body += struct.pack('>III', 3, len(t[2]), at[t[1]]) + t[2] + bytes(-len(t[2]) % 4)
        else: body += struct.pack('>I', t[0])
    ost = 40 + len(rsv); ostr = ost + len(body); total = ostr + len(strings)
    h = bytearray(head); struct.pack_into('>IIII', h, 4, total, ost, ostr, 40)
    struct.pack_into('>II', h, 32, len(strings), len(body)); return bytes(h) + rsv + body + strings
def props(toks, path):   # the property tokens of the node at path, and the index after its last property
    stack, out = [], None
    for i, t in enumerate(toks):
        if t[0] == 1: stack.append(t[1].decode())
        elif t[0] == 2: stack.pop()
        if t[0] in (1, 3) and '/' + '/'.join(stack[1:]) == path:
            out = out or []; out.append(i)
    return out
q = lambda *v: b''.join(struct.pack('>I', x) for x in v)
MUT = {
  'base':      ('/soc@0/clock-controller@3d90000', 'reg', q(0, 0x3d91000, 0, 0x9800)),
  'size':      ('/soc@0/gmu@3d37000', 'reg', q(0, 0x3d37000, 0, 0x60000)),
  'suffix':    ('/soc@0/clock-controller@3d90000', 'compatible', b'xqcom,sm8750-gpucc\0'),
  'ranges':    ('/soc@0', 'ranges', q(0, 0, 0, 0x1000, 0x10, 0)),
  'cells':     ('/soc@0', '#address-cells', q(1)),
  'disabled':  ('/soc@0/gpu@3d00000', 'status', b'disabled\0'),
  'noranges':  ('/reserved-memory', 'ranges', None),
  'regname':   ('/soc@0/rsc@16500000', 'reg-names', b'drv-0\0drv-1\0drv-9\0'),
  'moved':     ('/soc@0/efuse@221c8000', None, b'efuse@221c9000'),
  'overlap':   ('/soc@0', 'ranges', q(0, 0x3d90000, 0, 0xdead0000, 0, 0x1000, 0, 0, 0, 0, 0x10, 0)),   # a small entry first, then the identity one
  'dupreg':    ('/soc@0/clock-controller@3d90000', '+reg', q(0, 0xdead0000, 0, 0x9800)),         # a second reg before the real one
  'parentoff': ('/soc@0', 'status', b'disabled\0'),                                              # the bus off, its nodes unchanged
  'noend':     ('/', '-end', None),                                                              # the root node never closed
}
toks, rsv, head = parse(open(sys.argv[1], 'rb').read()); path, key, val = MUT[sys.argv[2]]
idx = props(toks, path); assert idx, path
if key == '-end': del toks[max(i for i, t in enumerate(toks) if t[0] == 2)]
elif key is None: toks[idx[0]][1] = val
elif key.startswith('+'): toks.insert(idx[0] + 1, [3, key[1:].encode(), val])
else:
    hit = [i for i in idx if toks[i][0] == 3 and toks[i][1] == key.encode()]
    if val is None: assert hit; del toks[hit[0]]
    elif hit: toks[hit[0]][2] = val
    else: toks.insert(idx[-1] + 1, [3, key.encode(), val])
open(sys.argv[3], 'wb').write(build(toks, rsv, head))
P
L=/y/inputs/y700-live.dtb
o=$($r python3 -I tools/gpuprobe/livecheck.py $L 2>&1); [ "$o" = "gcc=0x100000+0x1f4200 gpucc=0x3d90000+0x9800 smmu=0x3da0000+0x40000 gmu=0x3d37000+0x68000 cxmisc=0x3d9e000+0x2000 drv2=0x16520000+0x10000 cmddb=0x81c60000+0x20000 smem=0x81d00000+0x200000 qfprom=0x221c8000+0x1000" ] \
  && ok "livecheck: the live tree passes" || no "livecheck on the live tree: $o"
for m in "base:built for" "size:built for" "suffix:is not compatible" "ranges:built for" "cells:does not have 2 address" "disabled:is not enabled" \
         "noranges:has no ranges" "regname:no single reg named drv-2" "moved:no node /soc@0/efuse@221c8000" \
         "overlap:2 entries of /soc@0 ranges intersect" "dupreg:property reg twice" "parentoff:/soc@0 is not enabled" \
         "noend:nodes still open"; do
  $r python3 -I out/gpuprobe-mutate.py $L ${m%%:*} out/gpuprobe-bad.dtb || { no "mutate ${m%%:*}"; continue; }
  o=$($r python3 -I tools/gpuprobe/livecheck.py out/gpuprobe-bad.dtb 2>&1); rc=$?
  [ $rc != 0 ] && grep -q "^refused: .*${m#*:}" <<<"$o" && ok "livecheck refuses: ${m%%:*}" || no "livecheck ${m%%:*} (rc $rc): $o"
done
MK="python3 tools/mkadt.py --reference /y/onepluspad-2pro-macos --native /y/UniXNU-native --memory data/y700-memory.json --kernel $K --args=-v"
rm -f out/BOOT-refused.BIN out/BOOT-refused.adt
msg=$($r $MK --target qemu --output out/BOOT-refused.BIN --gpu $L 2>&1); rc=$?
[ $rc != 0 ] && grep -q -- '--gpu is for the tablet only' <<<"$msg" && [ ! -e out/BOOT-refused.BIN ] && ok "mkadt --gpu refuses the emulator" || no "mkadt --gpu qemu (rc $rc): $msg"
$r python3 -I out/gpuprobe-mutate.py $L base out/gpuprobe-bad.dtb
msg=$($r $MK --target y700 --output out/BOOT-refused.BIN --gpu out/gpuprobe-bad.dtb 2>&1); rc=$?
[ $rc != 0 ] && grep -q -- '--gpu: the live device tree .* is not what Y700GpuProbe was built for: gpucc' <<<"$msg" && [ ! -e out/BOOT-refused.BIN ] && [ ! -e out/BOOT-refused.adt ] \
  && ok "mkadt --gpu refuses an altered tablet tree and writes nothing" || no "mkadt --gpu altered tree (rc $rc): $msg"
rm -f out/gpuprobe-bad.dtb out/gpuprobe-mutate.py out/BOOT-refused.BIN out/BOOT-refused.adt
KC=$K DISK=out/root tools/bundle.sh y700 "y700-gpu-probe=1" > /dev/null && cp out/BOOT-y700.BIN out/gpuprobe-plain.BIN || no "bundle y700 without GPU=1"
KC=$K DISK=out/root GPU=1 tools/bundle.sh y700 "y700-gpu-probe=1" 2> out/gpuprobe-gpu1.err > /dev/null || { no "bundle y700 GPU=1"; cat out/gpuprobe-gpu1.err; }
d=$(python3 -I - out/gpuprobe-plain.BIN out/BOOT-y700.BIN <<'P'
import struct, sys
def parts(f):
    b = open(f, 'rb').read(); n = struct.unpack_from('<4I', b); at = 1040; p = []
    for l in n: p.append(b[at:at + l]); at += l
    return p, b[16:1040]
def adt(blob):   # Apple device tree -> {path: [(name, value), ...]} in order; refuses trailing bytes
    out = {}
    def node(o, parent):
        n, k = struct.unpack_from('<II', blob, o); o += 8; props = []
        for _ in range(n):
            key, l = struct.unpack_from('<32sI', blob, o); l &= 0x7fffffff; props.append((key.rstrip(b'\0'), blob[o + 36:o + 36 + l])); o += 36 + (l + 3 & ~3)
        name = dict(props).get(b'name', b'?').rstrip(b'\0').decode(); path = parent + '/' + name
        assert path not in out, path; out[path] = props
        for _ in range(k): o = node(o, path)
        return o
    assert node(0, '') == len(blob); return out
(a, aa), (b, ba) = parts(sys.argv[1]), parts(sys.argv[2])
diff = [k for k, x, y in zip(('kc', 'tree', 'disk', 'trust'), a, b) if x != y] + (['args'] if aa != ba else [])
want = struct.pack('<10Q', 0x100000, 0x3d90000, 0x3da0000, 0x3d37000, 0x3d9e000, 0x16520000, 0x81c60000, 0x81d00000, 0x221c8000, 0)
ta, tb = adt(a[1]), adt(b[1])
chosen = [p for p in tb if p.endswith('/chosen')]
seedless = lambda props: [(k, len(v) if k == b'random-seed' else v) for k, v in props]    # mkadt draws a new random-seed for every bundle
same = ta.keys() == tb.keys() and len(chosen) == 1 and all(ta[p] == tb[p] for p in ta if p != chosen[0]) \
       and seedless(tb[chosen[0]]) == seedless(ta[chosen[0]]) + [(b'y700-gpu', want)]
print(' '.join(diff), 'only-chosen-y700-gpu' if same else 'other-changes')
P
)
[ "$d" = "tree only-chosen-y700-gpu" ] && ok "GPU=1: only the tablet's tree differs, and there only /chosen gains y700-gpu with the probe's addresses" || no "GPU=1 difference: $d"
grep -q 'y700-gpu: addresses checked against' out/gpuprobe-gpu1.err && ok "GPU=1: mkadt checked the live tree" || no "GPU=1: no check line"
rm -f out/gpuprobe-plain.BIN out/gpuprobe-gpu1.err
[ $bad = 0 ] && echo "gpuprobe: all passed"; exit $bad
