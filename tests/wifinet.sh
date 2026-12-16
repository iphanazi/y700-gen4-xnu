#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# wifinet.sh (task WM, on the Mac, after tools/wifi/userland.py): host tests of the macOS side of the Wi-Fi path (docs/wifi-macos.md).
#  1. reference A's net-side host tests, unchanged, built against the fetched reference tree with Y700's board header (WF's board_header):
#     apple80211_host (the Apple80211 request layouts and answers), net_host (the 802.1X port's messages, EAPOL wrapping, the frame queue,
#     the keys' order), profile_host, user_control_host, iouc_host;
#  2. drivers/Y700WifiNet/compile.py --self-test on net.patch applied to that tree (the source audit and its mutations);
#  3. the join profile: tools/wifi/profile.py writes the IEEE 802.11 J.4 vector (name "IEEE", passphrase "password") and reference A's C
#     parser reads back exactly the published PMK; bad inputs, a group bssid, a file inside the repository and one with mode 644 are refused;
#  4. piano-wifi-supplicant --self-test (PBKDF2 and RFC 3394 vectors, a whole four-way handshake and a group rekey against a model);
#  5. y700-wifi-firmware --check on made-up files, and its upload protocol against a model (tests/wifi_firmware_host.c);
#     the setup script's syntax and the launchd plists;
#  7. y700-wifi-ifname against this Mac's own registry (the interface found through its provider's class).
set -euo pipefail; cd "$(dirname "$0")/.."; export PYTHONDONTWRITEBYTECODE=1
PY=$(command -v python3.14 || command -v python3.13 || command -v python3.12); W=${WORK:-$HOME/.cache/y700-wm/userland}; R=$W/ref-wifi
[ -d "$R/PianoWifi" ] || { echo "no $R: run tools/wifi/userland.py first"; exit 1; }
T=$(mktemp -d "${TMPDIR:-/tmp}/wifinet.XXXXXX"); trap 'rm -rf "$T"' EXIT
"$PY" -I -c 'import runpy, sys, tomllib; m = runpy.run_path(sys.argv[1]); open(sys.argv[3], "w").write(m["board_header"](tomllib.load(open(sys.argv[2], "rb"))))' \
  drivers/Y700Wifi/compile.py data/y700-wifi-board.toml "$T/ErhaiWifiBoard.h"
for t in apple80211_host net_host profile_host user_control_host iouc_host; do
  clang++ -std=c++20 -O1 -w -I"$T" -I"$R/PianoWifi" -I"$R/include" "$R/PianoWifi/tests/$t.cpp" -o "$T/$t"
  "$T/$t" > "$T/$t.out" 2>&1 || { tail -20 "$T/$t.out"; echo "FAIL $t"; exit 1; }
  echo "ok   reference A $t: $(tail -1 "$T/$t.out")"
done
mkdir "$T/net" && cp -R "$R/PianoWifi" "$T/net/" && (cd "$T/net" && patch -p1 --fuzz=0 -s -i "$OLDPWD/drivers/Y700WifiNet/net.patch")
"$PY" -I drivers/Y700WifiNet/compile.py --self-test "$T/net"
clang -O1 -Wall -Wextra -I"$R/PianoWifi" tests/wifi_profile_host.c -o "$T/profile"
J4=f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e
mkdir -m 700 "$T/p"
"$PY" -I tools/wifi/profile.py make --out "$T/p/ok" --from-fd 3 3< <(printf 'IEEE\npassword\n') | sed 's#'"$T"'#T#'
"$T/profile" "$T/p/ok" ok 4 "$J4"
for bad in 'IEEE\nshort' 'IEEE\npass\001word' '123456789012345678901234567890123\npassword' '\npassword'; do
  if "$PY" -I tools/wifi/profile.py make --out "$T/p/bad" --from-fd 3 3< <(printf "$bad\n") > "$T/bad.out"; then echo "FAIL profile.py accepted a bad input"; exit 1; fi
  echo "ok   profile.py $(head -1 "$T/bad.out")"
done
printf 'ssid=IEEE\nsecurity=wpa2-psk\npsk=password' > "$T/p/nonl"; "$T/profile" "$T/p/nonl" refused
printf 'ssid=IEEE\nsecurity=wep\n' > "$T/p/wep"; "$T/profile" "$T/p/wep" refused
printf 'ssid=IEEE\nsecurity=wpa2-psk\npsk=%s\nbssid=01:00:5e:00:00:01\n' "$J4" > "$T/p/mc"; chmod 600 "$T/p/mc"; "$T/profile" "$T/p/mc" refused
if "$PY" -I tools/wifi/profile.py check "$T/p/mc" > "$T/c.out"; then echo "FAIL profile.py accepted a group bssid"; exit 1; fi; echo "ok   profile.py check: $(cat "$T/c.out")"
if "$PY" -I tools/wifi/profile.py make --out tools/wifi/x --from-fd 3 3< <(printf 'IEEE\npassword\n') > "$T/c.out" || [ -e tools/wifi/x ]; then echo "FAIL a profile inside the repository"; exit 1; fi; echo "ok   profile.py make: $(cat "$T/c.out" | sed 's#.*refused#refused#')"
chmod 644 "$T/p/ok"; if "$PY" -I tools/wifi/profile.py check "$T/p/ok" > "$T/c.out"; then echo "FAIL a mode-644 profile passed"; exit 1; fi; echo "ok   profile.py check: $(cat "$T/c.out" | sed 's#'"$T"'#T#')"
S=$W/root/usr/local/libexec/piano-wifi-supplicant
if [ -x "$S" ]; then "$S" --self-test > "$T/s.out" 2>&1 && grep -q 'PASS: 0 failure' "$T/s.out" || { tail "$T/s.out"; echo "FAIL supplicant"; exit 1; }
  echo "ok   piano-wifi-supplicant --self-test: $(grep -c '^  ok' "$T/s.out") checks"; else echo "--   no $S (userland.py not run)"; fi
# 5. y700-wifi-firmware --check on made-up files (no vendor firmware here): a table of three, amss20.bin among them; one byte changed,
#    a wrong size, a missing file and a symlink are refused.
mkdir "$T/fw" "$T/fwinc"; head -c 3000000 /dev/urandom > "$T/fw/amss20.bin"; head -c 4096 /dev/urandom > "$T/fw/regdb.bin"; printf 'x' > "$T/fw/qdss.cfg"
for f in amss20.bin regdb.bin qdss.cfg; do printf '{"%s", %s, "%s"},\n' "$f" "$(stat -f %z "$T/fw/$f")" "$(shasum -a 256 "$T/fw/$f" | cut -c1-64)"; done > "$T/fwinc/WifiFiles.inc"
clang -O1 -Wall -Wextra -Werror -DDIR_PATH="\"$T/fw/\"" -I"$T/fwinc" tools/wifi/y700-wifi-firmware.c -framework CoreFoundation -framework IOKit -o "$T/fwup"
"$T/fwup" --check 2> "$T/fw.out" || { cat "$T/fw.out"; echo "FAIL y700-wifi-firmware --check on good files"; exit 1; }
cp "$T/fw/regdb.bin" "$T/regdb.keep"
fwbad() { if "$T/fwup" --check 2> "$T/fw.out"; then echo "FAIL y700-wifi-firmware accepted $1"; exit 1; fi; echo "ok   y700-wifi-firmware --check refuses $1: $(sed 's#'"$T"'#T#' "$T/fw.out" | head -1)"; cp "$T/regdb.keep" "$T/fw/regdb.bin"; }
"$PY" -I -c 'import sys; p = sys.argv[1]; b = bytearray(open(p, "rb").read()); b[100] ^= 1; open(p, "wb").write(b)' "$T/fw/regdb.bin"; fwbad "a changed byte"
printf 'y' >> "$T/fw/regdb.bin"; fwbad "a wrong size"
rm "$T/fw/regdb.bin"; fwbad "a missing file"
rm "$T/fw/regdb.bin"; ln -s "$T/regdb.keep" "$T/fw/regdb.bin"; if "$T/fwup" --check 2> /dev/null; then echo "FAIL y700-wifi-firmware followed a symlink"; exit 1; fi; rm "$T/fw/regdb.bin"; cp "$T/regdb.keep" "$T/fw/regdb.bin"
echo "ok   y700-wifi-firmware --check: good files pass, a symlink is refused"
# 6. the upload protocol against a model of IORegistryEntrySetCFProperties (tests/wifi_firmware_host.c includes the uploader's source)
head -c 6000000 /dev/urandom > "$T/fw/amss20.bin"
for f in amss20.bin regdb.bin qdss.cfg; do printf '{"%s", %s, "%s"},\n' "$f" "$(stat -f %z "$T/fw/$f")" "$(shasum -a 256 "$T/fw/$f" | cut -c1-64)"; done > "$T/fwinc/WifiFiles.inc"
clang -O1 -Wall -Wextra -Werror -DDIR_PATH="\"$T/fw/\"" -I"$T/fwinc" -Itools/wifi tests/wifi_firmware_host.c -framework CoreFoundation -framework IOKit -o "$T/fwhost"
"$T/fwhost"
# 7. y700-wifi-ifname (WM3): the interface found through its provider's class, not by matching the unregistered controller. On this
#    Mac's own registry: with the class IOEthernetController it must print the BSD name of a real en<N> (ifconfig lists it), with a class
#    nobody has it prints nothing and exits 1, and answering/adopted exit 1 when the provider is not the menu's class.
clang -O1 -Wall -Wextra -Werror -DY700_WIFI_CONTROLLER='"IOEthernetController"' -DY700_WIFI_MENU_CONTROLLER='"Y700NoSuchClass"' \
  tools/wifi/y700-wifi-ifname.c -framework CoreFoundation -framework IOKit -o "$T/ifn"
clang -O1 -Wall -Wextra -Werror -DY700_WIFI_CONTROLLER='"Y700NoSuchClass"' tools/wifi/y700-wifi-ifname.c -framework CoreFoundation -framework IOKit -o "$T/ifn0"
clang -O1 -Wall -Wextra -Werror tools/wifi/y700-wifi-ifname.c -framework CoreFoundation -framework IOKit -o "$T/ifnreal"
if n=$("$T/ifn"); then ifconfig -l | tr ' ' '\n' | grep -qx "$n" || { echo "FAIL y700-wifi-ifname printed $n, not an interface"; exit 1; }
  echo "ok   y700-wifi-ifname: an IOEthernetController's interface found through its provider ($n)"
else ioreg -r -c IOEthernetInterface -d 1 | grep -q '"BSD Name" = "en' && { echo "FAIL y700-wifi-ifname found no IOEthernetController interface"; exit 1; }
  echo "--   y700-wifi-ifname: this Mac has no Ethernet-like interface to find"; fi
if out=$("$T/ifn0") || [ -n "$out" ]; then echo "FAIL y700-wifi-ifname found a class nobody has"; exit 1; fi
if "$T/ifn" answering || "$T/ifn" adopted > "$T/ad.out" || [ -s "$T/ad.out" ]; then echo "FAIL y700-wifi-ifname answered for a provider that is not the menu's class"; exit 1; fi
if out=$("$T/ifnreal") || [ -n "$out" ] || "$T/ifnreal" answering; then echo "FAIL y700-wifi-ifname found PianoWifi on a Mac"; exit 1; fi
echo "ok   y700-wifi-ifname: nothing for a missing class or a non-menu provider (exit 1, no output)"
sh -n tools/wifi/y700-wifi-setup.sh && echo "ok   y700-wifi-setup.sh syntax"
for p in tools/wifi/*.plist; do plutil -lint -s "$p"; done && echo "ok   launchd plists"
echo "ALL WIFINET HOST TESTS PASSED"
