#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# S1 (tools/desktop/usbnet.py): the run-time fallback for the USB Ethernet address. Started by the LaunchDaemon com.y700.usbnet as root.
# usbnet.sh [MAC [ADDRESS [MASK [ROUTER]]]]: every 10 s, finds the interface with MAC (Y700Usb's NCM function, Y700UsbNet: 02:59:37:30:30:02 by default, N1) and,
# if it lacks ADDRESS, adds it as an alias (ifconfig, beside whatever configd set: the preferences' Manual service on en1, or a DHCP service
# configd made itself if the interface got another name) and turns on IPv6 link-local (ipconfig set IF automatic-v6) if it has no fe80::.
# Then, if there is no default route at all, adds one via ROUTER (the NAT at the other end of the cable, 172.16.43.2; desk-7s2). Normally configd has made it
# already, from the service's Router. DNS servers come only from the preferences' service: this script does not set any.
# Prints on the console only when something changes.
MAC=${1:-02:59:37:30:30:02}; ADDR=${2:-172.16.43.1}; MASK=${3:-255.255.255.0}; ROUTER=${4-172.16.43.2}
last=
say() { [ "$*" = "$last" ] || echo "Y700USBNET $(/bin/date +%T) $*"; last=$*; }
while :; do
  ifn=$(/sbin/ifconfig -a | /usr/bin/awk -v m="$MAC" '/^[^[:space:]]/ {n=$1; sub(/:$/, "", n)} $1 == "ether" && tolower($2) == m {print n; exit}')
  if [ -z "$ifn" ]; then
    say "no interface with MAC $MAC yet"
  else
    info=$(/sbin/ifconfig "$ifn")
    if ! echo "$info" | /usr/bin/head -1 | /usr/bin/grep -q '<UP'; then
      /sbin/ifconfig "$ifn" up && say "$ifn: brought up" || say "$ifn: ifconfig up failed"
    elif ! echo "$info" | /usr/bin/grep -q "inet $ADDR "; then
      if /sbin/ifconfig "$ifn" inet "$ADDR" netmask "$MASK" alias; then say "$ifn: added $ADDR/$MASK"; else say "$ifn: adding $ADDR failed"; fi
    elif ! echo "$info" | /usr/bin/grep -q "inet6 fe80:"; then
      /usr/sbin/ipconfig set "$ifn" automatic-v6 && say "$ifn: IPv6 automatic" || say "$ifn: ipconfig set automatic-v6 failed"
    elif [ -n "$ROUTER" ] && ! /sbin/route -n get default >/dev/null 2>&1; then
      /sbin/route -n add default "$ROUTER" >/dev/null && say "$ifn: added default route via $ROUTER" || say "$ifn: adding default route via $ROUTER failed"
    else
      say "$ifn: $(echo "$info" | /usr/bin/awk '$1 == "inet" || $1 == "inet6" {printf "%s %s ", $1, $2}')"
    fi
  fi
  /bin/sleep 10
done
