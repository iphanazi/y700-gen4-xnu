#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# y700-wifi-setup.sh (task WM, docs/wifi-macos.md): the LaunchDaemon com.y700.wifi-setup, as root, once at load. Does nothing without
# y700-wifi-net=1 (the Ethernet-like path) or y700-wifi-net=2 (the Wi-Fi menu path) on the boot line.
#  1. The join profile: /Library/Y700/wifi/profile (the owner's file, root 600, made on the Mac by tools/wifi/profile.py) is copied to
#     /private/var/db/piano-wifi/profile (directory root 700, file root 600), where Y700Wifi's level 7 and piano-wifi-supplicant read it.
#  2. The jobs in /Library/Y700/wifi/LaunchDaemons: y700-wifi-firmware first when the seed has the firmware (/Library/Firmware/Y700Wifi:
#     the upload to a core without its holder kexts, docs/wifi-macos.md section 6.5), then piano-wifi-supplicant (both modes); with
#     y700-wifi-net=2 also piano-wifi-controls, piano-wifi-join and piano-airportd-kick.
#  3. DHCP on the Wi-Fi interface once it has a BSD name: its network service (made with networksetup if there is none, enabled if it
#     is disabled), or ipconfig; then waits for a lease from a DHCP server (not a self-assigned 169.254 address).
# Console lines start with Y700WIFI. Never printed: the profile's contents or size, the network's name, a passphrase or a key. The
# interface's name comes from y700-wifi-ifname, never from ioreg, whose output (the scan list) would pass through fd 1 (stderr-log).
PATH=/usr/bin:/bin:/usr/sbin:/sbin
say() { echo "Y700WIFI $*" > /dev/console 2> /dev/null; echo "Y700WIFI $*"; }
mode=$(sysctl -n kern.bootargs | tr ' ' '\n' | sed -n 's/^y700-wifi-net=//p' | tail -1)
case "$mode" in 1|2) ;; *) exit 0 ;; esac
src=/Library/Y700/wifi/profile dir=/private/var/db/piano-wifi
if [ -f "$src" ]; then
  umask 077
  if mkdir -p "$dir" && chown root:wheel "$dir" && chmod 700 "$dir" && cp "$src" "$dir/.profile.new" && chown root:wheel "$dir/.profile.new" &&
     chmod 600 "$dir/.profile.new" && mv -f "$dir/.profile.new" "$dir/profile"; then say "profile: installed for Y700Wifi and the supplicant"
  else say "profile: could not be installed"; fi
else
  say "profile: none in the seed (mode $mode: the Wi-Fi menu, or a file placed by hand)"
fi
jobs=com.unixnu.piano-wifi-supplicant
[ "$mode" = 2 ] && jobs="$jobs com.unixnu.piano-wifi-controls com.unixnu.piano-wifi-join com.unixnu.piano-airportd-kick"
if [ -f /Library/Firmware/Y700Wifi/amss20.bin ]; then jobs="com.y700.wifi-firmware $jobs"; else say "firmware: none in the seed (the core's holder kexts, or no scan)"; fi
for j in $jobs; do
  p=/Library/Y700/wifi/LaunchDaemons/$j.plist
  if [ ! -f "$p" ]; then say "job $j: missing"; continue; fi
  if launchctl bootstrap system "$p" 2> /dev/null; then say "job $j: started"; else say "job $j: not started (loaded already?)"; fi
done
i=0 ifn=
while [ $i -lt 120 ]; do ifn=$(/usr/local/libexec/y700-wifi-ifname); [ -n "$ifn" ] && break; sleep 5; i=$((i + 1)); done
if [ -z "$ifn" ]; then say "no Wi-Fi interface after 600 s (Y700Wifi below level 6, or y700-wifi-net without Y700WifiNet)"; exit 0; fi
say "interface $ifn (after about $((i * 5)) s; configd names a new interface once IOKit is quiet, or at its own time-out)"
networksetup -detectnewhardware > /dev/null 2>&1
# The service of the interface: "(N) Name" or "(*) Name" (disabled), then "(Hardware Port: ..., Device: enN)".
service() { networksetup -listnetworkserviceorder | awk -v d="Device: $1)" '/^\([0-9*]+\) /{n=$0; sub(/^\([0-9*]+\) /, "", n)} index($0, d){print n; exit}'; }
svc=$(service "$ifn")
if [ -z "$svc" ]; then
  port=$(networksetup -listallhardwareports | awk -v d="Device: $ifn" '/^Hardware Port: /{p=substr($0, 16)} $0 == d {print p; exit}')
  [ -n "$port" ] && networksetup -createnetworkservice "Y700 Wi-Fi" "$port" > /dev/null 2>&1 && svc=$(service "$ifn")
fi
[ -n "$svc" ] && networksetup -setnetworkserviceenabled "$svc" on > /dev/null 2>&1
if [ -n "$svc" ] && networksetup -setdhcp "$svc" > /dev/null 2>&1; then say "DHCP: through the network service of $ifn"
elif ipconfig set "$ifn" DHCP; then say "DHCP: ipconfig on $ifn (no network service)"
else say "DHCP: refused on $ifn"; exit 0; fi
i=0
while [ $i -lt 120 ]; do
  a=$(ipconfig getifaddr "$ifn" 2> /dev/null)
  server=$(ipconfig getoption "$ifn" server_identifier 2> /dev/null)
  case "$a" in ""|169.254.*) ;; *) if [ -n "$server" ]; then say "DHCP: $ifn has $a from a DHCP server"; exit 0; fi ;; esac
  sleep 5; i=$((i + 1))
done
say "DHCP: no address on $ifn after 600 s (the port authorized? see the piano-wifi-supplicant lines)"
