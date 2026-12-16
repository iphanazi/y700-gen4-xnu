#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# cpuperf.sh: task C1, on the build host in an agent's repo/, after drivers/Y700Ufs/build.sh, drivers/Y700CpuPerf/build.sh and tools/cpuperf/link.sh.
# The emulator side of the CPU performance level driver, which has no SCMI firmware: Y700CpuPerf must touch nothing there.
#   1. KC=out/kc-cpuperf.bin tests/disk.sh 1 (no boot argument): all cases pass; the log says "y700-cpu-perf not set, nothing touched".
#   2. The tablet image's own arguments (y700-cpu-perf=2 and the rest, eight cores, our disk out/root): the driver skips (no /chosen/y700-cpuperf),
#      the boot finishes (ALL STEPS DONE, children on CPUs 0-7), no panic; K4's y700-cpu-mhz measures; bad arguments are refused with nothing touched.
#   3. tools/cpuperf/cpucheck.py passes the live tree and refuses altered ones; tools/mkadt.py --cpuperf refuses the emulator and an altered tree
#      without writing anything; CPUPERF=1 adds only /chosen/y700-cpuperf to the tablet's tree (tools/all-packages.sh parts compare).
# Exits nonzero when a case fails.
set -u; cd "$(dirname "$0")/.."; bad=0; r=tests/run-in-container.sh; K=out/kc-cpuperf.bin
ok() { echo "ok   $1"; }; no() { echo "FAIL $1"; bad=1; }
[ -s "$K" ] || { echo "no $K: tools/cpuperf/link.sh"; exit 1; }
grep -qaF com.y700.driver.Y700CpuPerf "$K" || { echo "$K has no Y700CpuPerf"; exit 1; }
for f in out/kc.bin out/kc-graphics.bin out/kc-ufs.bin; do [ ! -e "$f" ] || ! grep -qaF com.y700.driver.Y700CpuPerf "$f" || no "$f must not hold Y700CpuPerf"; done
ARGS_TABLET="sheng-smp=1 smp-mask=0xff y700-cpu-mhz=20 y700-cpu-perf=2 y700-cpu-perf-at=60 y700-cpu-perf-secs=120 piano-reset-after=240"

# 1.
if [ "${SKIP_DISK:-0}" != 1 ]; then
  out=$(KC=$K tests/disk.sh 1 2>&1); echo "$out" | sed 's/^/     /'
  echo "$out" | grep -q '^all passed$' && ok "disk.sh 1 with $K, y700-cpu-perf off" || no "disk.sh 1 with $K"
  grep -q 'Y700CpuPerf: y700-cpu-perf not set, nothing touched' out/klog.txt && ! grep -q 'Y700CpuPerf: y700-cpu-perf=' out/klog.txt && ok "off: nothing touched" || no "off: log line"
fi

# 2.
KC=$K DISK=out/root tools/bundle.sh qemu "$ARGS_TABLET" > /dev/null || no "bundle with the tablet's arguments"
rm -f out/klog.txt; $r env X="-smp 8" bash tests/live-log.sh ${S:-110} > /dev/null 2>&1
grep -q 'Y700CpuPerf: no SCMI hardware, skipped (no /chosen/y700-cpuperf in the device tree)' out/klog.txt && ok "on, emulator: skipped" || no "on, emulator: skip line"
grep -q 'ALL STEPS DONE' out/klog.txt && grep -q 'children ran on CPUs 0 1 2 3 4 5 6 7, 8 in all' out/klog.txt && ! grep -qE 'panic\(|FAILED' out/klog.txt \
  && ok "on, emulator: boot finished on 8 cores, no panic" || { no "on, emulator: boot"; tail -15 out/klog.txt; }
! grep -qE 'Y700CpuPerf: (y700-cpu-perf=2 on|SCMI|domain|TSENS|\[)' out/klog.txt && ok "on, emulator: no mapping, no message" || no "on, emulator: the driver went on"
grep -qE '^Y700CpuClock: cpu 7 \(cluster [0-9]+, MPIDR 0x[0-9a-f]+\): 1000000 adds in [0-9]+ ns' out/klog.txt && ok "on, emulator: K4's y700-cpu-mhz measured cpu 7" || no "on, emulator: y700-cpu-mhz"
grep -a 'Y700CpuPerf\|Y700CpuClock: round' out/klog.txt | head -6 | sed 's/^/     /'
for a in "y700-cpu-perf=3:is not 1 (report) or 2 (boost)" "y700-cpu-perf=2 y700-cpu-perf-mhz0=3100:y700-cpu-perf-mhz0=3100 refused" \
         "y700-cpu-perf=2 y700-cpu-perf-hot=95:refused: y700-cpu-perf-at"; do
  KC=$K DISK=out/root tools/bundle.sh qemu "${a%%:*}" > /dev/null || { no "bundle ${a%%:*}"; continue; }
  rm -f out/klog.txt; $r bash tests/live-log.sh 60 > /dev/null 2>&1
  grep -q "Y700CpuPerf: .*${a#*:}.*nothing touched" out/klog.txt && ! grep -qE 'panic\(' out/klog.txt && ok "refused: ${a%%:*}" || no "refusal ${a%%:*}: $(grep -a Y700CpuPerf out/klog.txt)"
done

# 3.
L=/y/inputs/y700-live.dtb
o=$($r python3 -I tools/cpuperf/cpucheck.py $L 2>&1)
[ "$o" = "shmem=0x17b4e000 doorbell=0x17830104 tsens0=0xc228000 tsens1=0xc229000 masks=0x7e00007ffe" ] && ok "cpucheck: the live tree passes" || no "cpucheck on the live tree: $o"
cat > out/cpuperf-mutate.py <<'P'
import struct, sys
sys.path.insert(0, 'tools/cpuperf'); import cpucheck as C
b = open(sys.argv[1], 'rb').read()
q = lambda *v: struct.pack('>%dI' % len(v), *v)
cases = {   # altered word strings of the live tree -> the reason expected
    'mailbox tx':  (q(0, 0x17830000, 0, 0x8000), q(0, 0x17840000, 0, 0x8000), 'tx registers at 0x17840000'),
    'sram ranges': (q(0, 0, 0x17b4e000, 0x400), q(0, 0, 0x17b4f000, 0x400), 'ranges is not'),
    'tsens1 reg':  (q(0, 0xc229000, 0, 0x1000), q(0, 0xc22c000, 0, 0x1000), 'TM window is not 0xc229000'),
    'mbox chan':   (q(0x17, 0, 0x17, 2), q(0x17, 1, 0x17, 2), 'is not <&cpucp 0 &cpucp 2>'),
    'perf domain': (q(0xc, 4, 1), q(0xc, 4, 0), 'perf domain'),
    'shmem size':  (q(0, 0x200) + b'\0\0\0\x03' , q(0, 0x100) + b'\0\0\0\x03', 'reg is not <0 0x200>'),
    'rx on tx':    (q(0x18, 0x19), q(0x18, 0x18), 'the rx channel is'),
    'cpu reg':     (q(0, 0x10100), q(0, 0x10200), 'is not its name'),
}
bad = 0
for k, (old, new, why) in cases.items():
    if old not in b: print('no such bytes', k); bad = 1; continue
    try: C.place(b.replace(old, new, 1)); print('NOT refused', k); bad = 1
    except C.Refused as e:
        if why not in str(e): print('refused for another reason', k, e); bad = 1
print('altered trees refused' if not bad else 'FAILED')
P
o=$($r python3 -I out/cpuperf-mutate.py $L 2>&1); rm -f out/cpuperf-mutate.py; [ "$(tail -1 <<<"$o")" = "altered trees refused" ] && ok "cpucheck refuses altered trees" || no "cpucheck altered: $o"
MK="python3 tools/mkadt.py --reference /y/onepluspad-2pro-macos --native /y/UniXNU-native --memory data/y700-memory.json --kernel $K --args=-v"
rm -f out/BOOT-refused.BIN out/BOOT-refused.adt
msg=$($r $MK --target qemu --output out/BOOT-refused.BIN --cpuperf $L 2>&1); rc=$?
[ $rc != 0 ] && grep -q -- '--cpuperf is for the tablet only' <<<"$msg" && [ ! -e out/BOOT-refused.BIN ] && ok "mkadt --cpuperf refuses the emulator" || no "mkadt --cpuperf qemu (rc $rc): $msg"
$r python3 -I -c "import struct,sys; b=open(sys.argv[1],'rb').read(); o=struct.pack('>4I',0,0x17830000,0,0x8000); open(sys.argv[2],'wb').write(b.replace(o,struct.pack('>4I',0,0x17840000,0,0x8000),1))" $L out/cpuperf-bad.dtb
msg=$($r $MK --target y700 --output out/BOOT-refused.BIN --cpuperf out/cpuperf-bad.dtb 2>&1); rc=$?
[ $rc != 0 ] && grep -q -- '--cpuperf: the live device tree .* is not what Y700CpuPerf was built for: mailbox' <<<"$msg" && [ ! -e out/BOOT-refused.BIN ] && [ ! -e out/BOOT-refused.adt ] \
  && ok "mkadt --cpuperf refuses an altered tablet tree and writes nothing" || no "mkadt --cpuperf altered tree (rc $rc): $msg"
rm -f out/cpuperf-bad.dtb out/BOOT-refused.BIN out/BOOT-refused.adt
KC=$K DISK=out/root tools/bundle.sh y700 "$ARGS_TABLET" > /dev/null && cp out/BOOT-y700.BIN out/cpuperf-plain.BIN || no "bundle y700 without CPUPERF=1"
KC=$K DISK=out/root CPUPERF=1 tools/bundle.sh y700 "$ARGS_TABLET" > /dev/null 2> out/cpuperf-1.err || { no "bundle y700 CPUPERF=1"; cat out/cpuperf-1.err; }
d=$(tools/all-packages.sh parts compare out/BOOT-y700.BIN out/cpuperf-plain.BIN 2>&1)
diffs=$(sed -n '/^device tree:/,$p' <<<"$d" | tail -n +2 | grep -v 'random-seed' | sed 's/:.*//')
[ "$(tr -d ' ' <<<"$diffs")" = "/device-tree/choseny700-cpuperf" ] && grep -q '/chosen y700-cpuperf: 48 bytes 00e0b417000000000401831700000000' <<<"$d" \
  && ok "CPUPERF=1: only /chosen/y700-cpuperf added (48 bytes: shmem 0x17b4e000, doorbell 0x17830104, ...)" || { no "CPUPERF=1 tree difference"; echo "$d" | tail -8; }
rm -f out/cpuperf-plain.BIN out/cpuperf-1.err
[ $bad = 0 ] && echo "all passed"; exit $bad
