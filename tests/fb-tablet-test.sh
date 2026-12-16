#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# fb-tablet-test.sh: rehearses tools/fb-tablet.sh with a tablet and a build host that are folders. ssh runs the command here: for the tablet with its
# paths led into $V, for the build host in $H with a fastboot stand-in that plays ABL (devices, getvar, boot, reboot). `fastboot boot` also plays the
# kernel and the second boot: it leaves a USB console (a plain file), retained.bin, log2.txt and done, and changes the boot ID. Contacts nobody.
# It runs a copy of the repository's tools in a temporary folder, whose loader/install.sh is the stand-in the tablet's package holds; results stay there.
set -u; cd "$(dirname "$0")/.."; W=$(mktemp -d) && [ -d "$W" ] || { echo "no temporary folder"; exit 1; }; trap 'rm -rf "$W"' EXIT; bad=0 count=0
mkdir -p "$W/repo/loader"; cp -r tools "$W/repo/"; Q=$W/repo
export PYTHONDONTWRITEBYTECODE=1 V=$W/tablet H=$W/build S=$W/state; mkdir -p "$W/bin" "$V/home/y700-run/fb-collect" "$V/run" "$H/out" "$S"
export Y700_LOCAL_ENV=/dev/null Y700_ESP_UUID=1234-ABCD TABLET=nobody@tablet BUILD="-o BatchMode=yes builder@build" Y700DEV=$V/usbdev FBWAIT=3 LIMIT=3 USBSECS=5 FBSERIAL=SER1 CONFIRM_TTY=$W/answer OUT=$W/repo/out/tablet

cat > "$W/encode.py" <<'P'     # kernel log on stdin -> retained.bin of 8 MiB; "legacy": the 1 MiB layout of before 2026-12-12 at its start, the rest noise as on the tablet
import random, sys; sys.path.insert(0, 'tools'); import logdec as l
off, n, sz, head = (l.LEGACY[1:] if sys.argv[2:] else (l.OFF, l.N, l.SZ, l.HEAD))
text = sys.stdin.buffer.read(); c = bytearray(sz); c[:min(head, len(text))] = text[:head]
for i, b in enumerate(text[head:]): c[head + i % (sz - head)] = b
m = bytearray(l.KEEP_SIZE); random.seed(7)
if sys.argv[2:]: m = bytearray(random.getrandbits(8) for _ in range(l.KEEP_SIZE))
for i in range(n): m[off + i * sz:off + (i + 1) * sz] = bytes(x ^ 255 for x in c) if i & 1 else bytes(c)
open(sys.argv[1], 'wb').write(m)
P
GOOD="Darwin Kernel Version 25.5.0: made up
Y700 init: children ran on CPUs 0, 1 in all
Y700 init: ALL STEPS DONE
piano-reset-after: 60 s reached, PSCI SYSTEM_RESET"

# macOS has no timeout(1); the build host (Linux) does. A stand-in for the rehearsal only: runs the command, ignores the limit.
command -v timeout >/dev/null || { printf '#!/bin/bash\nshift; exec "$@"\n' > "$W/bin/timeout"; chmod +x "$W/bin/timeout"; }
cat > "$W/bin/ssh" <<'P'
#!/bin/bash
while :; do case "$1" in -o|-J) shift 2;; -t) shift;; *) h=$1; shift; break;; esac; done; c=$*; echo "$h: $c" >> "$S/calls"
if [ "$h" = nobody@tablet ]; then
  [ ! -e "$S/tablet-down" ] || exit 255
  c=${c//\/proc\/sys\/kernel\/random\/boot_id/$V/boot_id}; c=${c//\/boot\/efi\/y700\/run/$V/run}; cd "$V/home" && HOME=$V/home exec sh -c "$c"
fi
cd "$H" && HOME=$H exec bash -c "$c"
P
cat > "$W/bin/scp" <<'P'
#!/bin/bash
for a; do case "$a" in -q) ;; *:*) f+=("$V/run/${a##*/}");; *) f+=("$a");; esac; done; exec cp "${f[@]}"
P
cat > "$W/bin/fastboot" <<'P'
#!/bin/bash
if [ "$1" = -s ]; then [ "$2" = SER1 ] || { echo "fastboot to $2" >> "$S/wrong"; exit 1; }; shift 2; echo "fastboot -s SER1 $*" >> "$S/calls"; else echo "fastboot $*" >> "$S/calls"; fi
[ -z "${FAKE_FBERR:-}" ] || { echo "fastboot: usb error" >&2; exit 1; }
[ -z "${FAKE_DEVFAIL_AFTER_BOOT:-}" ] || [ "$1" != devices ] || [ ! -e "$S/booted" ] || { echo "fastboot: usb error" >&2; exit 1; }
case "$1" in
devices) [ "$(cat "$S/abl" 2>/dev/null)" = fastboot ] || exit 0; printf '%s\tfastboot\n' "${FAKE_SERIAL:-SER1}"; [ -z "${FAKE_TWO:-}" ] || printf 'SER2\tfastboot\n';;
getvar) echo "unlocked: ${FAKE_UNLOCKED:-yes}" >&2; echo "Finished. Total time: 0.001s" >&2;;
reboot) echo none > "$S/abl"; echo "Rebooting OKAY";;
boot) [ -f "$2" ] || { echo "cannot load '$2'"; exit 1; }; echo "Sending 'boot.img' (28696 KB)  OKAY [  0.12s]"
  [ -z "${FAKE_REFUSE:-}" ] || { echo "Booting  FAILED (remote: 'Failed to load/authenticate boot image')"; exit 1; }
  [ -z "${FAKE_CUT:-}" ] || { echo none > "$S/abl"; FAKE_CUT= "$0" -s SER1 boot "$2" > /dev/null; echo "Booting  FAILED (Status read failed (No such device))"; exit 1; }
  echo "Booting  OKAY [ 10.20s]"; echo "Finished. Total time: 10.40s"; echo none > "$S/abl"; touch "$S/booted"
  printf 'Y700 USB console: Darwin Kernel Version made up\nalive\n' > "$Y700DEV"
  [ -z "${FAKE_LOST:-}" ] || exit 0
  cp "$S/retained.bin" "$V/run/retained.bin"; printf 'second boot, mode xnu\ncollected\ndone marker ok\n' > "$V/run/log2.txt"; echo x > "$V/run/done"; echo two > "$V/boot_id";;
*) exit 1;; esac
P
printf '#!/bin/sh\nexec "$@"\n' > "$W/bin/sudo"; printf '#!/bin/sh\nexit 0\n' > "$W/bin/sleep"
printf '#!/bin/sh\necho "systemctl $*" >> "$S/calls"; [ -n "${FAKE_NOFB:-}" ] || echo fastboot > "$S/abl"\n' > "$W/bin/systemctl"; chmod +x "$W/bin/"*; export PATH=$W/bin:$PATH
R=$V/home/y700-run/fb-collect; printf '#!/bin/sh\necho "$1" > "$S/mode"\n' > "$R/install.sh"; cp "$R/install.sh" "$Q/loader/install.sh"
echo "run.efi" > "$R/run.efi"; (cd "$R" && sha256sum run.efi > SHA256SUMS)          # as loader/package.sh: install.sh is not in the list
mkdir -p "$H/img"; echo "a boot image" > "$H/img/boot.img"

# case WANT-EXIT PATTERN TITLE: one run from a fresh tablet and build host, answering yes (ANSWER= to change it).
case_() { count=$((count + 1)); rm -rf "$Q/out" "$S"/*; printf '%s\n' "${ANSWER-yes}" "${ANSWER2-yes}" > "$W/answer"; rm -f "$V/run/"* "$V/usbdev"; echo one > "$V/boot_id"; touch "$V/run/log1.txt" "$V/run/done"
  python3 "$W/encode.py" "$S/retained.bin" ${LEGACY:-} <<< "${LOG:-$GOOD}"
  o=$(bash "$Q/tools/fb-tablet.sh" disk-selftest "${IMG:-img/boot.img}" 2>&1 < /dev/null); rc=$?
  [ ! -e "$S/wrong" ] || { echo "FAIL $3: fastboot was sent to another device: $(cat "$S/wrong")"; bad=1; }
  [ $rc = "$1" ] && grep -q -- "$2" <<< "$o" && echo "ok   $3" || { echo "FAIL $3 (exit $rc, wanted $1 and: $2)"; echo "$o" | tail -12; bad=1; }; }
called() { grep -qF -- "$1" "$S/calls" 2>/dev/null; }
check() { "$@" || { echo "FAIL   ... and then: $*"; bad=1; }; }

case_ 0 "^PASS: disk" "whole run: arm, fastboot, boot, USB console, collect, judge"
check called "trap \"\" HUP INT; bash install.sh xnu && touch /boot/efi/y700/run/ran && sync && cd /boot/efi/y700/run && rm -f retained.bin log1.txt log2.txt done && sync && echo fb-tablet-armed && systemctl reboot --reboot-argument=bootloader"; check test -e "$V/run/ran"
check grep -qx xnu "$S/mode"; check called "fastboot -s SER1 getvar unlocked"; check called "fastboot -s SER1 boot /tmp/fb-tablet."
D=$(ls -d "$Q"/out/tablet/fb-disk-selftest-* | head -1); check grep -q "Booting  OKAY" "$D/fastboot.txt"; check grep -q "^alive" "$D/usb.txt"; check grep -q "img/boot.img" "$D/image.txt"
f=$(grep -o '/tmp/fb-tablet\.[A-Za-z0-9]*/boot.img' "$S/calls" | head -1); check test -n "$f"; check test ! -e "${f%/boot.img}"     # its folder on the build host is gone
check grep -q "^PASS" "$D/judge.txt"; check test ! -e "$D/log1.txt"      # the old log1.txt was removed before the run, so none was collected
check test ! -e "$D/args.txt"      # W3: an image without a boot line gives no args.txt
printf 'junk\000pstore-console=0xaff800000 piano-reset-after=60 y700-made-up=1\000more\n' > "$H/img/args.img"
IMG=img/args.img case_ 0 "^PASS: disk" "W3: the image's own boot line is kept as args.txt for the judge"
D=$(ls -d "$Q"/out/tablet/fb-disk-selftest-* | head -1); check grep -qx "pstore-console=0xaff800000 piano-reset-after=60 y700-made-up=1" "$D/args.txt"

LEGACY=legacy case_ 0 "judging its first 1 MiB" "an older kernel: the 1 MiB layout is judged again"; check grep -q "^PASS: disk" <<< "$o"
check test -e "$(ls -d "$Q"/out/tablet/fb-disk-selftest-*-judge1m)/retained.bin"
LOG="Darwin Kernel Version 25.5.0: made up
panic(cpu 0 caller 0x0): made up" case_ 1 "the kernel panicked" "a kernel that panics is not passed"; check called "SER1 boot "
check bash -c '! grep -q "judging its first 1 MiB" <<< "$0"' "$o"     # it had a kernel log, so no second judging

ANSWER=no case_ 1 "" "stops without a yes"; check sh -c "! grep -q systemctl '$S/calls'"
IMG=img/none.img case_ 1 "no image img/none.img" "no image on the build host: nothing happens"; check sh -c "! grep -q systemctl '$S/calls'"
IMG='img/x;reboot' case_ 1 "IMAGE: only" "a strange image name is refused"
cp "$R/install.sh" "$W/install.sh"; echo x >> "$R/run.efi"; case_ 1 "missing or damaged" "a damaged package: nothing happens"; check sh -c "! grep -q systemctl '$S/calls'"; (cd "$R" && sha256sum run.efi > SHA256SUMS)
echo "echo x" >> "$R/install.sh"; case_ 1 "is not this repository's loader/install.sh with" "another install.sh than the repository's: nothing happens"; check sh -c "! grep -q systemctl '$S/calls'"; cp "$W/install.sh" "$R/install.sh"
ANSWER= case_ 1 "not confirmed" "an empty answer"; printf '' > /dev/null
count=$((count + 1)); rm -rf "$S"/*; : > "$W/answer"; o=$(bash "$Q/tools/fb-tablet.sh" disk-selftest img/boot.img 2>&1 < /dev/null); rc=$?
[ $rc = 1 ] && grep -q "no answer on the terminal" <<< "$o" && ! called systemctl && echo "ok   no answer at all (end of input)" || { echo "FAIL end of input (exit $rc)"; bad=1; }
FAKE_SERIAL=OTHER9 case_ 1 "not the tablet SER1" "another device in fastboot: nothing sent"; check sh -c "! grep -q 'SER1 boot ' '$S/calls'"
FAKE_SERIAL='SER1;reboot' case_ 1 "odd lines" "a strange line from fastboot devices: nothing sent"; check sh -c "! grep -q 'SER1 boot ' '$S/calls'"
FBSERIAL= case_ 0 "fastboot boot on SER1" "no FBSERIAL: the owner confirms the serial seen"
FBSERIAL= ANSWER2=no case_ 1 "not confirmed" "no FBSERIAL, the owner says the device seen is not the tablet"; check called systemctl; check sh -c "! grep -q 'SER1 ' '$S/calls'"
FAKE_FBERR=1 case_ 1 "fastboot devices failed" "fastboot fails on the build host: nothing happens"; check sh -c "! grep -q systemctl '$S/calls'"
LIMIT=x case_ 1 "whole seconds" "a strange LIMIT"; FBWAIT=08 LIMIT=09 case_ 0 "^PASS: disk" "times with a leading zero (not octal)"
FAKE_NOFB=1 case_ 1 "no fastboot device after" "the tablet never reaches fastboot"; check sh -c "! grep -q 'SER1 boot ' '$S/calls'"
FAKE_TWO=1 case_ 1 "more than one fastboot device" "two devices in fastboot: nothing sent"; check sh -c "! grep -q 'SER1 boot ' '$S/calls'"
FAKE_UNLOCKED=no case_ 1 "does not say unlocked: yes" "a locked bootloader: nothing sent, back to the normal boot"; check sh -c "! grep -q 'SER1 boot ' '$S/calls'"; check called "fastboot -s SER1 reboot"
FAKE_REFUSE=1 case_ 1 "ABL did not take the image" "ABL refuses the image: fastboot reboot"; check called "fastboot -s SER1 reboot"
FAKE_LOST=1 case_ 1 "not back after" "the tablet never comes back"; check grep -q "^alive" "$(ls -d "$Q"/out/tablet/fb-disk-selftest-* | head -1)/usb.txt"     # the USB console is kept on the way out
FAKE_CUT=1 FAKE_DEVFAIL_AFTER_BOOT=1 case_ 0 "fastboot devices failed: sent a reboot" "the answer to boot is lost and fastboot devices fails: a bounded reboot, then collected"; check grep -q "^PASS: disk" <<< "$o"; check called "builder@build: timeout 20 fastboot -s SER1 reboot"
FAKE_CUT=1 case_ 0 "waiting for it as if the image started" "the answer to fastboot boot is lost, but the tablet left fastboot: collected"; check grep -q "^PASS: disk" <<< "$o"; check sh -c "! grep -q 'SER1 reboot' '$S/calls'"
count=$((count + 1)); rm -rf "$S"/*; echo yes > "$W/answer"; o=$(bash "$Q/tools/fb-tablet.sh" frame-1 img/boot.img 2>&1 < /dev/null); rc=$?
[ $rc = 1 ] && grep -q "needs the loader's first-boot log" <<< "$o" && [ ! -e "$S/calls" ] && echo "ok   frame (needs log1.txt) is refused before anything" || { echo "FAIL frame refused (exit $rc)"; echo "$o" | tail -3; bad=1; }
count=$((count + 1)); rm -f "$S/calls"; echo fastboot > "$S/abl"; echo yes > "$W/answer"; o=$(bash "$Q/tools/fb-tablet.sh" disk-selftest img/boot.img 2>&1 < /dev/null); rc=$?
[ $rc = 1 ] && grep -q "in fastboot already" <<< "$o" && ! called systemctl && echo "ok   a device already in fastboot: nothing happens" || { echo "FAIL already in fastboot (exit $rc)"; echo "$o" | tail -4; bad=1; }
[ $bad = 0 ] && echo "all passed ($count cases)"; exit $bad
