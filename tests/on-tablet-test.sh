#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# on-tablet-test.sh: tools/on-tablet.sh judge with made-up results: for each rule a good log and one with each condition missing. The logs go through
# 16 copies and the decay of the tablet's memory, as tools/logdec.py expects them. Runs anywhere and contacts nobody: ssh and scp are stand-ins that
# only report that they were called.
set -u; cd "$(dirname "$0")/.."; W=$(mktemp -d); trap 'rm -rf "$W"' EXIT; bad=0 count=0; export PYTHONDONTWRITEBYTECODE=1 Y700_LOCAL_ENV=/dev/null TABLET=nobody@tablet
mkdir "$W/bin"; for p in ssh scp; do printf '#!/bin/sh\necho "$0 $*" >> "%s/called"\nexit 255\n' "$W" > "$W/bin/$p"; done; chmod +x "$W/bin/"*; export PATH=$W/bin:$PATH
cat > "$W/encode.py" <<'P'     # kernel log on stdin -> retained.bin, laid out as kernel/0001-*.patch does; with an argument after the file about 8 % of the ones and 0.8 % of the zeros flip
import random, sys; sys.path.insert(0, 'tools'); import logdec as l
text = sys.stdin.buffer.read(); c = bytearray(l.SZ); ring = l.SZ - l.HEAD; head, rest = text[:l.HEAD], text[l.HEAD:]
c[:len(head)] = head
for i, b in enumerate(rest): c[l.HEAD + i % ring] = b
if rest:
    for i in range(8): c[l.HEAD + (len(rest) + i) % ring] = 0      # the gap that marks the end
m = bytearray(max(1 << 20, l.OFF + l.N * l.SZ)); random.seed(7)
for i in range(l.N):
    d = bytes(x ^ 255 for x in c) if i & 1 else bytes(c)
    if sys.argv[2:]:
        r = lambda n: (lambda v: v if n == 1 else v & r(n - 1))(random.getrandbits(8 * l.SZ))       # each bit is set with the odds 1 in 2 to the n
        v = int.from_bytes(d, 'big'); d = (v & ~(r(4) | r(6)) | r(7)).to_bytes(l.SZ, 'big')
    m[l.OFF + i * l.SZ:l.OFF + (i + 1) * l.SZ] = d
open(sys.argv[1], 'wb').write(m)
P
# t NAME WANT TITLE: judges $W/d; WANT is PASS or a piece of the reason. cut WANT TITLE PATTERN: the same log without the lines that have PATTERN.
K1="Darwin Kernel Version 25.5.0: made up"; BASE="piano-reset-after=60 vm_compression_limit=1572864"
start() { rm -rf "$W/d"; mkdir "$W/d"; printf '=== Y700 RUNNER v5 ===\nargs: %s\nentering the kernel\n' "$1" > "$W/d/log1.txt"; printf 'second boot, mode x\ncollected\ndone marker ok\n' > "$W/d/log2.txt"; }
t() { count=$((count + 1)); o=$(bash tools/on-tablet.sh judge "$1" "$W/d" 2>&1 < "${IN:-/dev/null}"); rc=$?
  if [ "$2" = PASS ]; then [ $rc = 0 ] && grep -q "^PASS" <<< "$o"; else [ $rc = 1 ] && grep "^NOT PASSED" <<< "$o" | grep -qF -- "$2" && ! grep -q "^PASS" <<< "$o"; fi && echo "ok   $1: $3" || { echo "FAIL $1: $3 (exit $rc, wanted: $2)"; echo "$o" | head -6; bad=1; }; }
klog() { python3 "$W/encode.py" "$W/d/retained.bin" ${DECAY:-}; }
run() { start "$ARGS"; [ -z "${OWNER:-}" ] || echo "$OWNER" > "$W/d/owner.txt"; klog; t "$NAME" "$1" "$2"; }
without() { run "$2" "without: $1" < <(grep -vE -- "$1" <<< "$GOOD"); }
with() { run "$2" "with: $1" < <(sed "\$i\\
$1" <<< "$GOOD"); }                                      # one line before the last

NAME=speed; s() { start "-"; printf "$1\n" >> "$W/d/log1.txt"; }
s "card read 256 MB in 12800 ms"; t speed PASS "20 MB/s"; grep -q "20 MB/s, 2048 MB would take 102 s" <<< "$o" || { echo "FAIL speed: wrong sum"; bad=1; }
s "card read 256 MB in 12800 ms\ncard read 256 MB in 3000 ms (raw)"; t speed PASS "two ways of reading"
s "nothing"; t speed "no line 'card read" "no line"; s "card read 4 MB in 10 ms"; t speed "says nothing" "too little"; s "card read 256 MB in 0 ms"; t speed "says nothing" "no time"
s "card read 256 MB in 12800 ms\ncard read error 0x7"; t speed "reading the card failed" "an error after a good line"
s "card read 256 MB in 12800 ms"; echo "second boot" > "$W/d/log2.txt"; t speed "second boot did not finish" "no second boot"

NAME=shell ARGS="-v $BASE rd=md0 piano-reset-after=300 y700-user-run=echo_Y700_bash:_\$((6*7))"
GOOD="$K1
Kernel boot args: $ARGS echo Y700 bash: \$((6*7)) \$BASH_VERSION
apfs_log_op_with_proc:3290: md0s1 mount-complete volume ramdisk, requested by: kernel_task (pid 0); parent: kernel_task (pid 0)
Y700 bash: 42 3.2.57(1)-release
piano-reset-after: 300 s reached, PSCI SYSTEM_RESET"
run PASS "good" <<< "$GOOD"; DECAY=decay run PASS "good, through the decay" <<< "$GOOD"; without "Y700 bash: 42" "did not print the agreed line"; without "volume ramdisk" "RAM disk was not mounted"
run "did not print the agreed line" "the line only as text in the boot arguments" < <(sed 's/^Y700 bash: 42.*//; s/echo Y700 bash: .*/echo Y700 bash: 42 3.2.57/' <<< "$GOOD")
without "SYSTEM_RESET" "the timed reset did not end it"; with "panic(cpu 0 caller 0x0): made up" "panicked"; without "Darwin Kernel" "no kernel log"
start "$ARGS"; printf 'kernel collection 00\narguments         %s\n' "$ARGS" > "$W/d/parts.txt"; klog <<< "$GOOD"; t shell PASS "the package's own arguments"
printf 'arguments         other\n' > "$W/d/parts.txt"; t shell "not from the package" "results of another package"
read -r SZ HEAD <<< "$(python3 -c "import sys; sys.path.insert(0, 'tools'); import logdec as l; print(l.SZ, l.HEAD)")"; fill() { yes "a line that only fills the log" | head -c "$1"; echo; }
start "$ARGS"; { head -4 <<< "$GOOD"; fill $((2 * SZ)); tail -1 <<< "$GOOD"; } | klog; t shell PASS "long log, the line is in its head"
start "$ARGS"; { head -3 <<< "$GOOD"; fill $HEAD; echo "Y700 bash: 42 3.2.57"; fill $((2 * SZ)); tail -1 <<< "$GOOD"; } | klog; t shell "did not print the agreed line" "long log, the line was in its middle"
grep -q "its middle is lost" <<< "$o" || { echo "FAIL shell: no word about the lost middle"; bad=1; }

NAME=bars ARGS="$BASE native-gop-display-bars=1 native-gop-display-flip=0 native-gop-display-gpu-fence=0" OWNER=yes
GOOD="$K1
NativeGopDisplay: probe on AppleParavirtGPU (ADT disp0): taking it
NativeGopDisplay: boot framebuffer 0xfc800000 1904x3040 row 7616 depth 32
NativeGopDisplay: framebuffer shows the colour bars
NativeGopDisplay: copy thread started
NativeGopDisplay: started, display 1904x3040 at 60 Hz, 1x1 mm, no refresh copies, thumbnail off: 0 s (at most 0, 0: no limit)
piano-reset-after: 60 s reached, PSCI SYSTEM_RESET"
run PASS "good" <<< "$GOOD"; without "started, display" "did not start"; without "colour bars" "did not draw the bars"; without "SYSTEM_RESET" "the timed reset did not end it"; with "panic(cpu 0 caller 0x0): made up" "panicked"
with "NativeGopDisplay: refused: the framebuffer is not where it should be" "refused something"; with "NativeGopDisplay: cannot map the framebuffer at 0xfc800000" "refused something"
run "did not start with 1904x3040" "another size" < <(sed 's/display 1904x3040/display 800x600/' <<< "$GOOD")
OWNER=no run "but the answer about the screen was 'no'" "the owner saw no bars" <<< "$GOOD"; OWNER= run "nobody has answered" "no answer" <<< "$GOOD"
echo yes > "$W/in"; OWNER= IN=$W/in run PASS "the owner answers on the terminal" <<< "$GOOD"; t bars PASS "judged again, not asked again"
ARGS="-v $ARGS" run "the boot had -v" "with -v" <<< "$GOOD"; ARGS="$ARGS native-gop-display-bars=0" run "do not ask for the bars" "the last value counts" <<< "$GOOD"

NAME=frame ARGS="$BASE piano-reset-after=300 exec-log=1 native-gop-display-flip=0 rd=md0"
log() { echo "$K1
Kernel boot args: $ARGS
NativeGopDisplay: boot framebuffer 0xfc800000 1904x3040 row 7616 depth 32
NativeGopDisplay: framebuffer cleared to black
NativeGopDisplay: started, display 1904x3040 at 60 Hz, 1x1 mm, no refresh copies, thumbnail off: 0 s (at most 0, 0: no limit)
exit: pid 80 WindowServer status 0x6
exec: pid 81 WindowServer
NativeGopDisplay: first swap submitted by pid 81 WindowServer
NativeGopDisplay: first frame (swap 1); boot console released from the screen (at 201000 ms)
NativeGopDisplay: first copy 1904x3040 format 0x42475241 into the framebuffer in 9000 us
NativeGopDisplay: a cacheable mapping of a 1904x3040 surface was refused: it is read uncached
exit: pid 90 bash status 0
piano-reset-after: 300 s reached, PSCI SYSTEM_RESET"; }
GOOD=$(log); L="does not show a frame of a WindowServer"; said() { grep -qF -- "$1" <<< "$o" || { echo "FAIL frame: tests/frame.py gave another reason than: $1"; echo "$o" | head -6; bad=1; }; }
run PASS "good" <<< "$GOOD"; DECAY=decay run PASS "good, through the decay" <<< "$GOOD"; without "started, display" "did not start"; without "first swap" "$L"; said "nobody submitted"; without "first copy" "$L"; said "did not copy it"
run "was copied to the screen's memory" "a frame of another size" < <(sed 's/copy 1904x3040/copy 64x64/' <<< "$GOOD"); run "$L" "the driver names no process" < <(sed 's/ by pid 81 WindowServer//' <<< "$GOOD"); said "does not say which process"
run "$L" "somebody else's frame" < <(sed 's/by pid 81 WindowServer/by pid 60 recoveryosd/' <<< "$GOOD"); said "came from recoveryosd"
for e in "exit: pid 81 WindowServer status 0x6" "crash: pid 81 WindowServer exc 1 code 0x1 0x0" "abort: pid 81 WindowServer cache 0x0"; do with "$e" "$L"; said "ended after its frame"; done
without "SYSTEM_RESET" "the timed reset did not end it"; with "panic(cpu 0 caller 0x0): made up" "$L"; said "the kernel panicked"; without "Kernel boot args" "$L"; said 'lines "Kernel boot args:"'
run "refused something" "a refusal before the start" < <(sed '3s/.*/NativeGopDisplay: refused: the screen is not the one of the Y700/' <<< "$GOOD")
GOOD0=$GOOD ARGS0=$ARGS; other() { ARGS=$1; GOOD=$(log); run "$2" "$3" <<< "$GOOD"; ARGS=$ARGS0 GOOD=$GOOD0; }
other "$ARGS native-gop-display-bars=1" "the colour bars were on" "bars on"; other "$ARGS native-gop-display-bars=0 native-gop-display-bars=1" "the colour bars were on" "bars on by the last value"; other "-v $ARGS" "the boot had -v" "with -v"
other "${ARGS/exec-log=1 /}" "$L" "without exec-log=1"; other "$ARGS exec-log=0" "exec-log=0" "exec-log off by the last value"; other "$ARGS filler=$(printf 'x%.0s' $(seq 250))" PASS "a long command line"
ARGS="$ARGS y700-x=1" run "$L" "the loader's log of another boot" <<< "$GOOD"; said "not the same boot"
OWNER=no run "but the answer about the screen was 'no'" "the owner saw something else" <<< "$GOOD"; OWNER= run "nobody has answered" "no answer" <<< "$GOOD"
start "$ARGS"; echo yes > "$W/d/owner.txt"; klog <<< "$GOOD"; t frame-2 PASS "a name with an addition"; t picture "no rule for this name" "a name without a rule"
OWNER=
NAME=gpuprobe ARGS="-v $BASE y700-gpu-probe=1 sheng-smp=1" GOOD="$K1
Y700Gpu: probe start (read-only: no register writes, no votes, no SCM calls, no ZAP/GX/LLCC)
Y700Gpu: GCC: GPU config AHB enabled (on), GPLL0 GPU votes set, GPLL0 locked
Y700Gpu: SMEM 0x81d00000: socinfo (item 137); if the log ends here, an SMEM page aborted
Y700Gpu: probe done: gcc=ahb-on cx=on pll0=locked smmu=read gmu=read drv2=idle cmddb=ok soc=618 bin=1
piano-reset-after: 60 s reached, PSCI SYSTEM_RESET"
run PASS "good" <<< "$GOOD"; DECAY=decay run PASS "good, through the decay" <<< "$GOOD"; without "probe start" "did not start"; without "probe done" "did not finish"
with "panic(cpu 0 caller 0x0): made up" "panicked"; without "SYSTEM_RESET" "timed reset"

NAME=usbhostprobe ARGS="-v $BASE y700-usbhost-probe=1 y700-delay-spin-us=20 sheng-smp=1" GOOD="$K1
Y700UsbHost: probe start (read-only: no register writes; no PMIC, SPMI, I2C, PHY or SMMU programming)
Y700UsbHost: DWC3: gsnpsid=33313130 (DWC_usb31) gversion=3230302a gctl=00102005 (role 2 device) gsts=00000000 (curmod 0) guctl=00000000 guctl1=00000000 gsbuscfg0=00000000
Y700UsbHost: SMMU 0x15000000: stream 0x40 group, S2CR, and its bank's CBAR/CBA2R/SCTLR/TTBRs
Y700UsbHost: probe done: core=on ip=DWC_usb31 gversion=3230302a role=device halted=yes xhci=ok ports=2 ac64=1 ppc=1 qmp=off port=long-edge port smmu=bypass-bank refused=0
piano-reset-after: 60 s reached, PSCI SYSTEM_RESET"
run PASS "good" <<< "$GOOD"; DECAY=decay run PASS "good, through the decay" <<< "$GOOD"; without "probe start" "did not start"; without "probe done" "did not finish"
with "panic(cpu 0 caller 0x0): made up" "panicked"; without "SYSTEM_RESET" "timed reset"

NAME=powerprobe ARGS="-v piano-reset-after=360 vm_compression_limit=1572864 y700-power-probe=2 y700-power-watch=240 y700-delay-spin-us=20 sheng-smp=1" GOOD="$K1
Y700PowerProbe: probe start (mode 2, watch 240 s; read-only: no register writes but the SPMI observer's read commands)
Y700PowerProbe: pins: gpio29 ctl=00000001 io=00000000 (long-edge port), gpio61 ctl=00000001 io=00000000 (orientation 0)
Y700PowerProbe: aoss: magic=4d41494c +0c=0000ffff +14=0000ffff +24=0000ffff +2c=00000000 -> 1700 (elden 1700)
Y700PowerProbe: rsc: drv2 id=00030800 (elden 30800)
Y700PowerProbe: cmd-db: lcx.lvl present 0x30080, lmx.lvl present 0x30020
Y700PowerProbe: smem: APPS/ADSP partition present (+0x9e000, 0x10000 bytes), global partition present (+0x1000, 0x9d000 bytes)
Y700PowerProbe: smp2p-in: item 443 absent (0 bytes), slave-kernel index -1 value 00000000 (fatal 0 ready 0 handover 0 stop-ack 0), item 429 (ours) absent
Y700PowerProbe: glink: item 478 present (32 bytes), 479 present (16384 bytes), 480 absent (0 bytes)
Y700PowerProbe: adsp: cold (items 0x30c, elden 0x30c; all as elden read it before its ADSP start)
Y700PowerProbe: [0 s] typec: role sink, port mode sink-only (02), partner source Rp default
Y700PowerProbe: [0 s] vbus: detected yes, at 5 V yes, at 0 V no, error no
Y700PowerProbe: probe done: adsp=cold items=0x30c cmddb=ok refused=0 pmic=ok role=sink cc=CC1 vbus=yes portmode=sink-only charger=disabled commands=447
piano-reset-after: 360 s reached, PSCI SYSTEM_RESET"
run PASS "good" <<< "$GOOD"; DECAY=decay run PASS "good, through the decay" <<< "$GOOD"; without "probe start" "did not start"; without "probe done" "did not finish"
grep -v "probe done" <<< "$GOOD" > "$W/cut"; run "did not finish" "cut off in the middle" < <(sed '/ smem: /,/ adsp: /d' "$W/cut")
for x in pins aoss rsc cmd-db smem smp2p-in glink adsp; do without "^Y700PowerProbe: $x: " "no '$x' line"; done
ch() { run "$2" "$1" < <(sed "$1" <<< "$GOOD"); }
ch 's/refused=0/refused=3/' "some loads were refused"; ch 's/pmic=ok/pmic=failed/' "the PMIC half is 'failed'"; ch 's/pmic=ok/pmic=other-layout/' "the PMIC half is 'other-layout'"; ch 's/pmic=ok/pmic=off/' "the PMIC half is 'off'"
ch 's/item 443 absent/item 443 corrupt/' "SMEM was not readable"; ch 's/480 absent/480 unread/' "SMEM was not readable"; ch 's/ADSP partition present/ADSP partition bad-partition/' "SMEM was not readable"
ch 's/ADSP partition present/ADSP partition no-partition/' "SMEM was not readable"; ch 's/global partition present/global partition no-partition/' "SMEM was not readable"; ch 's/cmddb=ok/cmddb=bad/' "cmd-db does not name"
ch 's/vbus=yes/vbus=unread/' "no vbus"; ch 's/role=sink//' "no role"; ch 's/adsp=cold/adsp=/' "no ADSP state"
for a in running unclear; do run PASS "the ADSP is $a" < <(sed "s/adsp=cold/adsp=$a/" <<< "$GOOD"); grep -q "^NOTE: the ADSP is '$a'" <<< "$o" || { echo "FAIL powerprobe: no note for $a"; bad=1; }; done
run PASS "nothing attached at the end" < <(sed 's/role=sink cc=CC1 vbus=yes/role=none cc=- vbus=no/' <<< "$GOOD")
with "panic(cpu 0 caller 0x0): made up" "panicked"; without "SYSTEM_RESET" "timed reset"
ARGS="${ARGS/probe=2/probe=1}" run "not a powerprobe image" "loads only" <<< "$GOOD"; ARGS="${ARGS/y700-power-probe=2 /}" run "not a powerprobe image" "without y700-power-probe" <<< "$GOOD"

# U4 H2: the host session through the hand-off
H="Y700UsbHostH2:"; DONE="$H session done: release=released switch=ok noop=PASS watch=ok ports=2 usb2-port=1 seen=0x2 changes=1 stop=ok back=ok reclaim=device stores=61 refused=0 unmapped=0"
NAME=usbhost2 ARGS="$BASE y700-usb-console=1 y700-usb-cold=0 y700-usb-smmu=0 y700-usb-handoff=1 y700-usbhost=2 y700-usbhost-at=60 y700-usbhost-back=120 sheng-smp=1" GOOD="$K1
Y700Usb: hand-off on (y700-usb-handoff=1): Y700UsbHostH2 may borrow the controller (UsbHandoff.h)
$H y700-usbhost=2 on SM8750 (MIDR 0x512f0010, timer 19200000 Hz, y700-main-base 0x880000000): at 60 s, back 120 s
$H Y700Usb release: released
$H No-Op: event 23452000 00000000 01000000 00008400: type 33 code 1 for TRB 0x23452000 (expected 0x23452000) after 12 us, 0 other events (ports 0), USBSTS 00000008: PASS
$H port 1 (USB 2) +31.5 s: PORTSC 00020203: connected 1 enabled 1 power 1 reset 0 over-current 0, link state 0, speed -, changes 001
Y700Usb: host opened CDC console (DTR=1 RTS=1, reclaims 0)
Y700Usb: hand-off: reclaimed (1): the device runs again; the console replays from log byte 81234 (bytes the ring overwrote meanwhile are counted as lost at the next read: monitor command status)
$H Y700Usb reclaim: device
Y700Usb: host opened CDC console (DTR=1 RTS=1, reclaims 1)
$DONE
piano-reset-after: 60 s reached, PSCI SYSTEM_RESET"
run PASS "good" <<< "$GOOD"; DECAY=decay run PASS "good, through the decay" <<< "$GOOD"
without "y700-usbhost=2 on SM8750" "did not start"; without "session done" "no 'session done' line"; without "hand-off: reclaimed" "no 'hand-off: reclaimed'"
run "console did not come back" "the console open only before the reclaim" <<< "$(awk '/hand-off: reclaimed/ { r = 1 } !(r && /host opened CDC/)' <<< "$GOOD")"
run "console did not come back" "an earlier open, its line printed after the reclaim" <<< "${GOOD//reclaims 1)/reclaims 0)}"
with "panic(cpu 0 caller 0x0): made up" "panicked"; without "SYSTEM_RESET" "timed reset"
for c in "release=released/release=refused/did not release" "switch=ok/switch=FAIL/host switch failed" "noop=PASS/noop=FAIL/No-Op" "watch=ok/watch=HSE/port watch" "refused=0/refused=1/outside the H2 write list" \
         "unmapped=0/unmapped=1/outside the mapped windows" " unmapped=0//outside the mapped windows" "watch=ok/watch=halted/port watch" "watch=ok/watch=not-ready/port watch" \
         "stop=ok/stop=FAIL/way back" "back=ok/back=FAIL/way back" "reclaim=device/reclaim=failed/take the controller back" "seen=0x2/seen=0x0/no device was seen" \
         "seen=0x2/seen=0x4/no device was seen" "reclaim=device/reclaim=device PINNED/pinned"; do
  IFS=/ read -r from to why <<< "$c"; run "$why" "session done: $to" <<< "${GOOD/"$from"/"$to"}"; done
with "$H PINNED: the xHCI did not confirm its stop: the controller and its DMA stay with the host side: nothing more is touched" "pinned"
ARGS="$BASE y700-usb-console=1 y700-usbhost=2" run "not a usbhost2 image" "without y700-usb-handoff=1" <<< "$GOOD"
for a in y700-usb-cold y700-usb-smmu; do
  ARGS="${ARGS/"$a=0"/"$a=1"}" run "not a safe usbhost2 image" "$a=1" <<< "$GOOD"; ARGS="${ARGS/"$a=0 "/}" run "not a safe usbhost2 image" "without $a=0" <<< "$GOOD"; done
for a in y700-usb-port=0 y700-usb-pmic-probe=1 y700-usb-pmic-reset=1; do ARGS="$ARGS $a" run "not a safe usbhost2 image" "$a" <<< "$GOOD"; done

# U5: the OTG adapter
O="Y700UsbOtg:"
NAME=usbotg1 ARGS="$BASE y700-usb-console=1 y700-usb-cold=0 y700-usb-smmu=0 y700-usb-handoff=1 y700-usbhost=2 y700-usbotg=3 sheng-smp=1" GOOD="$K1
$O session armed: level 3 (power) in 70 s for 110 s
$O power: 5 V is there: +25000 ms: attached 1
$H port 1 (USB 2) +31.5 s: PORTSC 00020203: connected 1 enabled 0 power 1 reset 0 over-current 0, link state 0, speed -, changes 001
$O power: off (read back) after 31000 ms: detached
$O session done: level=3 ran=yes fault=none role=source-and-back rd=yes partner=rd attaches=1 enables=1 powered=1 hold-ms=31000 itself=no off=yes
$O session end: config=as-found writes=8 refused=0 failed=0
$DONE
piano-reset-after: 60 s reached, PSCI SYSTEM_RESET"
ch() { run "$2" "$1" < <(sed "$1" <<< "$GOOD"); }
run PASS "good" <<< "$GOOD"; without "session armed" "did not start"; without "$O session done" "did not end"; without "session end" "did not end"; without "SYSTEM_RESET" "timed reset"; with "panic(cpu 0 caller 0x0): made up" "panicked"
ch 's/off=yes/off=NO/' "SAFETY: the booster"; with "$O power: OFF NOT CONFIRMED: PULL THE ADAPTER OUT NOW; trying on" "SAFETY: the booster"; ch 's/role=source-and-back/role=STUCK/' "SAFETY: the port"; ch 's/as-found/CHANGED/' "SAFETY: the port"
ch '/Y700UsbOtg/s/refused=0/refused=1/' "outside the list"; ch 's/ran=yes/ran=no/' "nothing was written"; with "$O BACKFEED GUARD: power from outside: booster off, back to sink-only: x" "the backfeed guard"; ch 's/fault=none/fault=port-not-empty/' "stopped early (port-not-empty)"
ch 's/rd=yes partner=rd/rd=no partner=none/' "NO RD SEEN (partner: none)"; ch 's/rd=yes partner=rd/rd=no partner=ra-only/' "NO RD SEEN (partner: ra-only)"; ch 's/enables=1 powered=1/enables=0 powered=0/' "RD SEEN BUT NOT STEADY"; without "USB 2. .31.5 s" "NOTHING CONNECTED while"; run "NOTHING CONNECTED while" "connected before the 5 V" < <(awk '/USB 2\) \+31/ { next } /power: 5 V/ { print "Y700UsbHostH2: port 1 (USB 2) +1.0 s: PORTSC 0: connected 1 enabled 0" } 1' <<< "$GOOD")
ch 's/fault=none/fault=no-5v/; s/powered=1/powered=0/' "RD SEEN BUT NO 5 V"; ch 's/fault=none/fault=otg-fault/' "then otg-fault"
ch 's/seen=0x2/seen=0x0/' "NOTHING CONNECTED"; without "Y700UsbHostH2: session done" "RD AND 5 V SEEN, but the host session did not come back"; ch 's/switch=ok/switch=failed/' "has failed for switch"
NAME=usbotg0 ARGS="$BASE y700-usbotg=2 sheng-smp=1" GOOD="$(sed 's/level 3 (power)/level 2 (role)/; s/level=3/level=2/; s/enables=1 powered=1/enables=0 powered=0/; /power: /d; /Y700UsbHostH2/d' <<< "$GOOD")"
run PASS "role only" <<< "$GOOD"; ch 's/fault=none/fault=otg-fault/' "Rd seen, then otg-fault"; ch 's/rd=yes partner=rd/rd=no partner=none/' "NO RD SEEN"; ARGS="$BASE y700-usbotg=1" run "not a usbotg image" "look only" <<< "$GOOD"

# W1 T0: the read-only store probe on the desktop
S="Y700UfsStore:"
NAME=w1t0 ARGS="$BASE data-persist=1 y700-ufs-data=0DAA0B20-CF3C-4661-B2D8-AD6C53337EC8,22751232,123871226 data-store-lba=22751232 piano-reset-after=420" OWNER=yes GOOD="$K1
$S GPT: primary header CRC 3c3b11fa, backup header at 123871231 CRC 02cb79f4, backup entries at 123871227, entries CRC eeae05db
$S Data partition: the same (data-persist=1, read-only build)
$S window: blank (all zero): header and all 192 bitmap blocks zero
$S first 1 MiB of macos_data (LBA 22751232..22751487): all zero
NativeRamBlock: store bridge: Y700UfsStoreRO
$S open (data-persist=1): read-only
NativeRamBlock: Data is volatile this boot (state 1, data-persist=1): its changes stay in RAM and are gone at the next boot
Got boot device = IOService:/x/Y700 read-only OS Media/AppleAPFSContainerScheme
apfs_log_op_with_proc: disk3s1 mount-complete volume Data, requested by: launchd (pid 1)
exec: pid 91 WindowServer
piano-reset-after: 420 s reached, PSCI SYSTEM_RESET"
run PASS "good" <<< "$GOOD"; without "Data partition" "did not say the same"; without "window: blank" "not all zero"; without "first 1 MiB" "first 1 MiB"
without "store bridge" "did not find the read-only store"; without "open \(data-persist" "not opened read-only"; without "state 1" "blank store"
without "backup entries at" "both copies"; with "$S window sealed: LBA 22751232..29042880" "write-build lines"; with "panic(cpu 0 caller 0x0): made up" "panicked"
run "did not say the same" "a refused check" < <(sed 's/Data partition: the same/Data partition: REFUSED: GPT: entries CRC/' <<< "$GOOD")
OWNER=
# W1 T1: the 1 MiB write test
NAME=w1t1 ARGS="$BASE y700-ufs=2 y700-ufs-data=0DAA0B20-CF3C-4661-B2D8-AD6C53337EC8,22751232,123871226 y700-ufs-wtest=256 piano-reset-after=300 rd=md0" GOOD="$K1
$S Data partition: the same (data-persist=0, y700-ufs-wtest, write build)
$S T1 write test: LBA 22751232..22751487 (256 blocks), WRITE(10) and SYNCHRONIZE CACHE(10) only
$S T1: before: 256 zero blocks, 0 left by a cut T1 run
$S T1: pass 1: 256 blocks written (no FUA), flushed, read back equal
$S T1: pass 2: block 22751232 written with FUA, read back equal
$S T1: zeroed again: yes, read back all zero
$S T1 write test: PASS (writes 17, syncs 2, failures 0); window closed
Y700 init: ALL STEPS DONE
piano-reset-after: 300 s reached, PSCI SYSTEM_RESET"
run PASS "good" <<< "$GOOD"; without "Data partition" "nothing was written"; without "T1: before" "before the test"; without "pass 1" "pass 1"
without "pass 2" "pass 2"; without "zeroed again" "not zeroed"; without "T1 write test: PASS" "verdict"; without "ALL STEPS" "init did not finish"
with "Y700Ufs: WRITE(10) failed: 0x2bc status 0x2 sense 030c00 residual 0 flags 00" "a write or flush failed"; without "SYSTEM_RESET" "timed reset"
run "before the test" "a foreign region" < <(sed 's/T1: before: 256 zero blocks, 0 left by a cut T1 run/T1: before: 70 zero blocks, 0 left by a cut T1 run; stopping/' <<< "$GOOD")
run "not all zero before" "a cut T1 run before" < <(sed 's/T1: before: 256 zero blocks, 0 left by a cut T1 run/T1: before: 200 zero blocks, 56 left by a cut T1 run/' <<< "$GOOD")
run "exactly 17 writes" "more writes than the list" < <(sed 's/writes 17, syncs 2/writes 18, syncs 2/' <<< "$GOOD")
# W2 T2: the store's first boot (init on an all-zero window), desk-7k5i (seed 86130a1b)
STA="$BASE data-persist=2 y700-ufs-data=0DAA0B20-CF3C-4661-B2D8-AD6C53337EC8,22751232,123871226 data-store-lba=22751232 piano-reset-after=900"
DESKUP="Got boot device = IOService:/x/Y700 read-only OS Media/AppleAPFSContainerScheme
apfs_log_op_with_proc: disk3s1 mount-complete volume Data, requested by: launchd (pid 1)
exec: pid 1 launchd
exec: pid 91 WindowServer"
NAME=w1t2 ARGS="$STA y700-ufs-store-init=1" OWNER=yes GOOD="$K1
$S GPT: primary header CRC 3c3b11fa, backup header at 123871231 CRC 02cb79f4, backup entries at 123871227, entries CRC eeae05db
$S Data partition: the same (data-persist=2, write build)
$S quiesce armed: 60 s before piano-reset-after, and on the CDC reset (y700-ufs-quiesce)
NativeRamBlock: store bridge: Y700UfsStoreRW
$S window: blank (all zero): header and all 192 bitmap blocks zero
$S window sealed: LBA 22751232..29042880, blank: NativeRamBlock makes the store
$S open (data-persist=2, init): read-write
NativeRamBlock: data-store-lba=22751232: window at LBA 22751232, store new, bound to it
NativeRamBlock: Data store state 3 (1 blank, 2 resumed, 3 fresh, 4 failed, 7 kept), header 1, first LBA 22751232, 6291456 pages, direct 1, seed 86130a1b, store seed -, flags 2, generation 1, present 0
$DESKUP
$S quiesced (timed reset in 60 s): flush ok, window closed (writes 4300, syncs 143, frozen refusals 0)
piano-reset-after: 900 s reached, PSCI SYSTEM_RESET"
run PASS "good" <<< "$GOOD"; DECAY=decay run PASS "good, through the decay" <<< "$GOOD"
without "Data partition" "did not say the same"; without "quiesce armed" "not armed"; without "store bridge" "write build's store"; without "window: blank" "not all zero"
without "window sealed" "not sealed"; without "open \(data-persist" "with init"; without "store new" "new store bound"; without "Data store state" "fresh store"
without "quiesced" "flush ok"; without "WindowServer" "WindowServer"; without "SYSTEM_RESET" "timed reset"; without "backup entries at" "both copies"
run "fresh store" "another seed" < <(sed 's/seed 86130a1b, store/seed b09dd808, store/' <<< "$GOOD")
run "not sealed" "a wider window" < <(sed 's/22751232\.\.29042880/22751232..123871226/' <<< "$GOOD")
run "flush ok" "the flush failed" < <(sed 's/flush ok/flush FAILED/' <<< "$GOOD")
with "NativeRamBlock: Data is volatile this boot (state 4, data-persist=2): its changes stay in RAM and are gone at the next boot" "RAM disk"
with "NativeRamBlock: volatile: budget 1536 MiB (data-volatile-mib)" "RAM disk"
with "$S WRITE(10) lba 22751300 x8 failed (0x2bc): the window is closed for this boot" "failed command"; with "$S quiesce INCOMPLETE (timed reset in 60 s): not finished in 60000 ms: unclean reset" "failed command"
with "Y700Ufs: SYNCHRONIZE CACHE(10) failed: 0x2bc" "a write or flush failed"; with "apfs: Container corruption detected by obj_checksum_verify" "damaged object"
with "panic(cpu 0 caller 0x0): made up" "panicked"
ARGS="$STA" run "with y700-ufs-store-init=1" "judged without init in the arguments" <<< "$GOOD"
OWNER=no run "answer about the screen was 'no'" "the owner saw no desktop or saved no file" <<< "$GOOD"
GOOD2=$GOOD
# W2 T3: resume of T2's store (no init); w1t3-daily (the Wi-Fi daily desk) is judged as w1t3
NAME=w1t3 ARGS="${STA/piano-reset-after=900/piano-reset-after=1200}" OWNER=yes GOOD="$K1
$S GPT: primary header CRC 3c3b11fa, backup header at 123871231 CRC 02cb79f4, backup entries at 123871227, entries CRC eeae05db
$S Data partition: the same (data-persist=2, write build)
$S quiesce armed: 60 s before piano-reset-after, and on the CDC reset (y700-ufs-quiesce)
NativeRamBlock: store bridge: Y700UfsStoreRW
$S window: valid store: SHNGDATA v1, 6291456 pages, seed 86130a1b, generation 1, flags 2
$S window sealed: LBA 22751232..29042880, resuming the store
$S open (data-persist=2): read-write
NativeRamBlock: data-store-lba=22751232: window at LBA 22751232, store bound to it
NativeRamBlock: Data store state 2 (1 blank, 2 resumed, 3 fresh, 4 failed, 7 kept), header 0, first LBA 22751232, 6291456 pages, direct 1, seed 86130a1b, store seed 86130a1b, flags 2, generation 1, present 235398
$DESKUP
$S quiesced (timed reset in 60 s): flush ok, window closed (writes 4300, syncs 143, frozen refusals 2)
piano-reset-after: 1200 s reached, PSCI SYSTEM_RESET"
run PASS "good" <<< "$GOOD"
NAME=w1t3-daily ARGS="${ARGS} y700-data-required=1 y700-wifi=8 y700-wifi-net=2" run "Y700Wifi did not start stage 8" "daily without Wi-Fi" <<< "$GOOD"
NAME=w1t3-daily ARGS="${ARGS} y700-data-required=1 y700-wifi=8 y700-wifi-net=2" run PASS "daily: required, Wi-Fi stage 8" < <(sed '2i\
Y700Wifi: stage 8 on SM8750 (made up)' <<< "$GOOD")
NAME=w1t3-daily run "y700-data-required=1, y700-wifi=8" "daily judged on a plain T3 line" <<< "$GOOD"
with "Y700Ufs: READ(10) lba 22751300 x8 failed: 0x2bc status 0x2 sense 030c00" "a UFS read failed"
run "not at piano-reset-after" "a reset at another time" < <(sed 's/1200 s reached/60 s reached/' <<< "$GOOD")
without "valid store" "T2's store"; without "resuming" "for a resume"; without "store bound" "bound to LBA"; without "Data store state" "did not resume"
without "quiesced" "flush ok"; without "SYSTEM_RESET" "timed reset"
run "did not resume" "present 0" < <(sed 's/present 235398/present 0/' <<< "$GOOD")
run "did not resume" "a store of another seed" < <(sed 's/store seed 86130a1b/store seed b09dd808/' <<< "$GOOD")
with "NativeRamBlock: the store belongs to seed b09dd808 (this seed 86130a1b): kept; Data is volatile this boot; data-store-replace=1 starts over" "RAM disk"
with "$S open (data-persist=2): refused: window blank" "a store refusal"
ARGS="$STA y700-ufs-store-init=1" run "without y700-ufs-store-init" "judged with init in the arguments" <<< "$GOOD"
ARGS="${STA/data-persist=2/data-persist=1}" run "data-persist=2" "judged with data-persist=1" <<< "$GOOD"
NAME=w1t3-daily ARGS="$STA y700-data-required=1 y700-wifi=8 y700-wifi-net=2" run "a profile line" "daily: a profile line is refused before printing" < <(sed '$i\
PianoWifi: ssid=home psk=secret' <<< "$GOOD")
# W3: fastboot runs (no log1.txt): the image's line in args.txt (tools/fb-tablet.sh) or none, the USB console in usb.txt; and the power-off ending
GOOD3=$GOOD
fbrun() {   # WANT TITLE; stdin: the kernel log. FBARGS: the image's line (unset: no args.txt); USBLOG: the USB console (unset: no usb.txt)
  rm -rf "$W/d"; mkdir "$W/d"; printf 'second boot, mode x\ncollected\ndone marker ok\n' > "$W/d/log2.txt"
  [ -z "${FBARGS:-}" ] || printf '%s\n' "$FBARGS" > "$W/d/args.txt"; [ -z "${USBLOG:-}" ] || printf '%s\n' "$USBLOG" > "$W/d/usb.txt"
  [ -z "${OWNER:-}" ] || echo "$OWNER" > "$W/d/owner.txt"; klog; t "$NAME" "$1" "fastboot run: $2"; }
NAME=w1t2 G2R=$(sed '1a\
piano-reset-after: reset at 900 s, Gunyah watchdog armed (32 s bite)' <<< "$GOOD2")
fbrun PASS "no boot line: data-persist and init from the store's lines, the reset time from the kernel's" <<< "$G2R"
LOST=$(grep -v "quiesce armed\|store new" <<< "$G2R")
USBLOG=$(grep "quiesce armed\|store new\|Data partition" <<< "$G2R") fbrun PASS "lines lost in the retained log are in the USB console (12-15 T2)" <<< "$LOST"
fbrun "not armed" "lines lost in the retained log and no USB console" <<< "$LOST"
USBLOG="$S quiesce armed: 60 s before piano-reset-after, and on the CDC reset (y700-ufs-quiesce)" fbrun "new store bound" "only one of the lost lines in the USB console" <<< "$LOST"
fbrun "y700-ufs-store-init=1" "no boot line, the open says no init" < <(sed 's/open (data-persist=2, init)/open (data-persist=2)/' <<< "$G2R")
fbrun "data-persist=2 image" "no boot line, the store says data-persist=0" < <(sed 's/the same (data-persist=2, write build)/the same (data-persist=0, write build)/' <<< "$G2R")
fbrun "erase" "no boot line, the open says erase" < <(sed 's/open (data-persist=2, init)/open (data-persist=2, init, erase)/' <<< "$G2R")
USBLOG="$S open (data-persist=2): refused: made up" fbrun "a store refusal" "a refusal only in the USB console" <<< "$G2R"
USBLOG="NativeRamBlock: Data is volatile this boot (state 4, data-persist=2): made up" fbrun "RAM disk" "the RAM disk only in the USB console" <<< "$G2R"
fbrun "not at piano-reset-after=?" "no boot line and no kernel line with the reset time" <<< "$GOOD2"
FBARGS="$STA y700-ufs-store-init=1" fbrun PASS "the image's line in args.txt" <<< "$GOOD2"
FBARGS="${STA/data-persist=2/data-persist=0} y700-ufs-store-init=1" fbrun "data-persist=2 image" "args.txt with data-persist=0" <<< "$G2R"
FBARGS="$STA" fbrun "with y700-ufs-store-init=1" "args.txt without init" <<< "$G2R"
NAME=w1t3 ARGS="${STA/piano-reset-after=900/piano-reset-after=1200}"
HALT="piano-psci-halt: PE_halt_restart(0) at 329835 ms: PSCI SYSTEM_OFF (0x84000008) through smc, the restart reason as it is"
END3=$(grep -v "quiesced (timed\|s reached, PSCI" <<< "$GOOD3")
run PASS "W3: power-off from the Apple menu, quiesced at the halt" < <(printf '%s\n%s\nCPU halted\n%s\n' "$END3" "$S quiesced (shutdown: power-off): flush ok, window closed (writes 812, syncs 40, frozen refusals 0)" "$HALT")
run PASS "W3: restart after a CDC reset's quiesce" < <(printf '%s\n%s\n%s\nMACH Reboot\n%s\n' "$END3" "$S quiesced (CDC reset): flush ok, window closed (writes 812, syncs 40, frozen refusals 1)" "$S quiesced (shutdown: restart, earlier: CDC reset): flush ok, window closed (writes 812, syncs 40, frozen refusals 1)" "${HALT/(0)/(1)}")
run PASS "W3: power-off after the timed quiesce" < <(printf '%s\n%s\n%s\nCPU halted\n%s\n' "$END3" "$S quiesced (timed reset in 60 s): flush ok, window closed (writes 812, syncs 40, frozen refusals 0)" "$S quiesced (shutdown: power-off, earlier: timed reset in 60 s): flush ok, window closed (writes 812, syncs 40, frozen refusals 0)" "$HALT")
run "not quiesced" "W3: power-off without the store's quiesce (12-15 T2)" < <(printf '%s\nCPU halted\n%s\n' "$END3" "$HALT")
run "not quiesced" "W3: the quiesce line after the halt" < <(printf '%s\n%s\n%s\n' "$END3" "$HALT" "$S quiesced (shutdown: power-off): flush ok, window closed (writes 812, syncs 40, frozen refusals 0)")
run "not quiesced" "W3: the shutdown flush failed" < <(printf '%s\n%s\n%s\n' "$END3" "$S quiesced (shutdown: power-off): flush FAILED, window closed (writes 812, syncs 40, frozen refusals 0)" "$HALT")
run "failed command" "W3: the shutdown quiesce gave up" < <(printf '%s\n%s\n%s\n' "$END3" "$S quiesce INCOMPLETE (shutdown: power-off): not finished in 15000 ms: unclean reset" "$HALT")
run "neither with the timed reset nor" "W3: no reset and no power-off at the end" <<< "$END3"
run "not quiesced" "W3: a power-off quiesce before a restart (Codex W3 P1)" < <(printf '%s\n%s\n%s\n' "$END3" "$S quiesced (shutdown: power-off): flush ok, window closed (writes 812, syncs 40, frozen refusals 0)" "${HALT/(0)/(1)}")
NAME=w1t3 FBARGS="$ARGS" USBLOG="PianoWifi: ssid=home psk=secret" fbrun "a profile line" "a profile line in the USB console, judged as plain w1t3 (Codex W3 P1)" <<< "$GOOD3"
FS3=$(sed 's/on the CDC reset (y700-ufs-quiesce)/on the CDC reset (y700-ufs-quiesce), and at every power-off and restart (halt\/restart action)/; /quiesced (timed/i\
Y700UfsStore: quiesce (timed reset in 60 s): file systems synced: 2 of 2 writable APFS mounts (fsync, F_FULLFSYNC 2)' <<< "$GOOD3")
run PASS "W3: the timed quiesce with the file-system sync" <<< "$FS3"
run "APFS saw I/O errors" "W3: APFS errors after a W3 quiesce (12-15 T3's 394 lines)" < <(sed '$i\
tx_flush:1194: disk4 xid 1408 sync/barrier failed: 5' <<< "$FS3")
run "APFS saw I/O errors" "W3: APFS errors after a W3 quiesce whose file-system sync timed out (Codex W3 P1)" < <(sed 's/file systems synced: 2 of 2 writable APFS mounts (fsync, F_FULLFSYNC 2)/file systems: sync not finished in 19333 ms; flushing what is there/; $i\
disk4: I/O error' <<< "$FS3")
run PASS "W2's images: APFS errors after the old quiesce are not judged here" < <(sed '$i\
tx_flush:1194: disk4 xid 1408 sync/barrier failed: 5' <<< "$GOOD3")
NAME=w1t3-daily DA="$ARGS y700-data-required=1 y700-wifi=8 y700-wifi-net=2" W8=$(sed '2i\
Y700Wifi: stage 8 on SM8750 (made up)' <<< "$GOOD3")
fbrun "needs the image's boot line" "daily without args.txt" <<< "$W8"
FBARGS="$DA" fbrun PASS "daily with args.txt" <<< "$W8"
FBARGS="$DA" USBLOG="PianoWifi: ssid=home psk=secret" fbrun "a profile line" "daily: a profile line in the USB console is refused before printing" <<< "$W8"
OWNER=

# K4's ufsread: the tablet's ordering of 2026-12-13 (SystemOS's APFS container took disk1, OS became disk2), each window read by its name
U="Y700RoBlock: UFS LUN0: read-only"; R="NXSB yes, read"
NAME=ufsread ARGS="-v $BASE y700-ufs=2 y700-ufs-wake=1 y700-ufs-publish=macos_root init-rdisk-mib=SystemOS:256,OS:1024 piano-reset-after=300 rd=md0" GOOD="$K1
Y700Ufs: probe start (read-only)
Y700Ufs: read done: partition table logged
Y700Ufs: GPT check against the backup: label-id 74CB5D8F-E2DC-C4F9-3A97-F32FE53ADFAA (want 74CB5D8F-E2DC-C4F9-3A97-F32FE53ADFAA), 18 partitions (want 18): the same
$U SystemOS, bytes 14502854656+17179869184 in 512-byte blocks, registered, IOMedia disk0
$U OS, bytes 9437184+14493417472 in 512-byte blocks, registered, IOMedia disk2
Y700 init: speed SystemOS /dev/rdisk0: size 17179869184 bytes, $R 268435456 bytes in 414 ms, 648.4 MB/s
Y700 init: speed OS /dev/rdisk2: size 14493417472 bytes, $R 1073741824 bytes in 1509 ms, 711.5 MB/s
Y700 init: speed: machdep.y700_roblock is 'SystemOS disk0 OS disk2'
Y700 init: ALL STEPS DONE
piano-reset-after: 300 s reached, PSCI SYSTEM_RESET"
run PASS "good" <<< "$GOOD"; DECAY=decay run PASS "good, through the decay" <<< "$GOOD"; without "probe start" "did not start"; without "read done" "did not finish"
without "GPT check" "not the K6 table"; without "read-only OS," "OS window was not published"; without "read-only SystemOS," "SystemOS window was not published"
without "speed OS " "OS window (disk2) was not read"; without "speed SystemOS " "SystemOS window (disk0) was not read"; without "ALL STEPS" "did not finish after"
run "OS window (disk2) was not read" "OS read on the disk of SystemOS's container (the old index)" < <(sed 's|speed OS /dev/rdisk2|speed OS /dev/rdisk1|' <<< "$GOOD")
run "OS window (disk2) was not read" "OS without NXSB" < <(sed 's|14493417472 bytes, NXSB yes|14493417472 bytes, NXSB no|' <<< "$GOOD")
run "SystemOS window (disk0) was not read" "SystemOS read short" < <(sed 's|268435456 bytes in|1048576 bytes in|' <<< "$GOOD")
run "OS window (disk2) was not read" "OS too fast to time" < <(sed 's|in 1509 ms, 711.5 MB/s|in 0 ms, too fast to time|' <<< "$GOOD")
run "OS window (disk2) was not read" "OS at 0.0 MB/s" < <(sed 's|711.5 MB/s|0.0 MB/s|' <<< "$GOOD")
with "panic(cpu 0 caller 0x0): made up" "panicked"; without "SYSTEM_RESET" "timed reset"
# the CPU clock estimate (y700-cpu-mhz=1): its first round must measure every core that ran, cpu 0 among them
C="Y700CpuClock: cpu"; A="1000000 adds in"; CLK="Y700CpuClock: round 1 at 3 s: 3 of 8 cores run; 1000000 dependent adds on each, the fastest of 5 runs, timer tick 52.0 ns
$C 0 (cluster 0, MPIDR 0x0): $A 900000 ns, about 1111 MHz
$C 1 (cluster 0, MPIDR 0x100): $A 900000 ns, about 1111 MHz
$C 6 (cluster 1, MPIDR 0x10000): $A 500000 ns, about 2000 MHz
$C 7 (cluster 1, MPIDR 0x10100): not running (its time accounting stands still)"
G0=$GOOD; GOOD=$(sed "/ALL STEPS DONE/i\\
$(sed 's/$/\\/' <<< "$CLK" | sed '$ s/\\$//')" <<< "$G0"); ARGS="$ARGS y700-cpu-mhz=1"
run PASS "with the CPU clock" <<< "$GOOD"; without "Y700CpuClock: round" "CPU clock was not measured"; run "cpu 0 was not measured" "cpu 0 not among them" < <(sed 's/3 of 8 cores run/2 of 8 cores run/; s/cpu 0 (cluster 0, MPIDR 0x0): .*/cpu 0 (cluster 0, MPIDR 0x0): not running (its time accounting stands still)/' <<< "$GOOD")
run "measured 2 of the 3" "a core not reached" < <(sed 's/cpu 6 (cluster 1, MPIDR 0x10000): .*/cpu 6 (cluster 1, MPIDR 0x10000): not reached within 2 s (its worker stays bound to it)/' <<< "$GOOD")
run "measured 2 of the 3" "zero MHz" < <(sed 's/500000 ns, about 2000 MHz/500000 ns, about 0 MHz/' <<< "$GOOD")
run PASS "a later round may differ" < <(sed "/ALL STEPS DONE/i\\
Y700CpuClock: round 2 at 303 s: 1 of 8 cores run; x\\
$C 0 (cluster 0, MPIDR 0x0): not reached within 2 s (its worker stays bound to it)" <<< "$GOOD")
run "measured 2 of the 3" "round 2's line lost, its cores not counted for round 1" < <(sed 's/cpu 6 (cluster 1, MPIDR 0x10000): .*/cpu 6 (cluster 1, MPIDR 0x10000): not reached within 2 s (its worker stays bound to it)/' <<< "$GOOD" | sed "/ALL STEPS DONE/i\\
----- latest part of the log -----\\
$C 6 (cluster 1, MPIDR 0x10000): $A 500000 ns, about 2000 MHz")
run "measured 2 of the 3" "one core twice is one core" < <(sed 's/cpu 6 (cluster 1, MPIDR 0x10000): .*/cpu 1 (cluster 0, MPIDR 0x100): 1000000 adds in 900000 ns, about 1111 MHz/' <<< "$GOOD")
GOOD=$G0; ARGS=${ARGS% y700-cpu-mhz=1}

NAME=desk ARGS="$BASE y700-ufs=2 y700-ufs-wake=1 y700-ufs-publish=macos_root y700-usb-console=1 piano-reset-after=1800" OWNER=yes GOOD="$K1
$U SystemOS, bytes 14502854656+17179869184 in 512-byte blocks, registered, IOMedia disk0
$U OS, bytes 9437184+14493417472 in 512-byte blocks, registered, IOMedia disk2
Got boot device = IOService:/AppleARMPE/arm-io/Y700RoBlock/IOBlockStorageDriver/Y700 read-only OS Media/IOApplePartitionScheme
apfs: mount-complete volume Macintosh HD, requested by: kernel_task (pid 0)
apfs: mount-complete volume SystemOS, requested by: init (pid 1)
NativeRamBlock: Data is volatile this boot (data-persist=0)
apfs: mount-complete volume Data, requested by: kernel_task (pid 0)
exec: pid 1 launchd
exec: pid 150 WindowServer
piano-reset-after: 1800 s reached, PSCI SYSTEM_RESET"
run PASS "good" <<< "$GOOD"; DECAY=decay run PASS "good, through the decay" <<< "$GOOD"; without "read-only OS," "OS window was not published"
without "Got boot device" "root was not taken"; without "volume Macintosh HD" "root volume was not mounted"; without "volume SystemOS" "SystemOS volume"
without "volume Data" "Data volume (the seed)"; without "NativeRamBlock" "seed in RAM"; without "pid 1 launchd" "launchd"; without "WindowServer" "WindowServer"
run "root volume was not mounted" "only Macintosh HD - Data" < <(sed 's/volume Macintosh HD,/volume Macintosh HD - Data,/' <<< "$GOOD")
run "WindowServer did not start" "WindowServerX" < <(sed 's/pid 150 WindowServer/pid 150 WindowServerX/' <<< "$GOOD")
with "panic(cpu 0 caller 0x0): made up" "panicked"; without "SYSTEM_RESET" "timed reset"
OWNER=no run "the answer about the screen was 'no'" "the owner saw no desktop" <<< "$GOOD"; OWNER=

NAME=gpu ARGS="$BASE y700-gpu-stage=3 sheng-smp=1" GOOD="$K1
Y700A830: y700-gpu-stage=3 on SM8750 (MIDR 0x514f0014), /chosen/y700-gpu matches: bring-up thread started
Y700A830: S0 inputs PASS
Y700A830: S1 power PASS
Y700A830: stage 2 PASS
Y700A830: t g2.1 SCM c 42002801 22 9 0
Y700A830: S2 secure CX PASS
Y700A830: S3 SMMU PASS
Y700A830: S4 firmware PASS
Y700A830: stage 3 PASS
piano-reset-after: 60 s reached, PSCI SYSTEM_RESET"
run PASS "good" <<< "$GOOD"; DECAY=decay run PASS "good, through the decay" <<< "$GOOD"; without "bring-up thread" "did not start"
without "stage 2 PASS" "stage 2 did not report PASS"; without "stage 3 PASS" "stage 3 did not report PASS"
with "Y700A830: stage 3 FAIL (at S3 SMMU); nothing after it runs" "a stage failed"; with "panic(cpu 0 caller 0x0): made up" "panicked"; without "SYSTEM_RESET" "timed reset"
run "did not start" "another stage number" < <(sed 's/y700-gpu-stage=3 on/y700-gpu-stage=9 on/' <<< "$GOOD")

NAME=hang ARGS="-v $BASE reset-test=hang" GOOD="$K1
reset-test: every CPU stops now"
h() { start "$ARGS"; echo "loader page 0x0 0x1  seconds alive after the kernel stopped (reset-test=hang) $1" >> "$W/d/log2.txt"; klog <<< "$GOOD"; t hang "$2" "$1 s"; }
h 31 PASS; h 90 "the watchdog did not work"; h 5 "neither the watchdog"; GOOD=$K1; h 31 "did not reach the test"
NAME=panic GOOD="$K1
reset-test: a deliberate panic
MACH Reboot"; run PASS "good" <<< "$GOOD"; without "deliberate" "no deliberate panic"; without "MACH" "no deliberate panic"
NAME=cores3 GOOD="$K1
smp: CPU 1 (MPIDR 0x100): arrived after 1 ms
Y700 init: children ran on CPUs 0 1 6, 3 in all
Y700 init: ALL STEPS DONE
piano-reset-after: 60 s reached, PSCI SYSTEM_RESET"; run PASS "good" <<< "$GOOD"; without "children" "not all of the cores"; without "ALL STEPS" "did not finish"; without "SYSTEM_RESET" "timed reset did not end it"
with "Y700 init: a step: FAILED, errno 2" "a step failed"; with "smp: CPU 6 is STUCK after 5000 ms" "got stuck"; with "panic(cpu 0 caller 0x0): made up" "panicked"; NAME=disk run "not all of the cores" "the log of three cores" <<< "$GOOD"
start "$ARGS"; t disk "could not be decoded" "no retained.bin"
# C1: cores8 with K4's clocks (y700-cpu-mhz=20) and the CPU level (y700-cpu-perf=2, boost from 60 s for 120 s)
P="Y700CpuPerf:"; C="Y700CpuClock: cpu"; A="1000000 adds in"
rnd() { echo "Y700CpuClock: round $1 at $2 s: 8 of 8 cores run; 1000000 dependent adds on each, the fastest of 5 runs, timer tick 52.0 ns"
  for c in 0 1 2 3 4 5; do echo "$C $c (cluster 0, MPIDR 0x${c}00): $A 500000 ns, about $3 MHz" | sed 's/0x000/0x0/'; done
  echo "$C 6 (cluster 1, MPIDR 0x10000): $A 500000 ns, about $4 MHz"; echo "$C 7 (cluster 1, MPIDR 0x10100): $A 500000 ns, about $4 MHz"; }
NAME=cores8 ARGS="$BASE sheng-smp=1 smp-mask=0xff y700-cpu-mhz=20 y700-cpu-perf=2 y700-cpu-perf-at=60 y700-cpu-perf-secs=120 piano-reset-after=240" GOOD="$K1
smp: CPU 1 (MPIDR 0x100): arrived after 1 ms
$P y700-cpu-perf=2 on SM8750 (MIDR 0x511f0010), /chosen/y700-cpuperf matches; at 60 s, time limit 120 s, hot 90 C, asked 0/0 MHz
$P [2100 ms] TSENS: cpu0-5 41.2 C (s3, 14 valid), cpu6-7 40.1 C (s2, 6 valid)
$P SCMI performance protocol 4.0, 2 domains
$P domain 0 \"NCC0\" (cpu0-5): 16 levels (MHz): 384 556 748 960 1152 1324 1555 1785 1996 2227 2400 2592 2803 2995 3302 3532; sustained 3532 MHz (level 15); level indexing; LEVEL_SET allowed; rate limit 1000 us
$P domain 0: left by the boot stages at 1996 MHz (level 8 of 16)
$P domain 1: left by the boot stages at 1017 MHz (level 0 of 16)
$P domain 0: boost level 2995 MHz (level 13; ceiling 3000 MHz, asked 3000 MHz); LEVEL_SET admitted for levels 8..13 only
$P domain 1: boost level 3283 MHz (level 10; ceiling 3500 MHz, asked 3500 MHz); LEVEL_SET admitted for levels 0..10 only
Y700 init: children ran on CPUs 0 1 2 3 4 5 6 7, 8 in all
Y700 init: ALL STEPS DONE
$(rnd 1 20 1996 1017)
$P [60000 ms] domain 0: boost: LEVEL_SET 2995 MHz accepted; LEVEL_GET 2995 MHz (success) confirmed after 120 ms, 3 reads
$P [60001 ms] domain 1: boost: LEVEL_SET 3283 MHz accepted; LEVEL_GET 3283 MHz (success) confirmed after 120 ms, 3 reads
$P [60002 ms] boost on; guard: step down from 85 C, end at 90 C or after 10 polls without a reading
$P [70000 ms] boost: cpu0-5 61.0 C (s3, 14 valid), cpu6-7 66.3 C (s2, 6 valid)
$(rnd 4 80 2994 3282)
$P [180000 ms] domain 0: boost over: LEVEL_SET 1996 MHz accepted; LEVEL_GET 1996 MHz (success) confirmed after 120 ms, 3 reads
$P [180001 ms] domain 1: boost over: LEVEL_SET 1017 MHz accepted; LEVEL_GET 1017 MHz (success) confirmed after 120 ms, 3 reads
$P [180002 ms] boost over (the time limit), every domain at its boot level
$(rnd 10 200 1995 1016)
piano-reset-after: 240 s reached, PSCI SYSTEM_RESET"
run PASS "with y700-cpu-mhz and y700-cpu-perf=2" <<< "$GOOD"; grep -q "^cluster 1 before=1017 during=3282 after=1016$" <<< "$o" || { echo "FAIL cores8: the clock table"; echo "$o" | grep cluster; bad=1; }
without "y700-cpu-perf=2 on SM8750" "did not start on the hardware"; without "SCMI performance protocol" "did not answer SCMI"
without "domain 1: left by" "domain 1's levels"; without "boost on;" "the boost did not start"; without "LEVEL_SET [0-9]* MHz accepted; LEVEL_GET [0-9]* MHz \(success\) confirmed" "no boost level was accepted"
without "boost over \(the time limit\)" "had a time limit but did not end"; with "$P refused: 1 by the gate, 0 channel stores" "refused one of its own"
with "$P [180003 ms] domain 1: boost over: LEVEL_SET 1017 MHz denied; LEVEL_GET 0 MHz (denied)" PASS
run "not every domain is back" "a domain not restored yet" < <(sed 's/boost over (the time limit), every domain at its boot level/boost over (the time limit); a domain could NOT be restored yet/' <<< "$GOOD")
run PASS "restored on a later try" < <(sed 's/boost over (the time limit), every domain at its boot level/boost over (the time limit); a domain could NOT be restored yet\
Y700CpuPerf: [180100 ms] every domain at its boot level now/' <<< "$GOOD")
with "$P [182000 ms] a domain could NOT be restored to its boot level (20 more tries failed)" "a domain was not restored"
run "did not rise by 10 %" "the level accepted, the clock unchanged" < <(sed 's/about 3282 MHz/about 1100 MHz/' <<< "$GOOD")
run "not confirmed by LEVEL_GET" "domain 1 set but read back lower" < <(sed 's/domain 1: boost: LEVEL_SET 3283 MHz accepted; LEVEL_GET 3283 MHz (success) confirmed after 120 ms, 3 reads/domain 1: boost: LEVEL_SET 3283 MHz accepted; LEVEL_GET 1017 MHz (success) NOT CONFIRMED after 300 ms, 7 reads/' <<< "$GOOD")
run PASS "ramp: the first level by y700-cpu-perf-ramp, then step-ups" < <(sed 's/domain 0: boost: LEVEL_SET 2995 MHz accepted; LEVEL_GET 2995 MHz (success)/domain 0: boost (ramp): LEVEL_SET 2227 MHz accepted; LEVEL_GET 2227 MHz (success)/; s/domain 1: boost: LEVEL_SET 3283 MHz accepted; LEVEL_GET 3283 MHz (success)/domain 1: boost (ramp): LEVEL_SET 1209 MHz accepted; LEVEL_GET 1209 MHz (success)/' <<< "$GOOD")
run "did not come back near its boot clock" "the clock stays high after the boost" < <(sed 's/about 1016 MHz/about 3000 MHz/' <<< "$GOOD")
run "not measured both before and during" "no round during the boost" < <(grep -v "at 80 s\|about 3282 MHz\|about 2994 MHz" <<< "$GOOD")
G8=$GOOD; ARGS=${ARGS/ y700-cpu-perf=2/}; run PASS "y700-cpu-perf not asked: its lines are not needed" < <(grep -v "^$P" <<< "$G8"); GOOD=$G8
[ ! -e "$W/called" ] || { echo "FAIL: it tried to contact a machine: $(cat "$W/called")"; bad=1; }

# WF: wifi4l (and wifi4l-r, judged as wifi4l): the ladder to the scan with the holder kexts, no lock word held too long
NAME=wifi4l-r ARGS="$BASE y700-wifi=6 y700-usb-console=1 piano-reset-after=120 rd=md0" GOOD="$K1
Y700Wifi: stage 6 (the ladder: firmware, QMI, copy engines and a passive scan)
PianoWifi: Y700-WF: the ladder's thread started (stage 6)
PianoWifi: SMMU stream 0x1401: groups 96 banks 88 pages 4096; free slot 9 (smr 00000000 s2cr 00020000 sctlr 00000000 cbar 00000000 cba2r 00000000) -> bypass bank 82
Y700Wifi: firmware amss20.bin: 6959168 bytes, sha256 matches its pin
PianoWifi: level 6: the scan is done; the ladder ends here
Y700Wifi: LADDER reached stage 6 of 6 (step 613)
piano-reset-after: 120 s reached, PSCI SYSTEM_RESET"
run PASS "good" <<< "$GOOD"; without "LADDER" "no LADDER line"; without "stage 6 \(" "did not start the ladder"
run "LADDER stopped at stage 4" "a stop" < <(sed 's/LADDER reached stage 6 of 6 (step 613)/LADDER stopped at stage 4: step 431 failed/' <<< "$GOOD")
with "PianoWifi: SMMU stream 0x1401: the apps-SMMU word stayed held by 0x55534230: not touched" "held too long"
with "Y700Touch: GCC vote word held by 0x41383330 for 50 ms: 0x52008 not written" "held too long"
with "PianoWifi: Y700-WF: stage 6 waits for the firmware upload (no holder kexts in this collection; no time-out)" "waited for an upload"
with "panic(cpu 0 caller 0x0): made up" "panicked"; without "piano-reset-after: 120 s reached" "timed reset"
# WF desk-wifi-scan: the desktop, WM's upload (six members), the ladder to the scan, PianoWifi80211 with a list, the owner's yes about the menu
D6="Got boot device = IOService:/x/Y700 read-only OS Media/AppleAPFSContainerScheme
apfs_log_op_with_proc: disk3s1 mount-complete volume Data, requested by: launchd (pid 1)
exec: pid 1 launchd
exec: pid 91 WindowServer"
UP="PianoWifi: accepted board firmware; hardware worker started"
for f in "amss20.bin: 6959168" "phy_ucode20.elf: 290816" "aux_ucode20.elf: 61440" "bdwlan.elf: 125420" "regdb.bin: 24278" "qdss_trace_config_v2.cfg: 6237"; do
  UP="Y700Wifi: firmware ${f} bytes uploaded, sha256 matches its pin
$UP"; done
NAME=desk-wifi-scan ARGS="$BASE y700-ufs=2 y700-usb-console=1 y700-gpu-stage=9 y700-wifi=6 y700-wifi-net=2 piano-reset-after=420" OWNER=yes GOOD="$K1
Y700Wifi: stage 6 (the ladder: firmware, QMI, copy engines and a passive scan)
PianoWifi: Y700-WF: stage 6 waits for the firmware upload (no holder kexts in this collection; no time-out)
$D6
$UP
PianoWifi: level 6: the scan is done; level 7 is not asked for
PianoWifi: level 6: the resource PianoWifiLink is published: PianoWifiEthernet's interface may come up
Y700Wifi: LADDER reached stage 6 of 6 (step 613)
PianoWifi80211: started (piano-wifi-apple80211=1): 23 network(s) in PianoWifi's scan list; waiting for the BSD interface
PianoWifi80211: en2: the controller is registered (class chain PianoWifi80211 < IO80211Controller < PianoWifiEthernet): airportd's IOKit match may fire
piano-reset-after: 420 s reached, PSCI SYSTEM_RESET"
run PASS "good" <<< "$GOOD"; without "waits for the firmware upload" "did not wait for the upload"; without "regdb.bin" "not all six"
without "hardware worker started" "did not start the ladder"; without "LADDER" "no LADDER line"; without "PianoWifiLink is published" "PianoWifiLink"
without "PianoWifi80211: started" "PianoWifi80211"; without "WindowServer" "WindowServer"; without "volume Data" "Data volume"
run "PianoWifi80211" "an empty scan list" < <(sed 's/: 23 network(s)/: 0 network(s)/' <<< "$GOOD")
run "LADDER stopped" "a stop at level 5" < <(sed 's/LADDER reached stage 6 of 6 (step 613)/LADDER stopped at stage 5: step 520 failed/' <<< "$GOOD")
with "Y700Wifi: firmware upload refused: the holder kexts serve the firmware" "upload was refused"
with "Y700Wifi: firmware bdwlan.elf: 125420 bytes uploaded, sha256 DIFFERS from its pin" "upload was refused"
with "SMMU: the apps-SMMU word stayed held by 0x57494630 for 2.5 s; SID 0x40 not touched, refusing DMA" "held too long"
with "panic(cpu 0 caller 0x0): made up" "panicked"; without "piano-reset-after: 420 s reached" "timed reset"
OWNER=no run "the answer about the screen was 'no'" "the menu showed nothing" <<< "$GOOD"
ARGS="${ARGS/y700-wifi=6/y700-wifi=5}" run "not a y700-wifi=6" "y700-wifi=5 on the line" <<< "$GOOD"
NAME=desk-wifi-scan-2 run PASS "a free suffix (desk-wifi-scan-2), not K4's desk judge" <<< "$GOOD"
# WM3: the menu needs PianoWifi80211's BSD interface and its registration (desk-wifi-join 2026-12-14: given up after 180 s, Wi-Fi off)
without "the controller is registered" "never registered"
ARGS="${ARGS/y700-wifi-net=2/y700-wifi-net=1}" run "not a y700-wifi-net=2" "the scan judge with mode 1" <<< "$GOOD"
with "PianoWifi80211: no BSD interface after 180 s: the apple80211 requests are not answered" "gave up waiting"
# WF desk-wifi-join: as the scan to level 6, then association status 0 and the authorized port, nothing of the profile in the log, the owner's address check
NAME=desk-wifi-join ARGS="$BASE y700-ufs=2 y700-usb-console=1 y700-gpu-stage=9 y700-wifi=8 y700-wifi-net=2 y700-wifi-en0=0 piano-reset-after=900" OWNER=yes GOOD="$K1
Y700Wifi: stage 8 (the ladder, the join and the data path (en0))
PianoWifi: Y700-WF: stage 8 waits for the firmware upload (no holder kexts in this collection; no time-out)
$D6
$UP
PianoWifi: level 6: the scan is done; level 7 joins on its virtual device (docs/drivers/wifi.md section 13.3)
PianoWifi: level 6: the resource PianoWifiLink is published: PianoWifiEthernet's interface may come up
PianoWifi80211: started (piano-wifi-apple80211=1): 23 network(s) in PianoWifi's scan list; waiting for the BSD interface
PianoWifi80211: en2: the controller is registered (class chain PianoWifi80211 < IO80211Controller < PianoWifiEthernet): airportd's IOKit match may fire
PianoWifi: PianoWifiMenuJoinProfile: menu join profile set (generation 1): a network name of 4 byte(s), WPA2-PSK with a passphrase, the access point given (none of it is logged)
PianoWifi: level 7: the authentication answer: status 0 (success) after 12 ms
PianoWifi: level 7: the association answer: status 0 (success), AID 3, after 9 ms
PianoWifi: level 8: the 802.1X client authorized the port: the peer is authorized
PianoWifi80211: en2: PianoWifiAssociateWaitV1 generation 1: authorized after 1460 ms
Y700WIFI DHCP: en2 has 192.0.2.144 from a DHCP server
piano-reset-after: 900 s reached, PSCI SYSTEM_RESET"
run PASS "good" <<< "$GOOD"; without "association answer" "no association"; without "authorized the port" "not authorized"
# WF8: mode 2's success is the menu's join (airportd's ASSOCIATE at level 7), its outcome authorized, and a DHCP address
without "PianoWifiMenuJoinProfile" "no join from the Wi-Fi menu"; without "PianoWifiAssociateWaitV1" "did not end authorized"
without "Y700WIFI DHCP" "no DHCP address"
run "did not end authorized" "the menu's join timed out" < <(sed 's/generation 1: authorized after 1460 ms/generation 1: associated, not yet authorized after 20000 ms/' <<< "$GOOD")
run "no DHCP address" "a self-assigned address only" < <(sed 's/^Y700WIFI DHCP: en2 has 192.0.2.144 from a DHCP server/Y700WIFI DHCP: no address on en2 after 600 s (the port authorized? see the piano-wifi-supplicant lines)/' <<< "$GOOD")
# Codex WF8 round 1 P1: the evidence of one join: the generation, the interface, the order
run "was not one the menu set" "authorized generation 2, the menu set generation 1" < <(sed 's/generation 1: authorized after/generation 2: authorized after/' <<< "$GOOD")
run "did not end authorized on the Wi-Fi interface" "authorized on another interface" < <(sed 's/^PianoWifi80211: en2: PianoWifiAssociateWaitV1/PianoWifi80211: en9: PianoWifiAssociateWaitV1/' <<< "$GOOD")
run "no DHCP address on en2" "a DHCP address on another interface" < <(sed 's/^Y700WIFI DHCP: en2 has/Y700WIFI DHCP: en9 has/' <<< "$GOOD")
run "no DHCP address on en2" "the DHCP line before the authorized join" < <(grep -v "^Y700WIFI DHCP" <<< "$GOOD" | sed '/the controller is registered/a\
Y700WIFI DHCP: en2 has 192.0.2.144 from a DHCP server')
without "waits for the firmware upload" "did not wait"; without "scan is done" "did not finish its scan"; without "WindowServer" "WindowServer"
run "no association" "a refused association" < <(sed 's/association answer: status 0 (success), AID 3/association answer: status 17 (AP full), AID 0/' <<< "$GOOD")
run "not authorized" "the handshake failed" < <(sed 's/the peer is authorized/the command failed/' <<< "$GOOD")
with "piano-wifi-supplicant: profile ssid=HomeNet" "profile line"; with "psk=00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff" "profile line"
with "Y700Touch: GCC vote word held by 0x57494649 for 50 ms: 0x52008 not written" "held too long"
with "panic(cpu 0 caller 0x0): made up" "panicked"; without "piano-reset-after: 900 s reached" "timed reset"
OWNER=no run "the answer about the screen was 'no'" "no address over SSH" <<< "$GOOD"
without "the controller is registered" "never registered"
# WM3 desk-wifi-join-m1: mode 1 (y700-wifi-net=1), the owner's profile from the seed, PianoWifiEthernet only, no menu checks
NAME=desk-wifi-join-m1 ARGS="${ARGS/y700-wifi-net=2/y700-wifi-net=1}"; G1=$(grep -v "^PianoWifi80211: \|^piano-reset-after: \|PianoWifiMenuJoinProfile\|^Y700WIFI DHCP" <<< "$GOOD")
GOOD="$G1
Y700WIFI profile: installed for Y700Wifi and the supplicant
PianoWifiEthernet: the interface is published (MAC 00:03:7f:..:8e, built in, not primary, link down until the station's port is authorized)
piano-reset-after: 900 s reached, PSCI SYSTEM_RESET"
run PASS "mode 1: the profile installed, PianoWifiEthernet, no PianoWifi80211 needed" <<< "$GOOD"
NAME=desk-wifi-join-m2h ARGS="${ARGS/y700-wifi-net=1/y700-wifi-net=2}" run "never registered" "WF8: mode 2 without the menu's lines (mode 1's log)" <<< "$GOOD"   # m2h is mode 2
without "Y700WIFI profile: installed" "did not install the owner's profile"; without "PianoWifiEthernet: the interface is published" "did not publish its interface"
without "association answer" "no association"; without "authorized the port" "not authorized"
with "piano-wifi-supplicant: profile ssid=HomeNet" "profile line"; with "psk=00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff" "profile line"
with "Y700WIFI profile ssid=HomeNet" "profile line"
! grep -q "HomeNet\|PianoWifi\|Darwin" <<< "$o" || { echo "FAIL desk-wifi-join-m1: the judge printed log lines with a profile line in the log"; bad=1; }
ARGS="${ARGS/y700-wifi-net=1/y700-wifi-net=3}" run "not a y700-wifi-net=1 or =2" "y700-wifi-net=3" <<< "$GOOD"
OWNER=
# RC1 (docs/status/rc1.md): rc1 and rc1-safe: every part reported, then what failed and what nobody tried. The USB console's text (U) is the main log;
# the retained log (GOOD's first and last lines) has the ending. rc WANT TITLE: U on stdin; ANS: owner.txt, WEB: owner-web.txt.
G="Y700A830:   MEM pool 0 used 0 imp 1100 coh 1 vm"; Dm="NativeGopDisplay: Y700Display:"; JP="PianoWifi: PianoWifiMenuJoinProfile: menu join profile set (generation"
L1="sheng-smp=1 data-persist=0 y700-gpu-stage=9 y700-wifi=8 y700-wifi-net=2"; ARGS="$L1 y700-dmt=6"; NAME=rc1
KL="$K1
Y700A830: stage 9 PASS
piano-reset-after: 900 s reached, PSCI SYSTEM_RESET"
join2="$JP 1): a network name of 4 byte(s), WPA2-PSK with a passphrase, the access point not given (none of it is logged)
PianoWifi: level 7: the PHY: HT (wanted HE: VHT is 5 GHz's), mode 5, 20 MHz (centre 2462 MHz), 2 stream(s), 16 HT rate(s) [+1 ms]
PianoWifi: level 7: the PHY link: 144 Mbit/s, MCS 15, 20 MHz, 2 stream(s), GI 400 ns [+1 ms]
PianoWifi: level 7: the association answer: status 0 (success), AID 2, after 7 ms [+2 ms]
PianoWifi80211: en2: association state authorized (channel 11, 20 MHz, phy 1, mcs 15, nss 2, rssi -25, rate 144; events emitted)
Y700WIFI DHCP: en2 has 192.0.2.3 from a DHCP server"
join3="$JP 2): a network name of 5 byte(s), WPA2-PSK with a passphrase, the access point not given (none of it is logged)
PianoWifi: level 7: WF11: the candidate's security: AKM 8 (SAE, WPA3-Personal), PMF required, group management cipher 6 [+1 ms]
PianoWifi: level 7: WF11: SAE: the access point's confirm verified: the PMK is ready, the association follows [+1 ms]
PianoWifi: level 7: the PHY: HE (wanted HE), mode 18, 80 MHz (centre 5210 MHz), 2 stream(s) [+1 ms]
PianoWifi: level 7: the PHY link: 1200 Mbit/s, MCS 11, 80 MHz, 2 stream(s), GI 800 ns [+1 ms]
PianoWifi80211: en2: association state authorized (channel 36, 80 MHz, phy 3, mcs 11, nss 2, rssi -40, rate 1200; events emitted)"
U="NativeRamBlock: Data is volatile this boot (state 0, data-persist=0): its changes stay in RAM and are gone at the next boot
NativeGopDisplay: display on
Y700A830: S10 DCVS PASS
Y700A830: stage 9 PASS
PianoWifi80211: en2: the controller is registered
$G 1 WindowServer:1+1 | paged 900/10496 MiB peak 950 pt 4000 KiB refused 0 grow 0
$join2
$join3
$Dm 10.0 s: frames 187 (+2 refresh, 3 other, 0 cut), copied 4375 MB (of 4375), copy ms p50/p95/max 8/9/11.1 (read 48 write 1), fps 18.7, busy 16%, bands 6: 187/5 serial
$Dm 12.0 s: frames 3 (+2 refresh, 0 other, 0 cut), copied 70 MB (of 70), copy ms p50/p95/max 41/42/43.0 (read 40 write 1), fps 0.2, busy 1%, bands 6: 1/4 serial
$G 2 WindowServer:1+1 | paged 1800/10496 MiB peak 2100 pt 9000 KiB refused 0 grow 0
NativeGopDisplay: display off
NativeGopDisplay: display on"
rc() { start "$ARGS"; cat > "$W/d/usb.txt"; [ -z "${ANS=yes}" ] || echo "$ANS" > "$W/d/owner.txt"; [ -z "${WEB=yes}" ] || echo "$WEB" > "$W/d/owner-web.txt"; klog <<< "$KL"; t "$NAME" "$1" "$2"; }
rcno() { rc "$2" "without: $1" < <(grep -vE -- "$1" <<< "$U"); }
says() { grep -qF -- "$1" <<< "$o" || { echo "FAIL $NAME: the report has no '$1'"; echo "$o" | head -20; bad=1; }; }
rc PASS "everything tried and good" <<< "$U"
says "Wi-Fi join 1: WPA2, joined; PHY HT, 144 Mbit/s, MCS 15, 20 MHz, 2 stream(s), channel 11; DHCP address: yes"
says "Wi-Fi join 2: WPA3 (SAE), joined; PHY HE, 1200 Mbit/s, MCS 11, 80 MHz, 2 stream(s), channel 36; DHCP address: not logged"
says "GPU memory: paged; mapped 1800 MiB at the end, peak 2100 MiB, cap 10496 MiB; page tables 9000 KiB; refused 0 "
says "copy p50 8 ms, p95 9 ms, slowest 11 ms; fps 18.7 (median), 18.7 (best); copies by 6 threads 188, by one 9"
says "OK: UFS store: not touched"; says "OK: panic: none"; says "OK: lock and wake: the display went off and came back 1 time(s)"
! grep -q "10\.1\.2\.3\|byte(s)" <<< "$o" || { echo "FAIL rc1: an address or a name's length was printed"; bad=1; }
rc PASS "the WPA2 join's second try worked" < <(echo "$JP 9): x"; echo "PianoWifi: level 7: the association answer: status 17 (full)"; echo "$U")
KL=$(sed 's/piano-reset-after: 900/piano-reset-after:\x01900/' <<< "$KL") rc PASS "a decayed character in the reset's line" <<< "$U"
KL=$(grep -v SYSTEM_RESET <<< "$KL") rc "FAILED: end: neither" "no timed reset" <<< "$U"
KL=$(grep -v SYSTEM_RESET <<< "$KL") rc PASS "powered off from macOS" < <(echo "$U"; echo "piano-psci-halt: PE_halt_restart(0) -> PSCI SYSTEM_OFF")
KL="nothing" rc "FAILED: end: neither" "a freeze: no kernel log kept, the USB console judged" <<< "$U"; says "only the USB console is judged"; says "OK: Wi-Fi: the WPA3 network was joined by SAE"
KL="$KL
panic(cpu 1 caller 0xfffffff0): made up" rc "panic: the kernel panicked" "a panic" <<< "$U"
rc "NOT TRIED: Wi-Fi: no WPA3 network was tried" "only WPA2 joined" < <(grep -vF "$join3" <<< "$U")
rc "Wi-Fi: the WPA3 join failed" "a wrong WPA3 password" < <(sed 's/confirm verified: the PMK is ready, the association follows/confirm does NOT verify (a wrong password?)/; /channel 36/d' <<< "$U"); says "NOT joined: the access point's confirm does NOT verify"
rc "none by SAE" "the hidden network joined by PSK-SHA256" < <(sed 's/AKM 8 (SAE, WPA3-Personal)/AKM 6 (PSK-SHA256)/' <<< "$U")
rc "the WPA2 network was not joined" "WPA2 refused by the access point" < <(sed '/channel 11, 20/d; /status 0/s/status 0/status 17/' <<< "$U")
rcno "DHCP" "DHCP gave no address"; rcno "menu join profile|association state" "no network was picked in the menu"
rc "the controller never registered" "no controller" < <(grep -vE "menu join|association state|registered" <<< "$U")
rc "a join ran at the legacy rates" "legacy PHY" < <(sed 's/20 MHz, phy 1, mcs 15, nss 2, rssi -25, rate 144/20 MHz, phy 0, mcs 0, nss 1, rssi -25, rate 54/' <<< "$U")
# WF12: rc1's join 2: the first candidate (5 GHz, HE) answered status 30, the second one (2.4 GHz, HT20) was joined; its PHY lines never came
rc PASS "PHY and rate are the joined access point's" < <(sed 's/(channel 36, 80 MHz, phy 3, mcs 11, nss 2, rssi -40, rate 1200/(channel 1, 20 MHz, phy 1, mcs 15, nss 2, rssi -20, rate 144/' <<< "$U")
says "Wi-Fi join 2: WPA3 (SAE), joined; PHY HT, 144 Mbit/s, MCS 15, 20 MHz, 2 stream(s), channel 1;"
KL=$(grep -v "stage 9" <<< "$KL") rcno "stage 9 PASS" "GPU: the bring-up did not finish"
rc "never past 1024 MiB" "GPU memory not pushed" < <(sed 's/paged 1800\/10496 MiB peak 2100/paged 990\/10496 MiB peak 1000/' <<< "$U")
rc "refusals although the cap was far away" "refused far below the cap" < <(sed 's/refused 0 grow 0/refused 3 grow 0/' <<< "$U")
rc PASS "refused at the cap" < <(sed 's/peak 2100 pt 9000 KiB refused 0/peak 8960 pt 9000 KiB refused 3/' <<< "$U"); says "NOTE: GPU memory: refusals near the cap"
rc "page-table growth(s) failed" "table growth" < <(sed 's/grow 0/grow 1/' <<< "$U")
rc "it hung or was restarted" "a GPU recovery" < <(echo "$U"; echo "Y700A830: gpu recovery done (1 of 1 begun so far): the GPU restarted")
rc "it ran in pool mode" "rc1 in pool mode" < <(sed 's/| paged .*/| pool mode/' <<< "$U")
rcno "Y700Display" "display: no statistics line"
rc "nothing moved" "an idle desktop" < <(sed 's/fps 18.7/fps 1.7/' <<< "$U")
rc "mostly kept the copy on one thread" "the gate stayed shut" < <(sed 's/187\/5 serial/5\/187 serial/' <<< "$U")
rc "copy is not faster" "six threads as slow as one" < <(sed 's/max 8\/9\/11.1/max 40\/41\/44.1/' <<< "$U")
rcno "display off" "the display never went off"; rc "did not come back" "no wake" < <(sed '$d' <<< "$U")
rc "UFS store: the log shows" "a store line" < <(echo "$U"; echo "Y700UfsStore: open (data-persist=2): read-write")
rcno "Data is volatile" "the line that Data is on the RAM disk is missing"
ARGS="${ARGS/data-persist=0/data-persist=2}" rc "not rc1's" "another image" <<< "$U"
ANS=no rc "horizontal stripes were seen" "stripes" <<< "$U"; ANS="" rc "nobody answered" "no answer" <<< "$U"; WEB=no rc "no web page loaded" "WPA3 without traffic" <<< "$U"
rc "a profile line (ssid=, psk=)" "a profile line in usb.txt" < <(echo "$U"; echo "ssid=HomeNet"); ! grep -q HomeNet <<< "$o" || { echo "FAIL rc1: the profile line was printed"; bad=1; }
NAME=rc1-safe ARGS="$L1 y700-gpu-mem=pool"
US=$(sed 's/| paged .*/| pool mode/; s/MEM pool 0 used 0/MEM pool 1024 used 899/; s/ vm 2 / vm 1645 /; s/, bands 6: .*//; s/max 8\/9\/11.1/max 41\/42\/46.1/' <<< "$U")
rc PASS "the pool and one thread" <<< "$US"; says "GPU memory: pool of 1024 MiB, at most 899 MiB used; all GPU memory now 1645 MiB, peak 1645 MiB; refused 0"; says "one copy thread"
rc "1 allocation(s) refused" "a refused allocation" < <(echo "$US"; echo "Y700A830: gpu BoAlloc refused: n=1 slot=0 stage=mapped-descriptor-create bytes=50003968 status=0xe00002bd inner=not-exported")
unset ANS WEB
# WF12 (docs/status/wf12.md): daily2, daily2-wf11: rc1's report on the store image, w1t3-daily's store rule as one part (GOOD3, W2 T3's log), the
# questions (owner.txt, owner-stripes.txt, owner-web.txt). d2 WANT TITLE: U2 (the USB console) on stdin.
SL=$(sed '2i\
Y700Wifi: stage 8 on SM8750 (made up)\
Y700A830: stage 9 PASS' <<< "$GOOD3")
NAME=daily2 ARGS="$STA y700-data-required=1 y700-wifi=8 y700-wifi-net=2 y700-gpu-stage=9 y700-dmt=6"; ARGS="${ARGS/piano-reset-after=900/piano-reset-after=1200}"
W12="PianoWifi80211: en2: PianoWifiNamedScanV1 a scan for a name of 6 byte(s) the list did not name: the radio's scans -> 0 (ended, the list published) after 1840 ms; 96 network(s) in the list, the name in it"
LK="PianoWifi: level 8 while associated: WF12: since this association: 40 frame(s) to our address; DHCP sent 1 discover 1 request, got 1 offer 1 ack 0 nak (first sent at 400 ms, first ack at 530 ms); ARP asked 3, answered 2 [+1 ms]
PianoWifi: level 8 while associated: over the last 5000 ms: in 210000 kbit/s (90000 frames), out 41000 kbit/s (9000 frames, 9000 acked, 0 not); power save off (0 change(s)) [+1 ms]
PianoWifi: level 8 while associated: block-ack agreements (piano-wifi-rxba=1): this association 2 request(s), 2 accepted, 0 declined, 0 ended by the access point"
U2=$(grep -v "Data is volatile" <<< "$U"; echo "$W12"; echo "$LK")
d2() { start "$ARGS"; cat > "$W/d/usb.txt"; for f in owner owner-stripes owner-web; do v=$(tr a-z- A-Z_ <<< $f); [ -z "${!v-yes}" ] || echo "${!v-yes}" > "$W/d/$f.txt"; done; klog <<< "${KL2-$SL}"; t "$NAME" "$1" "$2"; }
unset OWNER OWNER_STRIPES OWNER_WEB
d2 PASS "everything tried and good" <<< "$U2"
says "image: daily2 (Wi-Fi with WF12; paged GPU memory, a copy by 6 threads; the Data store)"; says "OK: UFS store: resumed, written and flushed (Y700UfsStore: quiesced (timed reset in 60 s): flush ok"
says "OK: Wi-Fi: a hidden network answered its name (1 of 1 scans, the slowest 1840 ms)"
says "the link: best 5 s 210.0 Mbit/s in, 41.0 out; block-ack requests 2, accepted 2; 40 frames to us, DHCP 1 discover 1 request, 1 offer 1 ack"
says "DHCP address: yes, after 530 ms"; ! grep -q "10\.1\.2\.3\|byte(s)" <<< "$o" || { echo "FAIL daily2: an address or a name's length was printed"; bad=1; }
ARGS="$ARGS y700-wifi-phy=2" NAME=daily2-vht d2 PASS "the PHY capped" <<< "$U2"; says "image: daily2-vht (Wi-Fi with WF12; PHY capped: VHT at most;"
NAME=daily2-oss d2 PASS "the image of the published sources is judged as daily2" <<< "$U2"; says "image: daily2-oss (Wi-Fi with WF12;"
NAME=daily2-ht20 d2 "expected: y700-wifi-phy=4" "HT20 without its argument (Codex WF12)" <<< "$U2"; ARGS="$ARGS y700-gpu-mem=pool" d2 "expected: no y700-gpu-mem" "pool mode (Codex WF12)" <<< "$U2"
d2 "did not run to their end" "a scan that timed out, the name in the list all the same (Codex WF12)" < <(sed 's/scans -> 0 (ended, the list published)/scans -> 60 (no answer in time)/' <<< "$U2")
d2 "no hidden network was asked for" "nobody used Other Network" < <(grep -v NamedScan <<< "$U2")
d2 "no access point answered the hidden name" "the hidden network did not answer" < <(sed 's/the name in it/the name NOT in it/' <<< "$U2"; echo "PianoWifi: level 7: WF12: still nameless in the list: 3 on 5 GHz channels probed, 9 on 5 GHz channels we may not probe (radar), 20 on 2.4 GHz")
says "9 on radar channels we may not probe"
d2 "did not run to their end" "the radio did not answer in time" < <(sed 's/scans -> 0 (ended, the list published) after 1840 ms/scans -> 60 (no answer in time) after 7010 ms/; s/the name in it/the name NOT in it/' <<< "$U2")
d2 "asked for an address 6 times and got none (channel 36, HE)" "5 GHz without an address (rc1's join 1)" < <(grep -v "Y700WIFI DHCP" <<< "$U2" | sed 's/1 discover 1 request, got 1 offer 1 ack/6 discover 0 request, got 0 offer 0 ack/')
d2 PASS "status 30 waited out, left protected" < <(sed '/confirm verified/a\
PianoWifi: level 7: WF12: status 30: the access point still holds our last association: the request again in 1054 ms (it named 1024 ms) [+1 ms]' <<< "$U2"); says "NOTE: Wi-Fi: an access point still held our last association"; says "waited 1 time(s)"
NAME=daily2-wf11 d2 PASS "the fallback: no word about hidden networks" < <(grep -v "NamedScan\|WF12" <<< "$U2"); says "image: daily2-wf11 (Wi-Fi as in rc1, without WF12;"; ! grep -q hidden <<< "$o" || { echo "FAIL daily2-wf11: asks for WF12's scan"; bad=1; }
KL2=$(grep -v "quiesced" <<< "$SL") d2 "UFS store: the timed quiesce did not end with 'flush ok'" "no quiesce" <<< "$U2"
KL2=$(sed 's/state 2 (1 blank/state 4 (1 blank/' <<< "$SL") d2 "UFS store: NativeRamBlock did not resume" "the store not resumed" <<< "$U2"
KL2=$(grep -v "SYSTEM_RESET" <<< "$SL") d2 PASS "the reset's line only in the USB console (rc1)" < <(echo "$U2"; echo "piano-reset-after: 1200 s reached, PSCI SYSTEM_RESET")
KL2=$(grep -v "SYSTEM_RESET" <<< "$SL") d2 "UFS store: the run ended neither" "a freeze" <<< "$U2"; says "FAILED: end: neither"
KL2=nothing d2 "UFS store: " "no kernel log kept: the rest is judged all the same" <<< "$U2"; says "OK: Wi-Fi: the WPA3 network was joined by SAE"
ARGS="${ARGS/data-persist=2/data-persist=0}" d2 "not daily2's" "another image" <<< "$U2"; ARGS="${ARGS/ y700-dmt=6/}" d2 "not daily2's" "one copy thread" <<< "$U2"
OWNER=no d2 "the earlier files are gone" "the files are gone" <<< "$U2"; OWNER= d2 "nobody answered" "no answer" <<< "$U2"; OWNER_STRIPES=no d2 "horizontal stripes were seen" "stripes" <<< "$U2"
OWNER_WEB=no d2 "no web page loaded" "no traffic" <<< "$U2"
d2 "a profile line (ssid=, psk=)" "a profile line in usb.txt" < <(echo "$U2"; echo "ssid=HomeNet"); ! grep -q HomeNet <<< "$o" || { echo "FAIL daily2: the profile line was printed"; bad=1; }
OWNER=

# The whole run, with a tablet that is a folder: ssh runs the command here, with the tablet's paths led into that folder, and "reboot" changes the boot ID.
V=$W/tablet; R=$V/home/y700-run/shell-selftest; mkdir -p "$R" "$V/run"; echo one > "$V/boot_id"; export V
ARGS="-v $BASE piano-reset-after=300"; start "$ARGS"; GOOD="$K1
apfs: mount-complete volume ramdisk, made up
Y700 bash: 42 3.2.57(1)-release
piano-reset-after: 300 s reached, PSCI SYSTEM_RESET"; klog <<< "$GOOD"; mv "$W/d/"* "$R/"
python3 -c "import struct, sys; sys.stdout.buffer.write(struct.pack('<4I1024s', 0, 0, 0, 0, sys.argv[1].encode()))" "$ARGS" > "$R/BOOT.BIN"; echo "arguments         $ARGS" > "$R/parts.txt"
printf '#!/bin/bash\necho "$1" > $V/mode; cd "$(dirname "$0")"; cp log1.txt log2.txt retained.bin $V/run/; echo x > $V/run/done\n' > "$R/install.sh"; (cd "$R" && sha256sum BOOT.BIN install.sh parts.txt > SHA256SUMS)
cat > "$W/bin/ssh" <<'P'
#!/bin/bash
while :; do case "$1" in -o) shift 2;; -t) shift;; *) shift; break;; esac; done; c=$*
c=${c//\/proc\/sys\/kernel\/random\/boot_id/$V/boot_id}; c=${c//\/boot\/efi\/y700\/run/$V/run}; c=${c//"~nobody/"/$V/home/}; HOME=$V/home exec sh -c "$c"
P
cat > "$W/bin/scp" <<'P'
#!/bin/bash
for a; do case "$a" in -q) ;; *:*) f+=("$V/run/${a##*/}");; *) f+=("$a");; esac; done; exec cp "${f[@]}"
P
printf '#!/bin/sh\nexec "$@"\n' > "$W/bin/sudo"; printf '#!/bin/sh\necho two > "$V/boot_id"\n' > "$W/bin/reboot"; printf '#!/bin/sh\necho nobody\n' > "$W/bin/whoami"; printf '#!/bin/sh\nexit 0\n' > "$W/bin/sleep"; chmod +x "$W/bin/"*
whole() { count=$((count + 1)); rm -rf out/tablet/shell-selftest-*; o=$(echo "$1" | bash tools/on-tablet.sh shell-selftest 2>&1); rc=$?; [ $rc = "$2" ] && grep -q -- "$3" <<< "$o" && echo "ok   whole run: $4" || { echo "FAIL whole run: $4 (exit $rc)"; echo "$o" | head; bad=1; }; }
whole no 1 "" "stops without a yes"; [ "$(cat "$V/boot_id")" = one ] || { echo "FAIL it rebooted without a yes"; bad=1; }
whole yes 0 "^PASS: shell" "start, wait, copy, judge"; [ "$(cat "$V/mode")" = xnu ] && grep -q "at most 14 minutes.*for 8 minutes" <<< "$o" && cmp -s out/tablet/shell-selftest-*/parts.txt "$R/parts.txt" || { echo "FAIL whole run: mode, waiting time or parts.txt"; echo "$o"; bad=1; }
LIMIT=2 whole yes 1 "not back after" "the tablet never reboots"
echo x >> "$R/BOOT.BIN"; echo one > "$V/boot_id"; whole yes 1 "missing or damaged" "a damaged package"; rm -rf out/tablet/shell-selftest-*
[ $bad = 0 ] && echo "all passed ($count cases)"; exit $bad
