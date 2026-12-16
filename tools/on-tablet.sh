#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# on-tablet.sh NAME: from the Mac, runs the prepared package ~/y700-run/NAME of the tablet once and judges the result. Somebody must be beside the
# tablet. Asks for the tablet's sudo password, reboots it, waits for Linux, saves the results in out/tablet/NAME-TIME and prints PASS or not.
# NAME: hang (the watchdog after the kernel took over), panic, disk (memory root disk, one core), then cores2, cores3, cores6, cores8 (the same
# on more cores, README.md "More than one core"; with y700-cpu-mhz and y700-cpu-perf also K4's clocks and C1's CPU level, docs/cpu-dvfs.md); speed (how fast the firmware reads the card), shell (Apple's bash), bars (the display driver's
# colour bars), frame (WindowServer's first frame), ufsprobe, ufsgpt, ufsread and desk (K4's UFS work, docs/status/k4.md), gpuprobe (G0's read-only GPU probe, docs/status/g0.md), usbhostprobe (U3 H1's read-only USB host probe, docs/status/u3.md), powerprobe (P1's read-only power and USB-C probe, docs/status/p1.md), usbotg (U5's 5 V for an OTG adapter, docs/usb-otg-plan.md), usbhost2 (U4 H2's host session through the hand-off, docs/status/u4.md), gpu (G2's staged GPU bring-up, docs/gpu-g2.md), w1t0 and w1t1 (W1's store probe and write test, docs/w1-implementation.md), w1t2 and w1t3 (W2's store first boot and resume; w1t3-daily is judged as w1t3, docs/status/w2.md), rc1 and rc1-safe (RC1's release candidate: every part reported, tools/rc1-report.py, docs/status/rc1.md), daily2 and daily2-wf11 (WF12's daily image on the store: rc1's report and w1t3-daily's store rule, docs/status/wf12.md), wifi1-3 and wifi4l (WF's Wi-Fi stages; wifi4l-r is judged as wifi4l), desk-wifi-scan and desk-wifi-join (WF's desk Wi-Fi images, docs/wifi-plan.md section 10). What follows a "-" in NAME is free: frame-2 is judged as frame (but desk-wifi-* is not desk).
# on-tablet.sh judge NAME DIR: only judges results that are already there. What only an eye can tell is asked once and kept in DIR/owner.txt.
set -u; cd "$(dirname "$0")/.."; . tools/local.sh; T=${TABLET:-${Y700_TABLET:-}}     # TABLET= or Y700_TABLET: user@host of the tablet's Linux (tools/local.env.example)
judge() { n=${1%%-*} D=$2; L=$D/log2.txt K=$D/klog.txt
  case $1 in desk-wifi-scan*) n=deskwifiscan;; desk-wifi-join*) n=deskwifijoin;; esac     # WF's desk Wi-Fi images (docs/wifi-plan.md section 10), not K4's desk
  no() { echo "NOT PASSED ($n): $1"; [ ! -s "$K" ] || { grep -q "^----- latest part of the log" "$K" && echo "(the log was longer than its area, so its middle is lost and a line can be missing only for that)"
    echo "--- end of the kernel log ($K)"; tail -12 "$K"; }; exit 1; }
  need() { grep -qaE -- "$1" "$K" || no "$2"; }
  if [ "$n" = speed ]; then rm -f "$K"; grep -q "done marker ok" "$L" || no "the second boot did not finish, see $D/log1.txt"; ! grep -hi "^card read.*\(error\|fail\)" "$D/log1.txt" "$L" || no "reading the card failed"
    r=$(sed -n 's/^card read \([0-9][0-9]*\) MB in \([0-9][0-9]*\) ms.*/\1 \2/p' "$D/log1.txt"); [ -n "$r" ] || no "no line 'card read N MB in N ms' in $D/log1.txt"
    while read -r mb ms; do [ "$mb" -ge 64 ] && [ "$ms" -gt 0 ] || no "$mb MB in $ms ms says nothing, at least 64 MB are needed"; echo "$mb MB in $ms ms: $((mb * 1000 / ms)) MB/s, 2048 MB would take $((2048 * ms / mb / 1000)) s"; done <<< "$r"
    echo "PASS: speed"; return; fi
  python3 tools/logdec.py "$D/retained.bin" > "$K" 2> "$D/decode.txt"; rc=$?
  case $n/$1 in deskwifi*|rc1/*|daily2/*|w1t3/*|w1t2/*)   # WM3 (Codex P1; W2: also the Wi-Fi daily desk on the store): before any line of the log is printed, a failed decode included; grep's own errors fail closed
    grep -aiqE "(^|[^a-z_])(psk|passphrase|password|ssid)=" "$K" "$D/decode.txt" $([ ! -s "$D/usb.txt" ] || echo "$D/usb.txt"); g=$?   # W3: the USB console too (the store rules read it)
    [ $g != 0 ] || { echo "NOT PASSED ($n): a profile line (ssid=, psk=) is in the log: delete this log and the seed, and say so"; exit 1; }
    [ $g = 1 ] || { echo "NOT PASSED ($n): the log could not be checked for a profile line (grep $g); nothing of it is printed"; exit 1; };; esac
  cat "$D/decode.txt"
  soft=${SOFT:-}; case $n in rc1|daily2) soft=1;; esac; [ -s "$D/usb.txt" ] || soft=      # WF12: and daily2 (SOFT: its store part, judged as w1t3-daily)
  if [ -n "$soft" ]; then     # RC1: a freeze must not hide what the run showed
    grep -q "Darwin Kernel Version" "$K" || echo "NOTE: no kernel log was kept in the tablet's memory: only the USB console is judged"
  else [ $rc = 0 ] || no "the log could not be decoded"; fi
  [ -n "$soft" ] || grep -q "Darwin Kernel Version" "$K" || no "no kernel log: the kernel stopped very early or never started, see $D/log1.txt"
  args=$(sed -n 's/^args: //p' "$D/log1.txt" 2>/dev/null)
  [ -n "$args" ] || [ ! -s "$D/args.txt" ] || args=$(head -1 "$D/args.txt")    # W3: a fastboot run has no log1.txt; tools/fb-tablet.sh keeps the image's own line in args.txt
  w=$(sed -n 's/^arguments  *//p' "$D/parts.txt" 2>/dev/null | head -1)      # the loader's own words, not the voted log's
  [ -z "$w" ] || [ "$w" = "$args" ] || no "these results are not from the package in $D/parts.txt: its arguments are others"
  arg() { tr ' ' '\n' <<< "$args" | sed -n "s/^$1=//p" | tail -1; }                                     # of two values the kernel takes the last
  calm() { ! grep -q "panic(" "$K" || no "the kernel panicked"; s=$(sed -n 's/^piano-reset-after: \([0-9]*\) s reached, PSCI SYSTEM_RESET.*/\1/p' "$K" | tail -1)
    [ -n "$s" ] || no "the timed reset did not end it: the tablet stopped earlier, or somebody held the power button"; }
  clock() { [ -n "$(arg y700-cpu-mhz)" ] && [ "$(arg y700-cpu-mhz)" != 0 ] || return 0       # K4: the CPU clock estimate (y700-cpu-mhz): shown; its first
    grep -a "^Y700CpuClock: " "$K" | head -20                                                  # round must have measured every core that ran, cpu 0 among them
    local b r m; b=$(awk '/^Y700CpuClock: round 1 at /{ on = 1; print; next } on && (/^Y700CpuClock: round / || /^----- latest part of the log/) { exit } on' "$K")
    r=$(sed -n 's/^Y700CpuClock: round 1 at [0-9]* s: \([0-9]*\) of [0-9]* cores run; .*/\1/p' <<< "$b" | head -1)
    [ -n "$r" ] && [ "$r" -ge 1 ] || no "the CPU clock was not measured (y700-cpu-mhz)"
    m=$(grep -aE "^Y700CpuClock: cpu [0-9]+ \(cluster [0-9]+, MPIDR 0x[0-9a-f]+\): [0-9]+ adds in [1-9][0-9]* ns, about [1-9][0-9]* MHz[[:space:]]*$" <<< "$b" | awk '{ print $3 }' | sort -u | wc -l)
    m=$((m))     # distinct cores, only between round 1's line and the next round's (or a gap in the log)
    [ "$m" -ge "$r" ] || no "the CPU clock: its first round measured $m of the $r cores that ran"
    grep -qaE "^Y700CpuClock: cpu 0 \(.*\): [0-9]+ adds in [1-9][0-9]* ns, about [1-9][0-9]* MHz[[:space:]]*$" <<< "$b" || no "the CPU clock: cpu 0 was not measured"; }
  perf() { local m on off b a; m=$(arg y700-cpu-perf); [ -n "$m" ] && [ "$m" != 0 ] || return 0   # C1: the CPU level (y700-cpu-perf, docs/cpu-dvfs.md)
    grep -a "^Y700CpuPerf: " "$K" | grep -av "^Y700CpuPerf: \[[0-9]* ms\] \(status\|boost\): " | head -40; grep -a "^Y700CpuPerf: \[[0-9]* ms\] \(status\|boost\): " "$K" | head -12
    need "^Y700CpuPerf: y700-cpu-perf=$m on SM8750 " "Y700CpuPerf did not start on the hardware (y700-cpu-perf=$m and /chosen/y700-cpuperf, CPUPERF=1)"
    need "^Y700CpuPerf: SCMI performance protocol [0-9]+\.[0-9]+, [0-9]+ domains" "the CPUCP firmware did not answer SCMI (the lines above say how)"
    for d in 0 1; do need "^Y700CpuPerf: domain $d: left by the boot stages at [1-9][0-9]* MHz" "domain $d's levels or boot level were not read"; done
    ! grep -aq "^Y700CpuPerf: refused: [1-9]\|^Y700CpuPerf: refused: [0-9]* by the gate, [1-9]" "$K" || no "Y700CpuPerf refused one of its own messages or stores"
    ! grep -aq "^Y700CpuPerf: .*could NOT be restored to its boot level\|^Y700CpuPerf: SCMI channel given up" "$K" || no "the SCMI channel failed or a domain was not restored to its boot level"
    [ "$m" = 2 ] || return 0
    need "^Y700CpuPerf: \[[0-9]+ ms\] domain [01]: boost( \(ramp\))?: LEVEL_SET [1-9][0-9]* MHz accepted" "no boost level was accepted"
    for d in 0 1; do grep -aqE "^Y700CpuPerf: domain $d: boost level [1-9][0-9]* MHz" "$K" || continue      # each planned domain: set, and read back the same
      local sg; sg=$(sed -n "s/^Y700CpuPerf: \[[0-9]* ms\] domain $d: boost\( (ramp)\)\{0,1\}: LEVEL_SET \([0-9]*\) MHz accepted; LEVEL_GET \([0-9]*\) MHz (success) confirmed after [0-9]* ms, [0-9]* reads[[:space:]]*$/\2 \3/p" "$K" | head -1)
      [ -n "$sg" ] && [ "${sg% *}" = "${sg#* }" ] || no "domain $d's boost level was not confirmed by LEVEL_GET"; done
    on=$(sed -n 's/^Y700CpuPerf: \[\([0-9]*\) ms\] boost on;.*/\1/p' "$K" | head -1); [ -n "$on" ] || no "the boost did not start"
    off=$(sed -n 's/^Y700CpuPerf: \[\([0-9]*\) ms\] boost over (.*/\1/p' "$K" | head -1)
    [ -z "$(arg y700-cpu-perf-secs)" ] || [ "$(arg y700-cpu-perf-secs)" = 0 ] || [ -n "$off" ] || no "the boost had a time limit but did not end"
    [ -z "$off" ] || need "^Y700CpuPerf: \[[0-9]+ ms\] (boost over \(.*\), every domain at its boot level|every domain at its boot level now)" "the boost ended, but not every domain is back at its boot level"
    [ -n "$(arg y700-cpu-mhz)" ] || return 0      # the clocks, K4's estimate: the mean MHz per cluster in its rounds before, during and after the boost
    b=$(awk -v on="$on" -v off="${off:-}" '
      /^Y700CpuClock: round [0-9]+ at [0-9]+ s:/ { t = $5 * 1000; ph = t < on ? "before" : (off != "" && t > off + 1000) ? "after" : (t >= on + 1000 && (off == "" || t + 5000 < off)) ? "during" : "" }
      /^Y700CpuClock: cpu [0-9]+ \(cluster [01], MPIDR 0x[0-9a-f]+\): [0-9]+ adds in [1-9][0-9]* ns, about [1-9][0-9]* MHz/ && ph != "" { c = $5; sub(/,/, "", c); s[ph, c] += $(NF - 1); n[ph, c]++ }
      END { for (c = 0; c < 2; c++) { printf "cluster %d", c; split("before during after", P, " ")
            for (i = 1; i <= 3; i++) printf " %s=%d", P[i], n[P[i], c] ? s[P[i], c] / n[P[i], c] : 0; printf "\n" } }' "$K")
    echo "Y700CpuPerf: K4's clock estimate, mean MHz per cluster (boost on at $on ms${off:+, over at $off ms}):"; echo "$b"
    for d in 0 1; do grep -aqE "^Y700CpuPerf: \[[0-9]+ ms\] domain $d: boost( \(ramp\))?: LEVEL_SET [1-9][0-9]* MHz accepted" "$K" || continue
      local x y; x=$(sed -n "s/^cluster $d before=\([0-9]*\) during=\([0-9]*\) .*/\1 \2/p" <<< "$b"); y=${x#* }; x=${x% *}
      [ "${x:-0}" -gt 0 ] && [ "${y:-0}" -gt 0 ] || no "the clock of cluster $d was not measured both before and during the boost (y700-cpu-mhz rounds)"
      [ $((y * 10)) -ge $((x * 11)) ] || no "domain $d's level was accepted, but cluster $d's clock did not rise by 10 % (before $x MHz, during $y MHz)"
      a=$(sed -n "s/^cluster $d .* after=\([0-9]*\)$/\1/p" <<< "$b")      # after the boost (if measured): back near the boot clock
      [ "${a:-0}" = 0 ] || [ $((a * 100)) -le $((x * 115)) ] || no "cluster $d did not come back near its boot clock after the boost (before $x MHz, after $a MHz)"; done; }
  locks() { ! grep -aq "apps-SMMU word stayed held\|GCC: the vote word stayed held\|GCC vote word held by\|the AOSS mailbox stayed held\|GCC vote lock held by" "$K" \
      || no "a shared lock word (kernel/0070) was held too long: $(grep -a "stayed held\|word held by\|lock held by" "$K" | head -1)"; }
  deskup() { need "^Got boot device = .*/Y700 read-only OS Media/" "the root was not taken from the OS window"
    need "mount-complete volume Data, requested by" "the Data volume (the seed) was not mounted"
    need "^exec: pid 1 launchd[[:space:]]*$" "launchd did not start"; need "^exec: pid [0-9]+ WindowServer[[:space:]]*$" "WindowServer did not start"; }
  upload() {   # WF on the desk (no holder kexts): the ladder waits for WM's upload (docs/wifi-macos.md 6.5), every member checked against its pin
    need "^Y700Wifi: stage $1 " "Y700Wifi did not start stage $1 (y700-wifi=$1 and /chosen/y700-wifi; a 'no Wi-Fi hardware' line says why)"
    need "^PianoWifi: Y700-WF: stage $1 waits for the firmware upload" "the core did not wait for the upload (holder kexts in this collection?)"
    ! grep -aq "^Y700Wifi: firmware upload refused\|DIFFERS from its pin" "$K" || no "the upload was refused: $(grep -a 'upload refused\|DIFFERS' "$K" | head -1)"
    [ "$(grep -ac "^Y700Wifi: firmware [a-z0-9_]*\.[a-z]*: [0-9]* bytes uploaded, sha256 matches its pin" "$K")" = 6 ] || no "not all six firmware files were uploaded and matched their pins (the uploader job: com.y700.wifi-firmware)"
    need "^PianoWifi: accepted board firmware; hardware worker started" "the upload did not start the ladder"; }
  secret() {   # a profile line in the log: refused before anything of the log is printed, and no tail of it either (Codex WM3 P1)
    ! grep -aiqE "(^|[^a-z_])(psk|passphrase|password|ssid)=" "$K" || { echo "NOT PASSED ($n): a profile line (ssid=, psk=) is in the log: delete this log and the seed, and say so"; exit 1; }; }
  menu() {   # WM3, y700-wifi-net=2: PianoWifi80211 must get its BSD interface (configd names it at its own time-out on the desk image) and register
    [ "$(arg y700-wifi-net)" = 2 ] || return 0
    ! grep -aq "PianoWifi80211: no BSD interface after" "$K" || no "PianoWifi80211 gave up waiting for its BSD interface: airportd never saw the controller (Settings says Wi-Fi is off)"
    need "PianoWifi80211: en[0-9]+: the controller is registered" "PianoWifi80211's interface got no BSD name, so the controller was never registered for airportd"; }
  menujoin() {   # WF8, y700-wifi-net=2: the join came from the Wi-Fi menu (airportd's ASSOCIATE handed to level 7), airportd saw it authorized, DHCP gave an address
    [ "$(arg y700-wifi-net)" = 2 ] || return 0
    need "^PianoWifi: PianoWifiMenuJoinProfile: menu join profile set \(generation [0-9]+\)" "no join from the Wi-Fi menu reached level 7 (airportd's ASSOCIATE): was a network picked in the menu and its password typed?"
    # Codex WF8 round 1 P1: one join's evidence, not three lines from different joins or interfaces: the last authorized outcome's
    # generation is a menu join's, on the registered controller's interface, and the DHCP address is that interface's, after it
    local ifn au g dh
    ifn=$(sed -n 's/^PianoWifi80211: \(en[0-9][0-9]*\): the controller is registered.*/\1/p' "$K" | tail -1)
    au=$(grep -an "^PianoWifi80211: $ifn: PianoWifiAssociateWaitV1 generation [0-9][0-9]*: authorized after [0-9][0-9]* ms" "$K" | tail -1)
    [ -n "$ifn" ] && [ -n "$au" ] || no "airportd's join did not end authorized on the Wi-Fi interface (PianoWifiAssociateWaitV1: its outcome is in the lines above)"
    g=$(sed 's/.* generation \([0-9]*\): authorized.*/\1/' <<< "$au")
    grep -aq "^PianoWifi: PianoWifiMenuJoinProfile: menu join profile set (generation $g)" "$K" || no "the authorized join (generation $g) was not one the menu set"
    dh=$(grep -an "^Y700WIFI DHCP: $ifn has [0-9][0-9]*\.[0-9][0-9]*\.[0-9][0-9]*\.[0-9][0-9]* from a DHCP server" "$K" | tail -1)
    [ -n "$dh" ] && [ "${dh%%:*}" -gt "${au%%:*}" ] || no "no DHCP address on $ifn after the menu's join was authorized (the setup job's Y700WIFI DHCP lines above)"; }
  modeone() {   # WM3, y700-wifi-net=1: the owner's profile reached the core and the supplicant (the setup job's console line), nothing of it printed
    [ "$(arg y700-wifi-net)" = 1 ] || return 0
    need "Y700WIFI profile: installed" "the setup job did not install the owner's profile (mode 1 joins from the file)"
    need "PianoWifiEthernet: the interface is published" "PianoWifiEthernet did not publish its interface"; }
  eye() { [ -s "$D/owner.txt" ] || { read -r -p "$1 (yes/no) " a; [ -z "${a:-}" ] || echo "$a" > "$D/owner.txt"; }; [ -s "$D/owner.txt" ] || no "the log is good, but nobody has answered what was on the screen"
    [ "$(cat "$D/owner.txt")" = yes ] || no "the log is good, but the answer about the screen was '$(cat "$D/owner.txt")' ($D/owner.txt)"; }
  case $n in
  hang) s=$(sed -n 's/.*after the kernel stopped (reset-test=hang) \([0-9]*\).*/\1/p' "$L"); grep -q "every CPU stops now" "$K" || no "the kernel did not reach the test"
    [ "${s:-0}" -ge 28 ] && [ "$s" -le 33 ] && { echo "PASS: the watchdog reset the tablet $s s after the kernel stopped"; return; }
    [ "${s:-0}" -ge 88 ] && no "the watchdog did not work, the kernel's own reset after 90 s did"; no "reset after ${s:-?} s: neither the watchdog (about 31) nor the fallback (90)";;
  panic) grep -q "reset-test: a deliberate panic" "$K" && grep -q "MACH Reboot" "$K" || no "no deliberate panic in the log"; echo "PASS: the tablet reset itself after a panic";;
  disk|cores2|cores3|cores6|cores8) case $n in disk) c=0;; cores2) c="0 1";; cores3) c="0 1 6";; cores6) c="0 1 2 3 4 5";; cores8) c="0 1 2 3 4 5 6 7";; esac; grep "^smp:" "$K"
    grep -qE "^smp: .*STUCK" "$K" && no "a core got stuck, see the smp: lines above and the table in README.md"
    grep -q "panic(" "$K" && no "the kernel panicked"; grep -E "Y700 init:.*FAILED" "$K" && no "a step failed"
    grep -q "ALL STEPS DONE" "$K" || no "the test program did not finish"; grep -qE "children ran on CPUs $c, " "$K" || no "not all of the cores $c ran a process: $(grep "children ran" "$K")"
    grep -q "PSCI SYSTEM_RESET" "$K" || no "everything ran, but the timed reset did not end it"; clock; perf; echo "PASS: $n";;
  shell)   # bash must print a sum it worked out: the command itself is in the log too, with the boot arguments, and must not count
    need "mount-complete volume ramdisk" "Apple's RAM disk was not mounted"; need "^Y700 bash: 42 [0-9]+\.[0-9]+" "bash did not print the agreed line 'Y700 bash: 42 VERSION'"; calm; grep -ahE "^Y700 bash: 42" "$K" | head -1; echo "PASS: shell";;
  bars|frame) G="^NativeGopDisplay: "; b=$(arg native-gop-display-bars); case " $args " in *" -v "*) no "the boot had -v, so the kernel's own text was on the screen";; esac
    o=$(awk -v all=$n '{ print } all == "frame" && /^NativeGopDisplay: (started|first swap)/ { exit }' "$K")      # once WindowServer draws, the driver may refuse single requests and go on
    ! grep -aiE "${G}.*(refus|cannot|unusable|failed|larger than|does not match|no copy thread|no boot framebuffer|the boot framebuffer stands)" <<< "$o" || no "the display driver refused something, see above"
    need "${G}started, display 1904x3040 " "the display driver did not start with 1904x3040"
    if [ $n = bars ]; then [ "${b:-0}" = 1 ] || no "the boot arguments do not ask for the bars"; need "${G}framebuffer shows the colour bars" "the driver did not draw the bars"; calm
      eye "Did the screen show eight upright bars, from the left white, yellow, light blue, green, pink, red, blue, black?"; echo "PASS: bars"; return; fi
    [ "${b:-0}" = 0 ] || no "the colour bars were on, so the picture may be theirs"; [ "$(arg exec-log)" != 0 ] || no "exec-log=0: the log would not show that WindowServer ended"
    # The same rule as in the emulator: WindowServer gave the first frame, the driver copied it, and that process did not end until the log stops. The
    # timed reset (calm) shows that the kernel itself still ran then.
    g=$(python3 -I tests/frame.py log "$K" "$D/log1.txt" 2>&1); rc=$?; echo "$g"; [ $rc = 0 ] || no "the log does not show a frame of a WindowServer that lived on, see above"
    need "${G}first copy 1904x3040 .*into the framebuffer" "no frame of 1904x3040 was copied to the screen's memory"; calm; grep -a "${G}first " "$K"
    eye "Did the screen show a picture that is not the colour bars, not text and not the maker's logo (black with a mouse pointer counts)?"; echo "PASS: frame. Keep the photo in $D";;
  ufsprobe|ufsgpt)   # K4, Y700Ufs: PASS says the probe (and the partition table read) finished and the kernel ran on; what it found is in the lines shown
    need "^Y700Ufs: probe start" "the UFS probe did not start (y700-ufs and /chosen/y700-ufs)"; grep -a "^Y700Ufs: " "$K"
    need "^Y700Ufs: probe done: " "the UFS probe did not finish: its last line above is where it stopped"
    [ $n = ufsprobe ] || need "^Y700Ufs: read done: " "the partition table read did not finish: its last line above is where it stopped"
    calm; echo "PASS: $n (finished; read the Y700Ufs lines above, docs/status/k4.md says what each answer means)";;
  gpuprobe)   # G0, Y700GpuProbe (read-only): PASS says the probe finished and the kernel ran on; what it found is in the lines shown (docs/status/g0.md)
    need "^Y700Gpu: probe start" "the GPU probe did not start (y700-gpu-probe and /chosen/y700-gpu)"; grep -a "^Y700Gpu: " "$K"
    need "^Y700Gpu: probe done: " "the GPU probe did not finish: its last line above is where it stopped (after the SMEM line: an SMEM page aborted)"
    calm; echo "PASS: $n (finished; read the Y700Gpu lines above, docs/status/g0.md says what each answer means)";;
  usbhostprobe)   # U3 H1, Y700UsbHost (read-only): PASS says the probe finished and the kernel ran on; what it found is in the lines shown (docs/status/u3.md)
    need "^Y700UsbHost: probe start" "the USB host probe did not start (y700-usbhost-probe=1 and the tablet guard)"; grep -a "^Y700UsbHost: " "$K"
    need "^Y700UsbHost: probe done: " "the USB host probe did not finish: its last line above is where it stopped"
    calm; echo "PASS: $n (finished; read the Y700UsbHost lines above, docs/status/u3.md says what each answer means)";;
  powerprobe)   # P1, Y700PowerProbe (no register writes): PASS says every part was read and the kernel ran on; what it found is in the lines shown (docs/status/p1.md)
    [ "$(arg y700-power-probe)" = 2 ] || no "not a powerprobe image (y700-power-probe=2)"
    need "^Y700PowerProbe: probe start" "the power probe did not start (y700-power-probe=2 and the tablet guard)"; grep -a "^Y700PowerProbe: " "$K" | head -300
    l=$(grep -a "^Y700PowerProbe: probe done: " "$K" | tail -1); [ -n "$l" ] || no "the power probe did not finish: its last line above is where it stopped (after a 'reading' line: that block hung or aborted)"
    f() { sed -n "s/.* $1=\([^ ]*\).*/\1/p" <<< "$l"; }
    [ "$(f refused)" = 0 ] || no "some loads were refused or a window did not map: $l"
    for x in pins aoss rsc cmd-db smem smp2p-in glink adsp; do need "^Y700PowerProbe: $x: " "no '$x' line: a part of the probe is missing"; done
    ! grep -aE "^Y700PowerProbe: (smem|smp2p-in|glink): " "$K" | grep -qE "unread|corrupt|partition no-partition|partition bad-partition|no-table" || no "SMEM was not readable as expected, see the smem, smp2p-in and glink lines"
    [ "$(f cmddb)" = ok ] || no "cmd-db does not name lcx.lvl and lmx.lvl: $l"
    case "$(f adsp)" in cold|running|unclear) ;; *) no "no ADSP state in the done line: $l";; esac
    [ "$(f pmic)" = ok ] || no "the PMIC half is '$(f pmic)' (failed: observer reads did not work; other-layout: the blocks are not where they were expected, do not trust the role, CC and VBUS words): $l"
    for x in role cc vbus charger; do [ -n "$(f $x)" ] && [ "$(f $x)" != unread ] || no "no $x in the done line: $l"; done
    calm; [ "$(f adsp)" = cold ] || echo "NOTE: the ADSP is '$(f adsp)', not as at a cold start: P2 must not load it (docs/power-plan.md section 5)"
    echo "PASS: $n (everything read: ADSP $(f adsp), port role $(f role), $(f cc), VBUS $(f vbus), charger $(f charger) at the end; docs/status/p1.md says what each line means)";;
  usbotg*)   # U5, Y700UsbOtg: y700-usbotg=2 (the port's role only) or 3 (and 5 V, with H2's host session). First the way back, then how far the adapter got (docs/usb-otg-plan.md)
    v=$(arg y700-usbotg); case "$v" in 2|3) ;; *) no "not a usbotg image (y700-usbotg=2 or 3)";; esac
    need "^Y700UsbOtg: session armed: level $v" "the OTG session did not start (y700-usbotg=$v and the tablet guard)"; grep -aE "^Y700UsbOtg: |^Y700UsbHostH2: (port|session)" "$K" | head -200
    ! grep -aq "^Y700UsbOtg: .*NOT CONFIRMED" "$K" || no "SAFETY: the booster or the role was not confirmed back at once: no further run before that is understood: $(grep -a "^Y700UsbOtg: .*NOT CONFIRMED" "$K" | head -1)"
    l=$(grep -a "^Y700UsbOtg: session done: " "$K" | tail -1)$(grep -a "^Y700UsbOtg: session end: " "$K" | tail -1 | sed 's/.*end://'); [[ $l == *done:*config=* ]] || no "the OTG session did not end: was the booster on? Its last line above is where it stopped"
    f() { sed -n "s/.* $1=\([^ ]*\).*/\1/p" <<< "$l"; }
    [ "$(f off)" = yes ] || no "SAFETY: the booster was not confirmed off: $l"
    [ "$(f role)" != STUCK ] && [ "$(f config)" = as-found ] || no "SAFETY: the port or the booster's registers are not as found: $l"
    [ "$(f refused)" = 0 ] || no "a write outside the list was asked for (not made): $l"
    [ "$(f ran)" = yes ] || no "nothing was written: the ADSP is not cold or the PMIC's channels are not as expected, see the lines above"
    ! grep -aq "^Y700UsbOtg: BACKFEED GUARD" "$K" || no "the backfeed guard ended the session ($(f fault)): was something in the adapter's PD socket or the other port?"
    case "$(f fault)" in none|no-5v|otg-fault|vbus-error|vbus-lost) ;; *) no "the session stopped early ($(f fault)): $l";; esac
    [ "$(f role)" = source-and-back ] || no "the port never was source-only: $l"
    [ "$(f rd)" = yes ] || no "NO RD SEEN (partner: $(f partner)): the port was source-only, but no adapter's Rd showed up: not the booster's and not the host's fault; adapter in the long edge during the window?"
    if [ "$v" = 2 ]; then [ "$(f fault)" = none ] || no "Rd seen, then $(f fault): $l"; calm; echo "PASS: $n (Rd seen, the port back to sink-only; 5 V by the PMIC itself: $(f itself))"; else
    [ "$(f enables)" -ge 1 ] 2>/dev/null || no "RD SEEN BUT NOT STEADY or VBUS not at 0 V: the booster was never asked for (a loose plug, or a voltage or an Rp on the port): see the 'port' lines"
    [ "$(f powered)" -ge 1 ] 2>/dev/null || no "RD SEEN BUT NO 5 V ($(f fault)): the PMIC's booster did not bring VBUS up: $l"
    [ "$(f fault)" = none ] || no "5 V was there, then $(f fault): $l"
    h=$(grep -a "^Y700UsbHostH2: session done: " "$K" | tail -1); [ -n "$h" ] || no "RD AND 5 V SEEN, but the host session did not come back: judge it with usbhost2"
    g() { sed -n "s/.* $1=\([^ ]*\).*/\1/p" <<< "$h"; }
    for x in release=released switch=ok noop=PASS watch=ok stop=ok back=ok reclaim=device refused=0 unmapped=0; do [ "$(g ${x%%=*})" = "${x#*=}" ] || no "RD AND 5 V SEEN, but the host session has $(g ${x%%=*}) for ${x%%=*}: $h"; done
    ! grep -aq "^Y700UsbHostH2: .*PINNED" "$K" || no "RD AND 5 V SEEN, but the controller stayed with the host side (pinned)"
    u=$(g usb2-port); e=$(g seen); [[ $u =~ ^[0-9]$ ]] && [ $(( ${e:-0} >> u & 1 )) = 1 ] || no "RD AND 5 V SEEN BUT NOTHING CONNECTED on the USB 2 port: the adapter is there and has power, its hub chip or device never pulled D+ up for us (docs/usb-otg-plan.md section 7)"
    awk -v u="$u" '/^Y700UsbOtg: power: 5 V is there/ { on = 1 } /^Y700UsbOtg: power: off/ { on = 0 } on && index($0, "Y700UsbHostH2: port " u " (USB 2)") == 1 && / connected 1/ { ok = 1 } END { exit !ok }' "$K" ||
      no "RD AND 5 V SEEN BUT NOTHING CONNECTED while the 5 V was on: the USB 2 port $u saw its connection at another time (the computer's cable?)"
    calm; echo "PASS: $n (Rd, 5 V for $(f hold-ms) ms, a device connected on the USB 2 port, all back as found; connected is not enumerated: that needs H3)"; fi;;
  usbhost2)   # U4 H2, Y700UsbHostH2 + Y700Usb's hand-off: PASS needs the whole round (released, host mode, No-Op, the dock seen on the USB 2
    # port, the watch to its end, stopped, back, reclaimed by Y700Usb, the Mac's console open again after it), no refused store, not pinned, no panic, the timed reset (docs/status/u4.md "success line")
    [ "$(arg y700-usbhost)" = 2 ] && [ "$(arg y700-usb-handoff)" = 1 ] || no "not a usbhost2 image (y700-usbhost=2 and y700-usb-handoff=1)"
    [ "$(arg y700-usb-cold)" = 0 ] && [ "$(arg y700-usb-smmu)" = 0 ] || no "not a safe usbhost2 image (y700-usb-cold=0 and y700-usb-smmu=0 must both be given)"
    [ -z "$(arg y700-usb-port)$(arg y700-usb-pmic-probe)$(arg y700-usb-pmic-reset)" ] || no "not a safe usbhost2 image (no y700-usb-port, y700-usb-pmic-probe or y700-usb-pmic-reset)"
    need "^Y700UsbHostH2: y700-usbhost=2 on SM8750" "Y700UsbHostH2 did not start (y700-usbhost=2 and the tablet guard)"
    grep -a "^Y700UsbHostH2: \|^Y700Usb.*hand-off" "$K" | head -120
    l=$(grep -a "^Y700UsbHostH2: session done: " "$K" | tail -1); [ -n "$l" ] || no "no 'session done' line: the session did not come back (its last line above is where it stopped)"
    ! grep -aq "^Y700UsbHostH2: .*PINNED" "$K" || no "the controller stayed with the host side (pinned): $(grep -a "^Y700UsbHostH2: .*PINNED" "$K" | head -1)"
    f() { sed -n "s/.* $1=\([^ ]*\).*/\1/p" <<< "$l"; }
    [ "$(f release)" = released ] || no "Y700Usb did not release the controller: $l"
    [ "$(f switch)" = ok ] || no "the host switch failed: $l"
    [ "$(f noop)" = PASS ] || no "the No-Op command did not complete: $l"
    [ "$(f watch)" = ok ] || no "the port watch did not run to its end (clocks off, USBSTS HSE/HCE, the controller halted or not ready): $l"
    [ "$(f refused)" = 0 ] || no "a store outside the H2 write list was asked for (not made): $l"
    [ "$(f unmapped)" = 0 ] || no "a register outside the mapped windows was read: $l"
    [ "$(f stop)" = ok ] && [ "$(f back)" = ok ] || no "the way back did not finish: $l"
    [ "$(f reclaim)" = device ] || no "Y700Usb did not take the controller back: $l"
    need "^Y700Usb.*hand-off: reclaimed" "Y700Usb's own log has no 'hand-off: reclaimed' line"
    # the open's own line says after which reclaim it came: the line of an earlier open may be printed late (its logging thread)
    rc=$(sed -n 's/^Y700Usb: hand-off: reclaimed (\([0-9]*\)).*/\1/p' "$K" | tail -1)
    [ -n "$rc" ] && grep -aq "^Y700Usb: host opened CDC console (.* reclaims $rc)" "$K" ||
      no "the console did not come back: no 'host opened CDC console' after the reclaim (Mac cable back in the long-edge port, serial tool reopened?)"
    u=$(f usb2-port); seen=$(f seen); [ -n "$u" ] && [ "$u" -ge 1 ] 2>/dev/null || no "no USB 2 root port in the protocol table: $l"
    [ $(( ${seen:-0} >> u & 1 )) = 1 ] || no "the round worked, but no device was seen on the USB 2 port $u (dock plugged in during the watch?): $l"
    calm; echo "PASS: usbhost2 (released, host mode, No-Op, a device on USB 2 port $u, back, reclaimed, the Mac reopened the console; docs/status/u4.md)";;
  gpu)   # G2, Y700A830: y700-gpu-stage=N ran the core's stages up to N; PASS needs "stage S PASS" for every S of 2..N, no FAIL, no panic, the timed reset (docs/gpu-g2.md)
    st=$(sed -n 's/^Y700A830: y700-gpu-stage=\([2-6]\) on SM8750.*/\1/p' "$K" | head -1)
    [ -n "$st" ] || no "the GPU bring-up did not start (y700-gpu-stage 2..6 and /chosen/y700-gpu)"
    grep -a "^Y700A830: " "$K" | grep -av "^Y700A830: t " | head -80
    ! grep -aq "^Y700A830: stage [0-9] FAIL" "$K" || no "a stage failed: $(grep -a '^Y700A830: stage [0-9] FAIL' "$K" | head -1)"
    for s in $(seq 2 "$st"); do need "^Y700A830: stage $s PASS" "stage $s did not report PASS: the Y700A830 lines above show where it stopped"; done
    calm; echo "PASS: gpu stage $st (stages 2..$st passed; docs/gpu-g2.md says what each one wrote)";;
  wifi4l)   # WF, Y700Wifi ladder (y700-wifi=6): stages 2-6 in one boot; PASS only at "LADDER reached stage 6", else the stop line says where
    need "^Y700Wifi: stage 6 " "Y700Wifi did not start the ladder (y700-wifi=6 and /chosen/y700-wifi; a 'no Wi-Fi hardware' line says why)"
    grep -a "^Y700Wifi: \|^PianoWifi: \(level\|step\|summary\|verdict\|PMIC\|rsc:\|PCIe NoC\|SMMU stream 0x1401: groups\|iova:\|dma:\|firmware\|scan\|Y700-WF\|cannot\|hard deadline\|watchdog\)" "$K" | head -250
    l=$(grep -a "^Y700Wifi: LADDER " "$K" | tail -1); [ -n "$l" ] || no "no LADDER line: the ladder's thread did not come back (see the last lines above)"
    echo "$l"; grep -q "LADDER reached stage 6 of 6" <<< "$l" || no "$l"
    locks; ! grep -aq "^PianoWifi: Y700-WF: stage 6 waits for the firmware upload" "$K" || no "the core waited for an upload: the holder kexts are not in this collection"
    calm; echo "PASS: wifi4l (the ladder reached stage 6: the scan; docs/wifi-plan.md section 8)";;
  deskwifiscan)   # WF desk-wifi-scan (docs/wifi-plan.md 10): the desktop; the firmware uploaded by WM's job; the ladder to the scan; the networks in the Wi-Fi menu
    secret
    [ "$(arg y700-wifi)" = 6 ] || no "not a y700-wifi=6 image"
    [ "$(arg y700-wifi-net)" = 2 ] || no "not a y700-wifi-net=2 image (the menu)"
    grep -a "^Y700Wifi: \|^PianoWifi: \(level\|summary\|verdict\|SMMU stream 0x1401: groups\|iova:\|firmware\|accepted\|Y700-WF\|cannot\|hard deadline\)\|^PianoWifi80211: \|^PianoWifiEthernet: " "$K" | head -200
    deskup; upload 6
    l=$(grep -a "^Y700Wifi: LADDER " "$K" | tail -1); [ -n "$l" ] || no "no LADDER line: the ladder's thread did not come back (see the last lines above)"
    echo "$l"; grep -q "LADDER reached stage 6 of 6" <<< "$l" || no "$l"
    need "^PianoWifi: level 6: the resource PianoWifiLink is published" "PianoWifiLink was not published: the macOS side has nothing to attach to"
    need "^PianoWifi80211: started \(piano-wifi-apple80211=1\): [1-9][0-9]* network\(s\) in PianoWifi's scan list" "PianoWifi80211 (the menu's class) did not start with a scan list (y700-wifi-net=2, Y700WifiNet)"
    menu; locks; calm
    eye "Did the Wi-Fi menu in the menu bar list networks (no need to join)?"; echo "PASS: desk-wifi-scan (the ladder to the scan beside the GPU, firmware from the Data volume)";;
  deskwifijoin)   # WF desk-wifi-join (docs/wifi-plan.md 10): as desk-wifi-scan to level 6, then the join (levels 7-8): association, the 802.1X port authorized; the owner checks the address
    secret     # WM3 (Codex): before any line of the log is printed
    [ "$(arg y700-wifi)" = 8 ] || no "not a y700-wifi=8 image"
    case "$(arg y700-wifi-net)" in 1|2) ;; *) no "not a y700-wifi-net=1 or =2 image";; esac
    grep -a "^Y700Wifi: \|^PianoWifi: \(level 6: the\|level 7: \(the association\|the authentication\|candidate\|the association ended\|the teardown\)\|level 8: \(the 802\|the data path\|block\|the station is up\|the transmit side\|the first transmit\|cookie conversion\|EAPOL by\|the TCL metadata\)\|level 7: the chip reported\|crash: \(level\|the firmware\)\|restart\|firmware\|accepted\|Y700-WF\|cannot\)\|^PianoWifi80211: \|^PianoWifiEthernet: " "$K" | head -200
    # WF5 (docs/wifi-plan.md section 13): m1e's diagnostics, the first lines of each kind (the first pass and the first crash's text);
    # WF6 (section 14): the shadow registers' line of level 5 and the idle ring right after its head
    grep -a "^PianoWifi: \(level 5: shadow registers\|level 7: \(the chosen access point\|kept candidate\|the virtual device\|PEER_ASSOC\)\|level 8: \(the peer map used\|the first frame's buffer\|the WBM idle\)\|level 4: crash dump\|crash: \(text\|the dump's text\|dump\|file\)\)" "$K" | grep -av "the WBM idle link ring at level" | head -160
    # WF7 (section 15): the idle ring at each step of levels 6 and 7 (when its head goes back to 0), its re-write at the station's up
    grep -a "^PianoWifi: level 8: \(the WBM idle link ring at level\|the WBM idle link ring's head at the station's up\|WF7: \)" "$K" | head -120
    # WF8 (section 16): the menu's join (mode 2): airportd's ASSOCIATE, its outcome, the access point's choice, the association state
    grep -a "^PianoWifi: \(PianoWifiMenuJoinProfile\|PianoWifiBootJoinReceiptV1\|PianoWifiAppleJoinV1\|level 7: the menu's join\)\|^PianoWifi80211: en[0-9]*: \(PianoWifiAssociateWaitV1\|association state\)" "$K" | head -40
    # WF11 (docs/status/wf11.md): WPA3: the profile's AKM permission, each candidate's AKM and PMF, SAE's steps, the kernel's handshake;
    # airportd's refusals (ASSOCIATE refused) and the PHY of the join
    grep -a "^PianoWifi: level [78]: WF11: \|^PianoWifi80211: en[0-9]*: ASSOCIATE refused\|^PianoWifi: level 7: the PHY" "$K" | head -80
    deskup; upload 8
    need "^PianoWifi: level 6: the scan is done" "level 6 did not finish its scan"
    need "^PianoWifi: level 6: the resource PianoWifiLink is published" "PianoWifiLink was not published"
    modeone; menu
    need "^PianoWifi: level 7: the association answer: status 0 " "no association was accepted (status 0): level 7's lines above say which step failed"
    need "^PianoWifi: level 8: the 802.1X client authorized the port: the peer is authorized" "the 802.1X port was not authorized (the four-way handshake in user space: piano-wifi-supplicant)"
    ! grep -aq "^Y700Wifi: LADDER stopped" "$K" || echo "note: a pass stopped before the port opened; the restart lines above show how it came back"
    grep -a "Y700WIFI DHCP\|Y700WIFI interface" "$K" | head -4      # the setup job's lines, when its console output reaches the log
    menujoin; locks; calm
    eye "Over SSH: did 'ipconfig getifaddr' give the Wi-Fi interface an address, and did 'ping -c 3' through it reach the router (docs/wifi-macos.md 7.2 step 5)?"
    echo "PASS: desk-wifi-join (associated, the port authorized, an address and a ping through Wi-Fi)";;
  wifi1|wifi2|wifi3)   # WF, Y700Wifi: y700-wifi=N ran stage N and nothing above it (docs/wifi-plan.md section 5); 1 stored nothing, 2 ends with WLAN_EN high, 3 with 17cb:110e
    st=${n#wifi}
    need "^Y700Wifi: stage $st " "Y700Wifi did not start stage $st (y700-wifi=$st and /chosen/y700-wifi; a 'no Wi-Fi hardware' line says why)"
    need "^PianoWifi: Y700-WF: the ladder's thread started \(stage $st," "the ladder's thread did not start"
    grep -a "^Y700Wifi: \|^PianoWifi: \(step\|level\|summary\|verdict\|write \|PMIC\|rail \|rsc:\|PCIe NoC\|SMMU\|refused\|Y700-WF\|cannot\)" "$K" | head -150
    ! grep -aq "^PianoWifi: Y700-WF: stage 1 refused a write" "$K" || no "stage 1 tried to write (refused): see the Y700-WF lines above"
    need "^PianoWifi: level 1: [1-9][0-9]* MMIO loads, [0-9]+ SPMI observer commands, 0 other stores; [0-9]+ pages mapped, 0 map failures" "the survey did not finish, read nothing, or failed to map a page"
    # the survey's own "SMMU stream 0x1401: group ..." lines are reads; ": groups ..." and "iova:" are the programming of level 3's tail and level 4
    ! grep -aq "^PianoWifi: SMMU stream 0x[0-9a-f]*: groups \|^PianoWifi: iova: \|^PianoWifi: level 4\|^PianoWifi: step 4[0-9][0-9]:" "$K" || no "something of level 4 or the SMMU programming ran"
    ! grep -aq "^PianoWifi: cannot map \|^PianoWifi: cmd-db: cannot map\|^PianoWifi: cmd-db: no memory\|^Y700Wifi: TLMM GPIO [0-9]* (wlan_host_sol) not mapped\|^Y700Wifi: AOSS QMP map failed" "$K" \
      || no "a window could not be mapped: see the lines above"
    if [ "$st" = 1 ]; then
      need "^PianoWifi: level 1: [0-9]+ MMIO loads, 0 SPMI observer commands" "stage 1 sent SPMI observer commands"
      ! grep -aq "^PianoWifi: write \|^PianoWifi: level 2\|^PianoWifi: rsc: \|^Y700Wifi: AOSS\|^Y700Wifi: TLMM GPIO [0-9]* (wlan_host_sol) output" "$K" || no "stage 1 shows a write, RPMh, QMP or level 2"
    fi
    [ "$st" -ge 2 ] || { calm; echo "PASS: $n (stage 1, nothing stored; docs/wifi-plan.md section 5 says what it read)"; return; }
    ! grep -aq "^PianoWifi: level 2: FAILED" "$K" || no "$(grep -a '^PianoWifi: level 2: FAILED' "$K" | head -1)"
    need "^Y700Wifi: AOSS QMP wlan_pdc sent \(4/4 ok" "the four wlan_pdc messages were not all taken (5aaee9's elden step): see the Y700Wifi lines above"
    need "^PianoWifi: level 2: done \(rails voted, WLAN_EN high, PERST# low" "level 2 did not finish: the lines above show the last step"
    if [ "$st" = 2 ]; then ! grep -aq "^PianoWifi: level 3\|^PianoWifi: step 3[0-9][0-9]:\|^PianoWifi: PCIe NoC" "$K" || no "stage 2 went on into level 3"; fi
    if [ "$st" = 3 ]; then ! grep -aq "^PianoWifi: level 3: FAILED" "$K" || no "$(grep -a '^PianoWifi: level 3: FAILED' "$K" | head -1)"
      need "^PianoWifi: level 3: done \(L0 at Gen[1-3] x[12], the endpoint answers 17cb:110e" "level 3 did not reach 17cb:110e: the lines above show the last step"; fi
    calm; echo "PASS: $n (stage $st; docs/wifi-plan.md section 5 says what it read and wrote)";;
  ufsread)   # K4: the tablet's macos_root as published windows, read from their raw devices by process 1 (init-rdisk-mib=SystemOS:256,OS:1024, each found by name); the speed is in the lines shown
    need "^Y700Ufs: probe start" "the UFS probe did not start"; grep -a "^Y700Ufs: \(probe done\|read done\|GPT check\|publish\)\|^Y700RoBlock: \|^Y700 init: speed" "$K"
    need "^Y700Ufs: read done: partition table logged" "the partition table read did not finish"
    need "^Y700Ufs: GPT check against the backup: label-id 74CB5D8F-E2DC-C4F9-3A97-F32FE53ADFAA \(want 74CB5D8F-E2DC-C4F9-3A97-F32FE53ADFAA\), 18 partitions \(want 18\): the same[[:space:]]*$" "the GPT is not the K6 table (disk 74CB5D8F-..., 18 partitions) or differs from its backup"
    # Each window's own disk (its BSD name from the driver), read for the amount asked, NXSB at its start, a time of at least 1 ms
    sd=$(sed -n 's/^Y700RoBlock: UFS LUN0: read-only SystemOS, bytes [0-9]*+17179869184 in 512-byte blocks, registered, IOMedia disk\([0-9]*\)[[:space:]]*$/\1/p' "$K" | head -1)
    od=$(sed -n 's/^Y700RoBlock: UFS LUN0: read-only OS, bytes [0-9]*+14493417472 in 512-byte blocks, registered, IOMedia disk\([0-9]*\)[[:space:]]*$/\1/p' "$K" | head -1)
    [ -n "$sd" ] || no "the SystemOS window was not published"; [ -n "$od" ] || no "the OS window was not published"
    need "^Y700 init: speed SystemOS /dev/rdisk$sd: size 17179869184 bytes, NXSB yes, read 268435456 bytes in [1-9][0-9]* ms, ([1-9][0-9]*\.[0-9]|0\.[1-9]) MB/s[[:space:]]*$" "the SystemOS window (disk$sd) was not read whole for 256 MiB, or does not begin with an APFS container"
    need "^Y700 init: speed OS /dev/rdisk$od: size 14493417472 bytes, NXSB yes, read 1073741824 bytes in [1-9][0-9]* ms, ([1-9][0-9]*\.[0-9]|0\.[1-9]) MB/s[[:space:]]*$" "the OS window (disk$od) was not read whole for 1 GiB, or does not begin with an APFS container"
    need "^Y700 init: ALL STEPS DONE" "init did not finish after the reads"
    clock
    calm; echo "PASS: ufsread (the MB/s are in the speed lines above)";;
  desk)   # K4: the tablet's desktop (desk1): system volumes from macos_root's windows, Data from the seed, WindowServer; the screen is asked
    need "^Y700RoBlock: UFS LUN0: read-only SystemOS, .* registered, IOMedia disk[0-9]+[[:space:]]*$" "the SystemOS window was not published"
    need "^Y700RoBlock: UFS LUN0: read-only OS, .* registered, IOMedia disk[0-9]+[[:space:]]*$" "the OS window was not published"
    need "^Got boot device = .*/Y700 read-only OS Media/" "the root was not taken from the OS window"
    need "mount-complete volume Macintosh HD, requested by" "the root volume was not mounted"
    need "mount-complete volume SystemOS, requested by" "the SystemOS volume was not mounted"
    need "mount-complete volume Data, requested by" "the Data volume (the seed) was not mounted"
    need "^NativeRamBlock: Data is volatile this boot" "the Data volume did not come from the seed in RAM"
    need "^exec: pid 1 launchd[[:space:]]*$" "launchd did not start"
    need "^exec: pid [0-9]+ WindowServer[[:space:]]*$" "WindowServer did not start"
    grep -a "Got boot device\|mount-complete volume\|first swap submitted\|^exec: pid [0-9]* \(WindowServer\|Dock\|Finder\)$" "$K" | head -12
    clock; perf                                                  # C1: with y700-cpu-perf, the CPU level as in cores8 (docs/cpu-dvfs.md)
    calm                                                         # no panic, and the timed reset ended it (a log cut short is not a pass)
    eye "Did the screen show the macOS desktop: a menu bar at the top (the Dock may come later)?"; echo "PASS: desk";;
  rc1)   # RC1 (docs/status/rc1.md): rc1 and rc1-safe, one run for Wi-Fi, GPU memory, the display copy, lock/wake and the untouched store. Every
    # part is judged and printed (tools/rc1-report.py), then two questions; the last line names what failed and what nobody tried.
    r=$(python3 -I tools/rc1-report.py "$K" "$D/usb.txt" "$args") || { echo "NOT PASSED (rc1): the report could not be made"; exit 1; }
    grep -v "^@" <<< "$r"; bad=$(sed -n 's/^@failed //p' <<< "$r") left=$(sed -n 's/^@todo //p' <<< "$r")
    asks() { local a=; [ -s "$D/$1" ] || { read -r -p "$2 (yes/no) " a; [ -z "$a" ] || echo "$a" > "$D/$1"; }
      case "$(cat "$D/$1" 2>/dev/null)" in yes) echo "OK: $3";; "") echo "NOT TRIED: nobody answered: $2"; left="$left${left:+$'\n'}nobody answered: $2";;
        *) echo "FAILED: $4"; bad="$bad${bad:+$'\n'}$4";; esac; }
    asks owner.txt "Was the desktop free of horizontal black stripes all the time, also at the lock screen and while scrolling?" "eye: no stripes" "eye: horizontal stripes were seen (rc1-safe copies with one thread)"
    ! grep -q "^@wpa3" <<< "$r" || asks owner-web.txt "Did a web page load through the hidden WPA3 network?" "eye: a web page loaded through the WPA3 network" "eye: no web page loaded through the WPA3 network"
    [ -z "$bad$left" ] || { echo "NOT PASSED (rc1):${bad:+ FAILED: $(paste -sd ';' - <<< "$bad")}${left:+ NOT TRIED: $(paste -sd ';' - <<< "$left")}"; exit 1; }
    echo "PASS: $1 (every part tried and good)";;
  daily2)   # WF12 (docs/status/wf12.md): daily2 and daily2-wf11, the daily desktop on the UFS store with paged GPU memory, the six-thread copy and
    # the Wi-Fi fixes. rc1's report (without its "store not touched"), then w1t3-daily's whole store rule as one part, then the questions.
    r=$(python3 -I tools/rc1-report.py "$K" "$D/usb.txt" "$args" "$1") || { echo "NOT PASSED (daily2): the report could not be made"; exit 1; }
    grep -v "^@" <<< "$r"; bad=$(sed -n 's/^@failed //p' <<< "$r") left=$(sed -n 's/^@todo //p' <<< "$r")
    asks() { local a=; [ -s "$D/$1" ] || { read -r -p "$2 (yes/no) " a; [ -z "$a" ] || echo "$a" > "$D/$1"; }
      case "$(cat "$D/$1" 2>/dev/null)" in yes) echo "OK: $3";; "") echo "NOT TRIED: nobody answered: $2"; left="$left${left:+$'\n'}nobody answered: $2";;
        *) echo "FAILED: $4"; bad="$bad${bad:+$'\n'}$4";; esac; }
    asks owner.txt "Did the desktop come up, and are the files and settings of your earlier daily run still there?" "eye: the desktop came up with the earlier files" "eye: no desktop, or the earlier files are gone"
    st=$(O=$D; D=$(mktemp -d) || exit 1; trap 'rm -rf "$D"' EXIT; cp "$O"/* "$D/" 2>/dev/null; echo yes > "$D/owner.txt"; (SOFT=1 judge w1t3-daily "$D") 2>&1)   # its own question was asked above
    if grep -q "^PASS: w1t3-daily" <<< "$st"; then echo "OK: UFS store: resumed, written and flushed ($(grep -a "^Y700UfsStore: quiesced" <<< "$st" | tail -1 | tr -d '\r'))"
    else w=$(sed -n 's/^NOT PASSED ([a-z0-9]*): //p' <<< "$st" | head -1); echo "FAILED: UFS store: ${w:-the store rule gave no answer}"; bad="$bad${bad:+$'\n'}UFS store: ${w:-no answer}"; fi
    asks owner-stripes.txt "Was the desktop free of horizontal black stripes all the time?" "eye: no stripes" "eye: horizontal stripes were seen"
    ! grep -q "^@wpa3" <<< "$r" || asks owner-web.txt "Did web pages load through the WPA3 network, on 5 GHz too?" "eye: web pages loaded through the WPA3 network" "eye: no web page loaded through the WPA3 network"
    [ -z "$bad$left" ] || { echo "NOT PASSED (daily2):${bad:+ FAILED: $(paste -sd ';' - <<< "$bad")}${left:+ NOT TRIED: $(paste -sd ';' - <<< "$left")}"; exit 1; }
    echo "PASS: $1 (every part tried and good)";;
  w1t0)   # W1 T0 (docs/w1-implementation.md): the read-only store probe on desk7m3's desktop: the Data partition check, the window's state, nothing written
    grep -a "^Y700UfsStore: \|^NativeRamBlock: store bridge\|^NativeRamBlock: Data store state\|^NativeRamBlock: Data is volatile" "$K" | head -20
    ! grep -qa "Y700UfsStoreRW\|window sealed\|WRITE(10)\|T1 write test" "$K" || no "write-build lines in a read-only probe"
    need "^Y700UfsStore: GPT: primary header CRC [0-9a-f]{8}, backup header at 123871231 CRC [0-9a-f]{8}, backup entries at 123871227, entries CRC [0-9a-f]{8}" "the GPT check did not read both copies"
    need "^Y700UfsStore: Data partition: the same \(data-persist=1, read-only build\)" "the Data partition check did not say the same (see its REFUSED line)"
    need "^Y700UfsStore: window: blank \(all zero\): header and all 192 bitmap blocks zero" "the window (header and bitmap) is not all zero"
    need "^Y700UfsStore: first 1 MiB of macos_data \(LBA 22751232\.\.22751487\): all zero" "the first 1 MiB of macos_data is not all zero"
    need "^NativeRamBlock: store bridge: Y700UfsStoreRO" "NativeRamBlock did not find the read-only store"
    need "^Y700UfsStore: open \(data-persist=1\): read-only" "the store was not opened read-only"
    need "^NativeRamBlock: Data is volatile this boot \(state 1, data-persist=1\)" "NativeRamBlock did not report a blank store (state 1) and the RAM disk"
    need "^Got boot device = .*/Y700 read-only OS Media/" "the root was not taken from the OS window"
    need "mount-complete volume Data, requested by" "the Data volume was not mounted"
    need "^exec: pid [0-9]+ WindowServer[[:space:]]*$" "WindowServer did not start"
    calm
    eye "Did the screen show the macOS desktop: a menu bar at the top (the Dock may come later)?"; echo "PASS: w1t0 (nothing was written)";;
  w1t1)   # W1 T1 (docs/w1-implementation.md): the 1 MiB write test at LBA 22,751,232..22,751,487, read back, zeroed again
    grep -a "^Y700UfsStore: \|^Y700Ufs: \(WRITE\|SYNCHRONIZE\)" "$K" | head -20
    need "^Y700UfsStore: Data partition: the same \(data-persist=0, y700-ufs-wtest, write build\)" "the Data partition check did not say the same (see its REFUSED line): nothing was written"
    need "^Y700UfsStore: T1 write test: LBA 22751232\.\.22751487 \(256 blocks\)" "the T1 test did not start"
    need "^Y700UfsStore: T1: before: [0-9]+ zero blocks, [0-9]+ left by a cut T1 run" "the region did not read as zeros (or a cut T1 run) before the test: nothing was written"
    need "^Y700UfsStore: T1: before: 256 zero blocks, 0 left by a cut T1 run[[:space:]]*$" "the region was not all zero before the test (a cut T1 run, or something else: see the before line)"
    need "^Y700UfsStore: T1: pass 1: 256 blocks written \(no FUA\), flushed, read back equal" "pass 1 (256 blocks, flush, read back) failed"
    need "^Y700UfsStore: T1: pass 2: block 22751232 written with FUA, read back equal" "pass 2 (FUA) failed"
    need "^Y700UfsStore: T1: zeroed again: yes, read back all zero" "the region was not zeroed again"
    need "^Y700UfsStore: T1 write test: PASS \(writes 17, syncs 2, failures 0\); window closed" "the T1 verdict is not PASS with exactly 17 writes, 2 flushes, no failure"
    ! grep -qa "^Y700Ufs: \(WRITE(10)\|SYNCHRONIZE CACHE(10)\) failed" "$K" || no "a write or flush failed"
    need "^Y700 init: ALL STEPS DONE" "init did not finish"
    calm; echo "PASS: w1t1 (LBA 22,751,232..22,751,487 written, read back and zeroed)";;
  w1t2|w1t3)   # W2 (docs/status/w2.md): T2 = the store's first boot (y700-ufs-store-init=1 on an all-zero window), T3 = a resume (no init).
    # Both on desk-7k5i (seed identity 86130a1b...): the store is bound to that seed. Any RAM-disk fallback, refusal, failed command or
    # unclean quiesce is NOT PASSED. w1t3-daily (the Wi-Fi daily desk on the same store) is judged as w1t3.
    # W3 (docs/status/w3.md): a line missing from the retained log (its middle is lost on a long run, or a bit decayed) is looked for in the USB
    # console (usb.txt, fb-tablet.sh), and the refusals and failures are looked for in both. Without the image's line (a fastboot run before
    # args.txt), data-persist, init and erase are read from the store's own lines and piano-reset-after from the kernel's. The run may end with
    # the timed reset (quiesced 60 s before) or with a power-off or restart from macOS (quiesced at the halt, before PE_halt_restart).
    sd=86130a1b U=$D/usb.txt
    both() { grep -qaE -- "$1" "$K" || { [ -s "$U" ] && grep -qaE -- "$1" "$U"; }; }
    needb() { both "$1" || no "$2"; }
    firstb() { { grep -aE -- "$1" "$K"; [ ! -s "$U" ] || grep -aE -- "$1" "$U"; } | head -1; }
    grep -a "^Y700UfsStore: \|^NativeRamBlock: \(store bridge\|Data store state\|Data is volatile\|persistent store\|data-store-lba\|the store\|direct concurrency\|W2 \)\|^Y700Ufs: \(WRITE\|SYNCHRONIZE\)" "$K" | head -30
    if [ -n "$args" ]; then
      [ "$(arg data-persist)" = 2 ] || no "these results are not from a data-persist=2 image"
      if [ $n = w1t2 ]; then [ "$(arg y700-ufs-store-init)" = 1 ] || no "w1t2 is the image with y700-ufs-store-init=1"
      else [ -z "$(arg y700-ufs-store-init)" ] || no "w1t3 is the image without y700-ufs-store-init"; fi
      [ -z "$(arg y700-ufs-store-erase)" ] || no "y700-ufs-store-erase is in the arguments"
    else   # no boot line in the results: the store says what the kernel parsed
      echo "(no boot line in the results: data-persist, init and erase from the store's lines, piano-reset-after from the kernel's)"
      needb "^Y700UfsStore: Data partition: the same \(data-persist=2, write build\)" "these results are not from a data-persist=2 image (no boot line, and the store's own line does not say data-persist=2)"
      if [ $n = w1t2 ]; then needb "^Y700UfsStore: open \(data-persist=2, init[,)]" "w1t2 is the image with y700-ufs-store-init=1 (the store's open line does not say init)"
      else ! both "^Y700UfsStore: open \(data-persist=2, init" || no "w1t3 is the image without y700-ufs-store-init (the store's open line says init)"; fi
      ! both "^Y700UfsStore: open \(.*erase\)" || no "y700-ufs-store-erase was given (the store's open line says erase)"
    fi
    case $1 in w1t3-daily*)   # Codex W2 P1: the daily desk is its own image: no RAM-disk fallback (y700-data-required=1) and Wi-Fi mode 2
      [ -n "$args" ] || no "w1t3-daily needs the image's boot line (log1.txt or args.txt) to see y700-data-required=1 and the Wi-Fi mode"
      [ "$(arg y700-data-required)" = 1 ] && [ "$(arg y700-wifi)" = 8 ] && [ "$(arg y700-wifi-net)" = 2 ] || no "w1t3-daily is the image with y700-data-required=1, y700-wifi=8, y700-wifi-net=2"
      needb "^Y700Wifi: stage 8 " "Y700Wifi did not start stage 8";; esac
    needb "^Y700UfsStore: GPT: primary header CRC [0-9a-f]{8}, backup header at 123871231 CRC [0-9a-f]{8}, backup entries at 123871227, entries CRC [0-9a-f]{8}" "the GPT check did not read both copies"
    needb "^Y700UfsStore: Data partition: the same \(data-persist=2, write build\)" "the Data partition check did not say the same (see its REFUSED line): nothing was written"
    needb "^Y700UfsStore: quiesce armed: 60 s before piano-reset-after, and on the CDC reset" "the quiesce was not armed"
    needb "^NativeRamBlock: store bridge: Y700UfsStoreRW" "NativeRamBlock did not find the write build's store"
    if [ $n = w1t2 ]; then
      needb "^Y700UfsStore: window: blank \(all zero\): header and all 192 bitmap blocks zero" "the window was not all zero (nothing was written: init only makes a store on an all-zero window)"
      needb "^Y700UfsStore: window sealed: LBA 22751232\.\.29042880, blank: NativeRamBlock makes the store" "the window was not sealed to the store's exact range"
      needb "^Y700UfsStore: open \(data-persist=2, init\): read-write" "the store was not opened read-write with init"
      needb "^NativeRamBlock: data-store-lba=22751232: window at LBA 22751232, store new, bound to it" "NativeRamBlock did not make a new store bound to LBA 22751232"
      needb "^NativeRamBlock: Data store state 3 \(.*\), header 1, first LBA 22751232, 6291456 pages, direct 1, seed $sd, store seed -, flags 2, generation 1, present 0" "NativeRamBlock did not report a fresh store (state 3, direct, seed $sd, generation 1)"
    else
      needb "^Y700UfsStore: window: valid store: SHNGDATA v1, 6291456 pages, seed $sd, generation 1, flags 2" "the window does not hold T2's store (seed $sd, generation 1, bound)"
      needb "^Y700UfsStore: window sealed: LBA 22751232\.\.29042880, resuming the store" "the window was not sealed to the store's exact range for a resume"
      needb "^Y700UfsStore: open \(data-persist=2\): read-write" "the store was not opened read-write"
      needb "^NativeRamBlock: data-store-lba=22751232: window at LBA 22751232, store bound to it" "the store is not the one bound to LBA 22751232"
      needb "^NativeRamBlock: Data store state 2 \(.*\), header 0, first LBA 22751232, 6291456 pages, direct 1, seed $sd, store seed $sd, flags 2, generation 1, present [1-9][0-9]*[[:space:]]*$" "NativeRamBlock did not resume T2's store (state 2, direct, seed $sd, present > 0)"
    fi
    ! both "^NativeRamBlock: Data is volatile this boot|^NativeRamBlock: persistent store refused|^NativeRamBlock: the store belongs to seed|^NativeRamBlock: volatile: budget" || no "Data ran on the RAM disk (the store was refused or kept): $(firstb 'Data is volatile|persistent store refused|belongs to seed|volatile: budget')"
    ! both "^Y700UfsStore: (open \(.*\): refused|refused: |write refused before the gate|a read of the header or bitmap differs|quiesce INCOMPLETE|WRITE\(10\) .* failed|SYNCHRONIZE CACHE failed|the shutdown quiesce could not)" || no "a store refusal or a failed command: $(firstb '^Y700UfsStore: .*(refused|differs|INCOMPLETE|failed|could not)')"
    ! both "^Y700Ufs: (WRITE\(10\)|SYNCHRONIZE CACHE\(10\)) failed" || no "a write or flush failed"
    ! both "^Y700Ufs: READ\(10\) lba [0-9]* x[0-9]* failed" || no "a UFS read failed: $(firstb '^Y700Ufs: READ\(10\) lba')"
    ! both "obj_checksum_verify|Container corruption" || no "APFS reported a damaged object on a store boot: $(firstb 'obj_checksum_verify|Container corruption')"
    ! both "panic\(" || no "the kernel panicked"
    if both "^Y700UfsStore: quiesce armed: .*, and at every power-off and restart"; then   # W3's store build: APFS commits before the close, late writes wait
      ! both "tx_flush.*failed|disk[0-9]+: I/O error|tx_enter\(\) failed" || no "APFS saw I/O errors on a W3 store build (the quiesce should leave it none): $(firstb 'tx_flush.*failed|disk[0-9]+: I/O error|tx_enter\(\) failed')"
      grep -ah "^Y700UfsStore: quiesce (.*): file systems\|^Y700UfsStore: after the quiesce\|^Y700UfsStore: Data writes after the quiesce\|^Y700UfsStore: held Data writes" "$K" $([ ! -s "$U" ] || echo "$U") | head -6; fi
    for p in "^Got boot device = .*/Y700 read-only OS Media/" "mount-complete volume Data, requested by" "^exec: pid 1 launchd[[:space:]]*$" "^exec: pid [0-9]+ WindowServer[[:space:]]*$"; do
      needb "$p" "the desktop did not come up: no line '$p' (root from the OS window, Data mounted, launchd, WindowServer)"; done
    end=
    if both "^piano-reset-after: [0-9]* s reached, PSCI SYSTEM_RESET"; then end=timed   # the timed reset: quiesced 60 s before it (WF12: or in the USB console)
      needb "^Y700UfsStore: quiesced \(timed reset in 60 s\): flush ok, window closed \(writes [1-9][0-9]*, syncs [1-9][0-9]*, frozen refusals [0-9]+\)" "the timed quiesce did not end with 'flush ok' (an unclean reset: the next boot may lose the last minute)"
      s=$(firstb '^piano-reset-after: [0-9]+ s reached, PSCI SYSTEM_RESET' | sed 's/^piano-reset-after: \([0-9]*\) s.*/\1/'); want=$(arg piano-reset-after); [ -n "$args" ] || want=$(sed -n 's/^piano-reset-after: reset at \([0-9]*\) s.*/\1/p' "$K" "$U" 2>/dev/null | head -1)
      [ -n "$want" ] && [ "$s" = "$want" ] || no "the timed reset came at $s s, not at piano-reset-after=${want:-?}"
    elif both "^piano-psci-halt: PE_halt_restart\([01]\) "; then end=halt   # W3: a power-off (0) or restart (1) from macOS: quiesced at the halt, before PSCI
      ok=; for f in "$K" "$U"; do [ -s "$f" ] || continue        # in one file, the flush-ok line of the same kind before the halt line
        for k in "power-off 0" "restart 1"; do
          q="^Y700UfsStore: quiesced \(shutdown: ${k% *}[^)]*\): flush ok, window closed \(writes [0-9]+, syncs [1-9][0-9]*, frozen refusals [0-9]+\)"
          Q=$q H="^piano-psci-halt: PE_halt_restart\\(${k#* }\\) " awk '$0 ~ ENVIRON["Q"] { seen = 1 } $0 ~ ENVIRON["H"] && seen { found = 1 } END { exit !found }' "$f" && ok=1; done; done
      [ -n "$ok" ] || no "macOS was powered off or restarted (PE_halt_restart), but the store was not quiesced with 'flush ok' before it (no 'quiesced (shutdown: ...)' line first)"
    else no "the run ended neither with the timed reset nor with a power-off or restart from macOS (the tablet stopped, or somebody held the power button)"; fi
    grep -ah "^Y700UfsStore: quiesced" "$K" $([ ! -s "$U" ] || echo "$U") | tail -1
    if [ $n = w1t2 ]; then eye "Did the desktop come up, and did you save a small file on the Desktop (e.g. w2-t2.txt) at least 2 minutes before the end?"
      echo "PASS: w1t2 (the store was made in LBA 22,751,232..29,042,880 and flushed before the $([ $end = timed ] && echo reset || echo power-off/restart))"
    else eye "Did the desktop come up, and is the file you saved on the Desktop in T2 (or the boot before) still there?"
      echo "PASS: $1 (the store resumed, Data persisted and was flushed before the $([ $end = timed ] && echo reset || echo power-off/restart))"; fi;;
  *) no "there is no rule for this name";; esac; }
[ "${1:-}" = judge ] && { judge "$2" "$3"; exit; }
N=${1:?name of the package}; [ -n "$T" ] || y700_need Y700_TABLET "user@host of the tablet's Linux"; q() { ssh -o BatchMode=yes -o ConnectTimeout=8 "$T" "$@"; }; B=/proc/sys/kernel/random/boot_id
q "cd ~/y700-run/$N && sha256sum --quiet -c SHA256SUMS" || { echo "the tablet cannot be reached, or ~/y700-run/$N is missing or damaged"; exit 1; }
old=$(q cat $B); [ -n "$old" ] || exit 1
# How long it may take: the kernel's own timer (its last value counts), the loading at 3 MB/s at worst, the two boots and Linux.
r=$(q "cd ~/y700-run/$N && [ ! -e BOOT.BIN ] || dd if=BOOT.BIN bs=16 skip=1 count=64 2>/dev/null | tr -d '\\000'" | tr ' ' '\n' | sed -n 's/^piano-reset-after=//p' | tail -1); mb=$(q "du -sm ~/y700-run/$N | cut -f1")
quiet=$((${r:-60} + ${mb:-200} / 3 + 120)); limit=$((quiet + 420)); M=xnu
case $N in speed*) M=speed; quiet=600 limit=1020;; bars*|frame*) echo "Photograph the screen as soon as something is on it, and again a minute later. There is no text on it this time.";; esac
limit=${LIMIT:-$limit}     # LIMIT=SECONDS for a longer wait
read -r -p "The tablet reboots and runs '$N'. Are you beside it? (yes) " a; [ "$a" = yes ] || exit 1
ssh -t "$T" "sudo sh -c 'bash ~$(q whoami)/y700-run/$N/install.sh $M && reboot'"; rc=$?; [ $rc = 0 ] || [ $rc = 255 ] || { echo "nothing was started"; exit 1; }   # 255: the reboot cut the connection
echo "waiting for Linux, at most $((limit / 60)) minutes. The screen may stay as it is for $((quiet / 60 + 1)) minutes; only after that hold the power button until the tablet restarts"
end=$((SECONDS + limit)); while [ $SECONDS -lt $end ]; do sleep 10; new=$(q cat $B 2>/dev/null); [ -n "$new" ] && [ "$new" != "$old" ] && break; new=; done
[ -n "${new:-}" ] || { echo "not back after $((limit / 60)) minutes"; exit 1; }
q '[ -e /boot/efi/y700/run/done ]' || { echo "Linux is back, but the test did not finish both boots"; exit 1; }
D=out/tablet/$N-$(date +%Y%m%d-%H%M%S); mkdir -p "$D"; scp -q "$T:/boot/efi/y700/run/"{log1.txt,log2.txt,retained.bin} "$D/" || { echo "the test ran, but its results could not be copied; they are still in /boot/efi/y700/run on the tablet"; exit 1; }   # braces outside the quotes: scp does not expand them
q "cd ~/y700-run/$N && cat SHA256SUMS" > "$D/SHA256SUMS"; q "cat ~/y700-run/$N/parts.txt 2>/dev/null" > "$D/parts.txt"     # which package it was
judge "$N" "$D"
