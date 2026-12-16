#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# y700-wifi-diag.sh (task WF9, docs/status/wf9.md): the LaunchDaemon com.y700.wifi-diag, as root, once at load. Does nothing without
# y700-wifi-net=2 (the Wi-Fi menu path). What the menu's side of the path sees, on the console (the USB live log), lines "Y700WIFIDIAG":
#  - from the moment the Wi-Fi interface has its BSD name: every 60 s, 11 times, the processes of the menu path (airportd, WiFiAgent,
#    ControlCenter, locationd), WiFiAgent's launchd state in the owner's GUI domain and whether it is disabled there, the interface's
#    hardware port, power and network service (WiFiAgent refuses to scan while "network service is inactive"), the key names (never the
#    values) of configd's AirPort state, and how many networks CoreWLAN's clients get (system_profiler's "Other Local Wi-Fi Networks",
#    counted, never listed);
#  - WiFiAgent's and ControlCenter's log events from a fixed list of phrases (each printed as the phrase alone, with a pid where the phrase
#    names one), and counts of every other line of WiFiAgent, ControlCenter and airportd's errors (log stream, 12 minutes, at most 300 lines);
#  - once, 60 s after the name: WiFiAgent started in the GUI domain (launchctl kickstart) if it is not running then.
# Privacy (Codex WF9 round 1): no log text is passed through, only the listed phrases and numbers; system_profiler is read only for the
# card's own fields (before its network sections) and the number of networks; every console line is printed with printf '%s' (no escape
# interpretation) and refused whole if it still has an ssid/psk/passphrase/password word or a MAC-like address. Every probe is time-limited.
PATH=/usr/bin:/bin:/usr/sbin:/sbin
mode=$(sysctl -n kern.bootargs | tr ' ' '\n' | sed -n 's/^y700-wifi-net=//p' | tail -1)
[ "$mode" = 2 ] || exit 0
emit() {   # one console line, refused if it could carry a name, a key or an address
  case "$1" in *[Ss][Ss][Ii][Dd]*|*[Pp][Ss][Kk]*|*[Pp]assphrase*|*[Pp]assword*) return;; esac
  printf '%s\n' "$1" | grep -qE '([0-9a-fA-F]{1,2}[:-]){5}[0-9a-fA-F]{1,2}|[0-9a-fA-F]{12}' && return
  printf '%s\n' "$1" | cut -c1-300 > /dev/console 2> /dev/null
}
say() { emit "Y700WIFIDIAG $*"; }
# tmo SECONDS COMMAND...: the command's output, the command stopped after SECONDS (its own pid only)
# (the watcher's output goes to /dev/null: inside $(...) it would hold the pipe open until its sleep ends)
tmo() { s=$1; shift; "$@" & p=$!; ( sleep "$s"; kill "$p" ) > /dev/null 2>&1 & w=$!; wait "$p"; r=$?; kill "$w" 2> /dev/null; return $r; }
pids() { p=$(pgrep -x "$1" | tr '\n' ',' | sed 's/,$//'); echo "${p:--}"; }
say "started (mode 2): waiting for the Wi-Fi interface's BSD name"
i=0 ifn=
while [ $i -lt 150 ]; do ifn=$(tmo 10 /usr/local/libexec/y700-wifi-ifname 2> /dev/null); [ -n "$ifn" ] && break; sleep 5; i=$((i + 1)); done
case "$ifn" in en[0-9]|en[0-9][0-9]) ;; *) say "no Wi-Fi interface after 750 s: nothing to look at"; exit 0;; esac
say "interface $ifn after about $((i * 5)) s"
# Log events: the stream ends by itself (--timeout), or at the line cap (awk exits, log stops on its next write)
( /usr/bin/log stream --timeout 12m --style compact --level info --predicate 'process == "WiFiAgent" OR (process == "ControlCenter" AND composedMessage CONTAINS[c] "wifi") OR (process == "airportd" AND (messageType == error OR messageType == fault))' 2> /dev/null |
  awk -v cap=300 '
    BEGIN { n = split("START SCANNING request|STOP SCANNING request|QUERY CACHED SCAN RESULTS request|ADDED XPC CONNECTION|INVALIDATED XPC CONNECTION|INTERRUPTED XPC CONNECTION|MISSING ENTITLEMENT|FAILED to create CWWiFiUIProxyXPCConnection|XPCListener started|Updated scanning state to|Scan not allowed, network service is inactive|Scan not allowed, power is OFF|Scan not allowed, running hostap mode|Scan not allowed, running monitor mode|No scan results found|WiFi menu will appear|WiFi menu did disappear|CWWiFiUIProxyClient connection interrupted|CWWiFiUIProxyClient connection invalidated|CWWiFiClient connection interrupted|CWWiFiClient connection invalidated", ph, "|") }
    /^Filtering|^Timestamp/ { next }
    { proc = $4; sub(/\[.*/, "", proc); if (proc !~ /^(WiFiAgent|ControlCenter|airportd)$/) proc = "other"
      hit = ""
      if (proc != "airportd") for (k = 1; k <= n; k++) if (index($0, ph[k])) { hit = ph[k]; break }
      if (hit == "") { other[proc]++; if (++unlisted % 200 == 0) { out("counts: WiFiAgent " other["WiFiAgent"]+0 ", ControlCenter " other["ControlCenter"]+0 ", airportd errors " other["airportd"]+0 " (text not shown)") } next }
      extra = ""
      if (match($0, /pid[ =]+[0-9]+/)) { extra = substr($0, RSTART, RLENGTH); gsub(/[^0-9]/, "", extra); extra = " pid " extra }
      if (hit == "Updated scanning state to" && match($0, /state to -?[0-9]+/)) extra = " " substr($0, RSTART + 9, RLENGTH - 9)
      out(proc ": " hit extra) }
    END { out("end: WiFiAgent " other["WiFiAgent"]+0 ", ControlCenter " other["ControlCenter"]+0 ", airportd errors " other["airportd"]+0 " other line(s) (text not shown)") }
    function out(s) { if (++lines > cap) { if (lines == cap + 1) { print "the line cap reached"; fflush() } exit } print s; fflush() }' |
  while IFS= read -r l; do emit "Y700WIFIDIAG log: $l"; done ) &
uid=$(id -u y700 2> /dev/null || echo 501)
snap() {
  say "snap $1: airportd $(pids airportd) WiFiAgent $(pids WiFiAgent) ControlCenter $(pids ControlCenter) locationd $(pids locationd) loginwindow $(pids loginwindow)"
  st=$(tmo 10 launchctl print "gui/$uid/com.apple.wifi.WiFiAgent" 2>&1 | awk '/^\tstate = |^\tpid = |last exit code|^\tjob state = /{gsub(/^[ \t]+/, ""); printf "%s; ", $0}')
  dis=$(tmo 10 launchctl print-disabled "gui/$uid" 2>&1 | awk '/com.apple.wifi.WiFiAgent/{print $NF; exit}')
  say "snap $1: gui/$uid WiFiAgent: ${st:-not loaded}; disabled: ${dis:-not listed}"
  port=$(tmo 20 networksetup -listallhardwareports 2> /dev/null | awk -v d="Device: $ifn" '/^Hardware Port: /{p=substr($0, 16)} $0 == d {print p; exit}')
  svc=$(tmo 20 networksetup -listnetworkserviceorder 2> /dev/null | awk -v d="Device: $ifn)" '/^\([0-9*]+\) /{n=$0} index($0, d){print n; exit}')
  pw=$(tmo 20 networksetup -getairportpower "$ifn" 2>&1 | head -1)
  say "snap $1: hardware port [${port:-none}], service [${svc:-none}], $pw"
  keys=$(tmo 10 sh -c "printf 'show State:/Network/Interface/%s/AirPort\\n' $ifn | scutil" 2>&1 | awk -F' : ' 'NF > 1 {k=$1; gsub(/^[ \t]+/, "", k); if (tolower(k) ~ /ssid/) h++; else l = l k ", "} END{printf "%d name/address key(s) not shown; %s", h, l}')
  say "snap $1: configd AirPort state keys: ${keys:-none}"
  sp=$(tmo 60 system_profiler SPAirPortDataType 2> /dev/null)
  n=$(printf '%s\n' "$sp" | awk '/^ +Other Local Wi-Fi Networks:$/{o=1; next} /^        [a-z]+[0-9]+:$/{o=0} o && /^ +PHY Mode:/{c++} END{print c+0}')
  # the card's own fields only: exactly ten spaces deep under this interface, before its network sections (a network named "Status: x"
  # is a section header deeper than that)
  f=$(printf '%s\n' "$sp" | awk -v d="        $ifn:" '$0 == d {o=1; next} /^        [a-z]+[0-9]+:$/{o=0} /^          [A-Za-z].*Network.*:$/{o=0}
        o && /^          (Status|Country Code|Supported PHY Modes|Card Type): / {sub(/^ +/, ""); printf "%s; ", substr($0, 1, 60)}')
  say "snap $1: system_profiler: other networks listed: $n; ${f:-no card fields for $ifn}"
}
sleep 30
snap 1
sleep 30
if [ "$(pids WiFiAgent)" = - ]; then
  out=$(tmo 20 launchctl kickstart "gui/$uid/com.apple.wifi.WiFiAgent" 2>&1); rc=$?
  say "WiFiAgent is not running 60 s after the interface: launchctl kickstart gui/$uid/com.apple.wifi.WiFiAgent -> rc $rc $(printf '%s' "$out" | head -1)"
fi
k=2
while [ $k -le 11 ]; do snap $k; sleep 60; k=$((k + 1)); done
say "done"
