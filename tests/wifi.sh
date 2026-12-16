#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# tests/wifi.sh REF [LIVE_DTB]: task WF host tests. REF is reference A's drivers/soc (onepluspad-2pro-macos@403128f; on the build host
# ~/y700-macos/agents/NAME/port/drivers/soc), read only. Writes nothing but a temporary folder.
#   1. drivers/Y700Wifi/compile.py --self-test on a patched copy of the core: the board header and the source audit against mutations;
#   2. tests/wifi_host.cpp: Y700WifiLevel.h and reference A's level 2/3 sequence with the Y700 board header, in reference A's model;
#   2c. tests/wifi_dp_host.cpp (ASan/UBSan, WF3): the transmit side of the patched WifiDp.h, and its writes against reference A's header;
#       WF5: pdev 0 / PMAC 0, the transmit buffers 128-byte aligned; WF7: the idle ring's place and cookies;
#   2e. tests/wifi_dump_host.cpp (ASan/UBSan, WF5): Y700WifiDump.h's text of a made-up crash dump in 12 segments, and the core's
#       segment count;
#   2d. tests/wifi_wmi_host.cpp (ASan/UBSan, WF7): the WMI commands and the HTT ring set-up byte for byte reference A's, but the
#       initialisation's flags2, which is Linux's;
#   2b. tests/wifi_fw_host.cpp (ASan/UBSan): Y700WifiFirmware.cpp's upload receiver (docs/wifi-macos.md 6.5) and holders' path, made-up firmware;
#   3. with LIVE_DTB (the build host's inputs/y700-live.dtb): tools/wifi/wificheck.py --selftest, the live tree and altered copies.
set -euo pipefail; cd "$(dirname "$0")/.."; R=${1:?REF: reference A drivers/soc}; [ -f "$R/wifi/PianoWifi/PianoWifi.cpp" ] || { echo "no $R/wifi"; exit 1; }
PY=${PY:-python3}; "$PY" -c 'import tomllib' 2>/dev/null || PY=/opt/homebrew/bin/python3
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
mkdir -p "$T/core/PianoWifi" "$T/gen" && for f in PianoWifi.cpp WifiDp.h WifiAssoc.h WifiHtt.h WifiLink.h WifiCe.h WifiWlfw.h WifiSta.h WifiHw.h WifiAssocSnapshot.h; do cp "$R/wifi/PianoWifi/$f" "$T/core/PianoWifi/"; done && chmod u+w "$T/core/PianoWifi/"*
patch -s -d "$T/core" -p1 --fuzz=0 -i "$PWD/drivers/Y700Wifi/core.patch"
PYTHONDONTWRITEBYTECODE=1 "$PY" drivers/Y700Wifi/compile.py --self-test "$T/core/PianoWifi/PianoWifi.cpp"
rm "$T/core/PianoWifi/WifiHw.h" "$T/core/PianoWifi/WifiAssocSnapshot.h"   # WF12: for the audit only; the tests below mix this folder with REF's headers
PYTHONDONTWRITEBYTECODE=1 "$PY" -c 'import sys, tomllib; sys.dont_write_bytecode = True; sys.path.insert(0, "drivers/Y700Wifi"); import compile as c
open(sys.argv[1], "w").write(c.board_header(tomllib.load(open("data/y700-wifi-board.toml", "rb"))))' "$T/gen/ErhaiWifiBoard.h"
CH=; [ -z "${2:-}" ] || CH=$(PYTHONDONTWRITEBYTECODE=1 "$PY" -c 'import sys, struct; sys.dont_write_bytecode = True; sys.path.insert(0, "tools/wifi"); import wificheck
print(",".join(f"{v:#x}ull" for v in struct.unpack("<16Q", wificheck.chosen_value(open(sys.argv[1], "rb").read()))))' "$2")
${CXX:-clang++} -std=c++20 -O1 -Wall -Wextra -Werror ${CH:+"-DWIFI_CHOSEN=$CH"} -I"$T/gen" -Idrivers/Y700Wifi -I"$R/wifi/PianoWifi" -I"$R/wifi/PianoWifi/tests" \
  -I"$R/wifi/include" -I"$R/power/include" tests/wifi_host.cpp -o "$T/wifi_host"
${CXX:-clang++} -std=c++20 -O1 -g -fsanitize=address,undefined -Wall -Wextra -Werror -Wno-keyword-macro -Itests/wifi_fw_stub -Idrivers/Y700Wifi \
  -I"$R/wifi/PianoWifi" tests/wifi_fw_host.cpp -o "$T/wifi_fw_host"
for m in "" holders holders-bad; do "$T/wifi_fw_host" $m; done
"$T/wifi_host"
# 2c. WF3: the transmit side (docs/wifi-plan.md section 11), against the patched WifiDp.h; then the register writes and the first descriptor
#     against reference A's own header: exactly the bank value (0x4a04 -> 0x204) and the descriptor's cookie field (0 -> 1) differ.
for v in patched reference; do I=-DWIFI_DP_REFERENCE; [ $v = reference ] || I=-I"$T/core/PianoWifi"
  ${CXX:-clang++} -std=c++20 -O1 -g -fsanitize=address,undefined -Wall -Wextra -Werror -I"$T/gen" $I -Idrivers/Y700Wifi -I"$R/wifi/PianoWifi" -I"$R/wifi/include" \
    tests/wifi_dp_host.cpp -o "$T/wifi_dp_$v"; done
"$T/wifi_dp_patched"; "$T/wifi_dp_patched" --shadow
"$T/wifi_dp_patched" --dump > "$T/dp_patched.txt"; "$T/wifi_dp_reference" --dump > "$T/dp_reference.txt"
# WF7 (section 15): the idle link ring is programmed second, so the writes are compared as multisets here, and in order
# without the idle ring's ten (R0 0xa34d3c-0xa34d70, R2 0xa370b8/bc); its link cookies are never 0 (the "idle" lines)
d=$(diff <(sort "$T/dp_reference.txt") <(sort "$T/dp_patched.txt") | grep '^[<>]' || true)
idle='^write 00a34d[3-7][0-9a-f] |^write 00a370b[8c] '
do=$(diff <(grep -Ev "$idle" "$T/dp_reference.txt" | grep -v '^idle ') <(grep -Ev "$idle" "$T/dp_patched.txt" | grep -v '^idle ') | grep '^[<>]' || true)
# WF5 (section 13): the radio is pdev 0 / PMAC 0, so only the bank and the cookie differ (m1b's writes exactly)
want=$(printf '%s\n' "< write 00a4408c 00004a04" "< desc 1 00000501" "> write 00a4408c 00000204" "> desc 1 00001501" \
  "< idle 0 00000101" "< idle 1 00001101" "< idle 2 00002101" "< idle 3 00003101" "< idle last 07ffe101" \
  "> idle 0 80000101" "> idle 1 80001101" "> idle 2 80002101" "> idle 3 80003101" "> idle last ffe1e101")
wanto=$(printf '%s\n' "< write 00a4408c 00004a04" "< desc 1 00000501" "> write 00a4408c 00000204" "> desc 1 00001501")
[ "$(sort <<< "$d")" = "$(sort <<< "$want")" ] && [ "$(sort <<< "$do")" = "$(sort <<< "$wanto")" ] || { echo "FAIL wifi_dp_host: the writes or the descriptor differ from reference A's beyond the bank, the cookies and the idle ring's place:"; echo "$d"; echo "$do"; exit 1; }
[ "$(grep '^write ' "$T/dp_patched.txt" | awk -v re="$idle" '$0 ~ re {printf "%d ", NR}')" = "1 2 3 4 5 6 7 8 9 " ] && \
  [ "$(grep -E "$idle" "$T/dp_patched.txt")" = "$(grep -E "$idle" "$T/dp_reference.txt")" ] || { echo "FAIL wifi_dp_host: the idle ring is not the first ring programmed, or its writes not in reference A's order (WF7; Codex WF7 round 2 P2)"; exit 1; }
# WF6 (section 14): with the shadow registers exactly two writes move, nothing else: the idle ring's head (0xfffe) to Linux's SHADOW[19]
# 0x948 and the first TCL head (8) to SHADOW[12] 0x92c; every set-up write (heads and tails 0 included) stays where it was.
"$T/wifi_dp_patched" --dump --shadow > "$T/dp_shadow.txt"
d6=$(diff "$T/dp_patched.txt" "$T/dp_shadow.txt" | grep '^[<>]' || true)
want6=$(printf '%s\n' "< write 00a370b8 0000fffe" "> write 00000948 0000fffe" "< write 00a46000 00000008" "> write 0000092c 00000008")
[ "$(sort <<< "$d6")" = "$(sort <<< "$want6")" ] || { echo "FAIL wifi_dp_host --shadow: the writes differ beyond the two pointer updates:"; echo "$d6"; exit 1; }
echo "wifi_dp_host --shadow: the same $(grep -c '^write ' "$T/dp_shadow.txt") writes but the idle ring's head (0xa370b8 -> shadow 0x948, 0xfffe) and the TCL head (0xa46000 -> 0x92c) (WF6)"
echo "wifi_dp_host: $(grep -c '^write ' "$T/dp_patched.txt") register writes, the same addresses and values as reference A's but the bank (0x4a04 -> 0x204); the descriptor differs only in its cookie (0 -> 1): radio 0x0001 and PMAC 0 as reference A's (WF5); WF7: the idle ring's 9 writes first, its link cookies never 0"
# 2d. WF7: the WMI commands and the HTT ring set-up, from the whole patched core and from reference A's: the same bytes but flags2
mkdir -p "$T/wmi" && cp -R "$R/wifi/PianoWifi" "$T/wmi/" && chmod -R u+w "$T/wmi" && patch -s -d "$T/wmi" -p1 --fuzz=0 -i "$PWD/drivers/Y700Wifi/core.patch"
for v in patched reference; do I=$R/wifi/PianoWifi; [ $v = reference ] || I=$T/wmi/PianoWifi
  ${CXX:-clang++} -std=c++20 -O1 -g -fsanitize=address,undefined -Wall -Wextra -Werror -I"$T/gen" -I"$I" -Idrivers/Y700Wifi -I"$R/wifi/include" \
    tests/wifi_wmi_host.cpp -o "$T/wifi_wmi_$v"; "$T/wifi_wmi_$v" > "$T/wmi_$v.txt"; done
d=$(diff "$T/wmi_reference.txt" "$T/wmi_patched.txt" | grep '^[<>]' || true)
[ "$d" = "$(printf '%s\n' "< init resource configuration word 67 00040200" "> init resource configuration word 67 00040220")" ] \
  || { echo "FAIL wifi_wmi_host: the commands differ from reference A's beyond flags2:"; echo "$d"; exit 1; }
echo "wifi_wmi_host: $(wc -l < "$T/wmi_patched.txt" | tr -d ' ') words: the virtual device's creation, start and up, the peer's association and the ring set-up are reference A's byte for byte, the initialisation but for flags2 (0x40200 -> 0x40220, Linux's)"
# 2e. WF5: the crash dump's text (Y700WifiDump.h) over reference A's segments
${CXX:-clang++} -std=c++20 -O1 -g -fsanitize=address,undefined -Wall -Wextra -Werror -I"$T/gen" -Idrivers/Y700Wifi -I"$R/wifi/PianoWifi" -I"$R/wifi/include" \
  tests/wifi_dump_host.cpp -o "$T/wifi_dump_host"
"$T/wifi_dump_host"
${CXX:-clang++} -std=c++20 -O1 -g -fsanitize=address,undefined -Wall -Wextra -Werror -Wno-keyword-macro -Itests/wifi_fw_stub -Idrivers/Y700Wifi \
  -I"$R/wifi/PianoWifi" tests/wifi_fw_host.cpp -o "$T/wifi_fw_host"
for m in "" holders holders-bad; do "$T/wifi_fw_host" $m; done
# 2f. WF11 (docs/status/wf11.md): WPA3. The crypto and SAE against published vectors (802.11-2020 J.10) and the AKM 6/8 handshake
#     against a model authenticator; the patched WifiSta.h's hooks (the AKM per access point, PMF, our RSN element, SAE through the join
#     machine, WPA2's association request reference A's byte for byte); the patched Apple80211 ASSOCIATE parser (drivers/Y700WifiNet).
${CXX:-clang++} -std=c++20 -O1 -g -fsanitize=address,undefined -Wall -Wextra -Werror -Idrivers/Y700Wifi -I"$R/wifi/PianoWifi" tests/wifi_sae_host.cpp -o "$T/wifi_sae_host"
"$T/wifi_sae_host"
mkdir -p "$T/full" && cp -R "$R/wifi/PianoWifi" "$T/full/" && chmod -R u+w "$T/full" && patch -s -d "$T/full" -p1 --fuzz=0 -i "$PWD/drivers/Y700Wifi/core.patch"
patch -s -d "$T/full" -p1 --fuzz=0 -i "$PWD/tests/wifi_refa_4763145_tests.patch"   # WF12: reference A's tests of the scan for a name (its own two files)
${CXX:-clang++} -std=c++20 -O1 -g -fsanitize=address,undefined -Wall -Wextra -Werror -I"$T/gen" -I"$T/full/PianoWifi" -Idrivers/Y700Wifi \
  -I"$R/wifi/include" tests/wifi_sta_sae_host.cpp -o "$T/wifi_sta_sae_host"
"$T/wifi_sta_sae_host"
mkdir -p "$T/net" && cp -R "$R/wifi/PianoWifi" "$T/net/" && chmod -R u+w "$T/net" && patch -s -d "$T/net" -p1 --fuzz=0 -i "$PWD/drivers/Y700WifiNet/net.patch" && patch -s -d "$T/net" -p1 --fuzz=0 -i "$PWD/tests/wifi_refa_4763145_tests.patch"
${CXX:-clang++} -std=c++20 -O1 -g -fsanitize=address,undefined -Wall -Wextra -Werror -I"$T/gen" -I"$T/net/PianoWifi" -I"$R/wifi/include" tests/wifi_assoc_host.cpp -o "$T/wifi_assoc_host"
"$T/wifi_assoc_host"
${CXX:-clang++} -std=c++20 -O1 -w -I"$T/gen" -I"$T/full/PianoWifi" -Idrivers/Y700Wifi -I"$R/wifi/include" -I"$R/power/include" \
  "$T/full/PianoWifi/tests/sta_host.cpp" -o "$T/sta_host"
"$T/sta_host" | tail -1   # reference A's join machine tests on the patched WifiSta.h
${CXX:-clang++} -std=c++20 -O1 -w -I"$T/gen" -I"$T/net/PianoWifi" -Idrivers/Y700Wifi -I"$R/wifi/include" "$T/net/PianoWifi/tests/apple80211_host.cpp" -o "$T/apple80211_host"
"$T/apple80211_host" | tail -1   # reference A's Apple80211 tests on the patched WifiApple80211.h
# 2g. WF12 (docs/status/wf12.md): the A-MSDU's frames, protected management frames both ways, the association comeback and the protected
#     deauthentication through the join machine, DHCP seen, HT at 20 MHz (reference A's own tests above cover the scan for a name)
${CXX:-clang++} -std=c++20 -O1 -g -fsanitize=address,undefined -Wall -Wextra -Werror -I"$T/gen" -I"$T/full/PianoWifi" -Idrivers/Y700Wifi \
  -I"$R/wifi/include" tests/wifi_wf12_host.cpp -o "$T/wifi_wf12_host"
"$T/wifi_wf12_host"
[ -z "${2:-}" ] || PYTHONDONTWRITEBYTECODE=1 "$PY" tools/wifi/wificheck.py --selftest "$2"
