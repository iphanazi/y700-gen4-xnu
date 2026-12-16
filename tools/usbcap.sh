#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# usbcap.sh OUT SECONDS: on the build host, waits for the tablet's USB console (USB 1209:7004, K3's y700-usb-console=1) and copies it to OUT until
# SECONDS have passed or the device goes away (the timed reset). Only a /dev/ttyACM* whose USB device is 1209:7004 counts, and only if exactly one is;
# the only thing it changes is that port's line settings (raw, no echo). tools/fb-tablet.sh runs it over ssh (`bash -s`): no copy on the build host.
# ported from build host ~/y700-macos/agents/merge/usbcap/cap.sh (2026-12-13), changed: the USB identity is checked in sysfs instead of taking any
# /dev/ttyACM*; Y700DEV=FILE names the device instead (the rehearsal uses a plain file).
out=${1:?OUT}; secs=${2:-240}; case "$secs" in ""|*[!0-9]*) echo "usbcap: SECONDS"; exit 1;; esac; secs=$((10#$secs)); end=$((SECONDS + secs)); dev=
ours() { local s; s=$(readlink -f "/sys/class/tty/${1##*/}/device") || return 1; s=${s%/*}       # the interface's parent is the USB device
  [ "$(cat "$s/idVendor" 2>/dev/null):$(cat "$s/idProduct" 2>/dev/null)" = 1209:7004 ]; }
while [ $SECONDS -lt $end ]; do
  if [ -n "${Y700DEV:-}" ]; then [ -e "$Y700DEV" ] && dev=$Y700DEV && break
  else m=; for d in /dev/ttyACM*; do [ -c "$d" ] && ours "$d" && m="$m $d"; done
    set -- $m; [ $# -gt 1 ] && { echo "usbcap: more than one 1209:7004 console:$m; none taken"; exit 1; }; [ $# = 1 ] && dev=$1 && break; fi
  sleep 0.5
done
[ -n "$dev" ] || { echo "usbcap: no USB console appeared in $secs s"; exit 1; }
echo "usbcap: device $dev at +$SECONDS s"
left=$((end - SECONDS)); [ $left -gt 0 ] || left=1     # the deadline covers opening the port too
timeout "$left" sh -c 'stty -F "$1" raw -echo 115200 2>/dev/null; exec cat "$1"' sh "$dev" > "$out"; rc=$?
case $rc in 0) why="the device went away";; 124) why="time was up";; *) why="cat ended with exit $rc";; esac      # the reset ends the copy with an error too
echo "usbcap: captured $(wc -c < "$out") bytes ($why)"; [ -s "$out" ]
