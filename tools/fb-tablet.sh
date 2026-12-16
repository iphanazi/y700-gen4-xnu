#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# fb-tablet.sh NAME IMAGE: from the Mac, one whole `fastboot boot` test on the tablet, as done by hand on 2026-12-12/13 (docs/fastboot.md). Somebody
# must be beside the tablet: it asks once on the terminal, then the owner types the tablet's sudo password once.
#   1. tablet (Linux): arm the card to collect the log (package ~/y700-run/fb-collect: install.sh xnu, old results removed, `ran` made), reboot to ABL's fastboot
#   2. build host: wait for the tablet's serial in `fastboot devices` (and no other device), unlocked: yes, then `fastboot boot` of a private copy of IMAGE
#   3. build host: meanwhile copy the USB console (K3, y700-usb-console=1) if the tablet's 1209:7004 appears (tools/usbcap.sh, sent over ssh)
#   4. tablet: wait for Linux with /boot/efi/y700/run/done, copy log2.txt and retained.bin to out/tablet/fb-NAME-TIME/, judge with tools/on-tablet.sh judge
#      (with args.txt, the image's own boot line, W3).
#      A kernel older than kernel/0001's 8 MiB log keeps it in the first 1 MiB: if the whole area holds no kernel log, the first 1 MiB is judged
#      again in out/tablet/fb-NAME-TIME-judge1m/.
# NAME is a rule of tools/on-tablet.sh judge (disk, ufsprobe, ufsgpt, cores2, ...; what follows a "-" is free; bars, frame and speed are refused). IMAGE is the boot image's path on the build host,
# relative to its home or absolute. Only `fastboot devices`, `getvar unlocked`, `boot` and `reboot` are sent, and only to FBSERIAL: nothing is flashed or
# erased. If ABL refuses the image, `fastboot reboot` sends the tablet back through the normal boot.
# FBSERIAL=the tablet's fastboot serial (without it, the serial seen is shown and the owner confirms it). BUILD=ssh arguments of the build host
# (default Y700_FB_BUILD_SSH, else Y700_BUILD_SSH), TABLET=user@host (default Y700_TABLET; tools/local.env.example), PKG=collecting package (default fb-collect), FBWAIT=seconds for
# fastboot to appear (180), LIMIT=seconds for Linux to come back after `fastboot boot` (600), USBSECS=seconds of USB capture (LIMIT), OUT=results (out/tablet).
set -u; cd "$(dirname "$0")/.."
say() { echo "fb-tablet: $*"; }; die() { say "$*"; exit 1; }
N=${1:?NAME (a rule of tools/on-tablet.sh judge)}; I=${2:?IMAGE (boot.img on the build host)}
case "$N" in *[!A-Za-z0-9._-]*|.*|"") die "NAME: only letters, digits, . _ -";; esac
case "$I" in *[!A-Za-z0-9._/-]*|"") die "IMAGE: only letters, digits, . _ - /";; esac
case "${N%%-*}" in bars|frame|speed) die "$N needs the loader's first-boot log (log1.txt), which a fastboot run has not: use tools/on-tablet.sh for it";; esac
P=${PKG:-fb-collect}; case "$P" in *[!A-Za-z0-9._-]*|.*|"") die "PKG: only letters, digits, . _ -";; esac
FBWAIT=${FBWAIT:-180} LIMIT=${LIMIT:-600}; USBSECS=${USBSECS:-$LIMIT}
for v in "$FBWAIT" "$LIMIT" "$USBSECS"; do case "$v" in ""|*[!0-9]*) die "FBWAIT, LIMIT and USBSECS are whole seconds";; esac; done
FBWAIT=$((10#$FBWAIT)) LIMIT=$((10#$LIMIT)) USBSECS=$((10#$USBSECS))     # 08 is eight seconds, not a bad octal number
SER=${FBSERIAL:-}; case "$SER" in *[!A-Za-z0-9]*) die "FBSERIAL: only letters and digits";; esac
. tools/local.sh; T=${TABLET:-${Y700_TABLET:-}} BUILD=${BUILD:-${Y700_FB_BUILD_SSH:-${Y700_BUILD_SSH:-}}}
[ -n "$T" ] || y700_need Y700_TABLET "user@host of the tablet's Linux"; [ -n "$BUILD" ] || y700_need Y700_BUILD_SSH "ssh's arguments for the build host"
want=$(y700_esp loader/install.sh) || exit 1; read -r -a BH <<< "$BUILD"; R=${OUT:-out/tablet}
b() { ssh "${BH[@]}" "$@"; }; t() { ssh -o BatchMode=yes -o ConnectTimeout=8 "$T" "$@"; }; BID=/proc/sys/kernel/random/boot_id; RUN=/boot/efi/y700/run
sha() { if command -v sha256sum >/dev/null; then sha256sum "$@"; else shasum -a 256 "$@"; fi; }
exec 3< "${CONFIRM_TTY:-/dev/tty}" || die "no terminal to ask on"
ask() { local a; read -r -p "$1 (yes) " a <&3 || die "no answer on the terminal; nothing more is done"; [ "$a" = yes ] || die "not confirmed; nothing more is done"; }
# devs: the serials in fastboot on the build host, one per line; fails if fastboot or ssh fails or a line is not "SERIAL<tab>fastboot"
devs() { local o; o=$(b "timeout 20 fastboot devices") || return 1; [ -z "$o" ] || ! grep -vqE '^[A-Za-z0-9]+[[:space:]]+fastboot$' <<< "$o" || return 1; [ -z "$o" ] || awk '{ print $1 }' <<< "$o"; }

# Before anything changes: a private copy of the image, fastboot and no device in it on the build host; the package on the tablet.
W=$(b 'mktemp -d /tmp/fb-tablet.XXXXXXXX') || die "the build host cannot be reached"
case "$W" in /tmp/fb-tablet.*[!A-Za-z0-9./-]*|*/../*) die "odd folder from the build host: $W";; /tmp/fb-tablet.[A-Za-z0-9]*) ;; *) die "odd folder from the build host: $W";; esac
cap=; D=; keep=
usb() { [ -n "$cap" ] || return 0; sleep 2; kill "$cap" 2>/dev/null; wait "$cap" 2>/dev/null; cap=     # usbcap ends by itself when the tablet resets, or after USBSECS
  cat "$D/usbcap.txt"; if b "cat $W/usb.txt" > "$D/usb.txt" 2>/dev/null; then say "USB console: $D/usb.txt ($(($(wc -l < "$D/usb.txt"))) lines)"; else rm -f "$D/usb.txt"; b "[ ! -e $W/usb.txt ]" || { keep=1; say "could not copy the USB console: it stays on the build host in $W"; }; fi; }
finish() { usb; [ -n "$keep" ] || b "rm -rf $W" 2>/dev/null; }; trap finish EXIT     # on every way out, the USB console is kept before the build host's copy goes
img=$(b "[ -f $I ] && cp $I $W/boot.img && cd $W && sha256sum boot.img") || die "no image $I on the build host"
# W3: the image's own boot line (the loader's arguments, as log1.txt's "args:" of a card run), for the judge: a fastboot run has no log1.txt
fa=$(b "LC_ALL=C grep -aom1 'pstore-console=[[:print:]]*' $W/boot.img | head -1") || fa=
b "command -v fastboot >/dev/null" || die "the build host has no fastboot"
d=$(devs) || die "fastboot devices failed on the build host"; [ -z "$d" ] || die "a device is in fastboot already ($(echo $d)): this script starts from the tablet's Linux"
t "cd ~/y700-run/$P && sha256sum --quiet -c SHA256SUMS" || die "the tablet cannot be reached, or ~/y700-run/$P is missing or damaged (tools/to-tablet.sh $P DIR)"
i=$(t "sha256sum < ~/y700-run/$P/install.sh") && [ "${i%% *}" = "$(sha <<< "$want" | cut -d' ' -f1)" ] || die "~/y700-run/$P/install.sh is not this repository's loader/install.sh with your Y700_ESP_UUID (SHA256SUMS does not cover it); make the package again"
old=$(t cat $BID) && [ -n "$old" ] || die "cannot read the tablet's boot ID"
say "image ${img%% *} (copy of $I)${SER:+, tablet serial $SER}"
ask "The tablet reboots into fastboot and starts this image. Are you beside it?"
D=$R/fb-$N-$(date +%Y%m%d-%H%M%S); mkdir -p "$D" || die "cannot make $D"; echo "${img%% *} $I" > "$D/image.txt"; [ -z "$fa" ] || printf '%s\n' "$fa" > "$D/args.txt"

# 1. Arm the card and go to fastboot. install.sh removes the old results and `ran`, and arms (`go`) last; `ran` follows at once, with hang-ups ignored,
# so the next boot collects instead of running the package's BOOT.BIN (were it cut in between, that would be the package's own known test).
# "fb-tablet-armed" is printed when everything but the reboot worked; the reboot then cuts the connection.
ssh -t "$T" "cd ~/y700-run/$P && sudo sh -c 'trap \"\" HUP INT; bash install.sh xnu && touch $RUN/ran && sync && cd $RUN && rm -f retained.bin log1.txt log2.txt done && sync && echo fb-tablet-armed && systemctl reboot --reboot-argument=bootloader'" | tee "$D/arm.txt"
grep -q fb-tablet-armed "$D/arm.txt" || die "the card was not armed (see $D/arm.txt); the tablet was not rebooted by this script"

# 2. The tablet, alone, unlocked; then the image.
say "waiting for fastboot, at most $FBWAIT s"; end=$((SECONDS + FBWAIT)); d=
while [ $SECONDS -lt $end ]; do d=$(devs) || die "fastboot devices failed or gave odd lines on the build host; nothing sent"; [ -n "$d" ] && break; sleep 2; done
[ -n "$d" ] || die "no fastboot device after $FBWAIT s. The card is armed: an ordinary reboot only collects an empty log"
[ $(($(wc -l <<< "$d"))) = 1 ] || die "more than one fastboot device: $(echo $d); nothing sent"
if [ -z "$SER" ]; then ask "The device in fastboot is $d. Is it the tablet? (export FBSERIAL=$d next time)"; SER=$d; fi
[ "$d" = "$SER" ] || die "the device in fastboot is $d, not the tablet $SER; nothing sent"
u=$(b "timeout 20 fastboot -s $SER getvar unlocked 2>&1") && grep -qx "unlocked: yes" <<< "$u" || { b "timeout 20 fastboot -s $SER reboot" >/dev/null 2>&1; die "ABL does not say unlocked: yes ($u); nothing sent, fastboot reboot"; }
b "bash -s -- $W/usb.txt $USBSECS" < tools/usbcap.sh > "$D/usbcap.txt" 2>&1 & cap=$!      # 3. the USB console, in the background, from before the kernel starts
say "fastboot boot on $SER"; b "timeout 120 fastboot -s $SER boot $W/boot.img 2>&1" | tee "$D/fastboot.txt"; rc=${PIPESTATUS[0]}
if [ "$rc" != 0 ] || ! grep -qE "^Booting +OKAY" "$D/fastboot.txt"; then     # still in fastboot: ABL refused it; gone: it may have started, so wait for it
  if d=$(devs); then
    if grep -qx "$SER" <<< "$d"; then b "timeout 20 fastboot -s $SER reboot" >/dev/null 2>&1; die "ABL did not take the image (exit $rc); fastboot reboot: the normal boot collects an empty log"; fi
    say "no clear answer from ABL (exit $rc), and the tablet left fastboot: waiting for it as if the image started"
  else     # cannot tell: a reboot to a device that is not in fastboot only waits until its time limit, so try it and then wait either way
    b "timeout 20 fastboot -s $SER reboot" >/dev/null 2>&1; say "no clear answer from ABL (exit $rc) and fastboot devices failed: sent a reboot in case it is still in fastboot; waiting for Linux"
  fi
fi

# 4. Back in Linux with both boots done, copy and judge.
say "waiting for the tablet's Linux, at most $((LIMIT / 60)) minutes (about 90 s on 2026-12-13); only after that hold the power button"
end=$((SECONDS + LIMIT)); new=
while [ $SECONDS -lt $end ]; do sleep 10; new=$(t cat $BID 2>/dev/null); [ -n "$new" ] && [ "$new" != "$old" ] && break; new=; done
[ -n "$new" ] || die "not back after $((LIMIT / 60)) minutes; results so far in $D"
t "[ -e $RUN/done ]" || die "Linux is back, but run.efi did not collect (no $RUN/done)"
for f in log2.txt retained.bin log1.txt; do scp -q "$T:$RUN/$f" "$D/" 2>/dev/null || [ $f = log1.txt ] || die "cannot copy $f; it is still in $RUN on the tablet"; done
usb
t "cat ~/y700-run/$P/SHA256SUMS" > "$D/SHA256SUMS" 2>/dev/null
judge() { bash tools/on-tablet.sh judge "$N" "$D" | tee "$D/judge.txt"; return "${PIPESTATUS[0]}"; }
judge; rc=$?
if [ $rc != 0 ] && ! grep -q "Darwin Kernel Version" "$D/klog.txt" 2>/dev/null && [ $(($(wc -c < "$D/retained.bin"))) -gt 1048576 ]; then
  say "no kernel log in the 8 MiB area: judging its first 1 MiB (the log layout of kernels before 2026-12-12)"
  J=$D-judge1m; mkdir -p "$J"; cp "$D"/log*.txt "$J/" 2>/dev/null; head -c 1048576 "$D/retained.bin" > "$J/retained.bin"; D=$J
  judge; rc=$?
fi
say "results in $D"; exit $rc
