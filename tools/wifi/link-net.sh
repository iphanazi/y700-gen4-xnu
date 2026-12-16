#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# link-net.sh: task WM, on the build host in an agent's repo/: out/kc-wifinet.bin, WF's ladder collection (tools/wifi/link.sh: base, HID, Y700Usb,
# the core and its eight firmware holders) with Y700WifiNet in place of Y700Wifi (the core's objects unchanged plus PianoWifiEthernet and
# PianoWifi80211) and IONetworkingFamily for them. For a memory-disk image like WF's wifi4l with y700-wifi-net=1: at level 6 the core
# publishes PianoWifiLink and PianoWifiEthernet must attach its interface with the scan list (no macOS user space on that disk).
# It must be exactly tools/wifi/collection-wifinet.txt. Run after drivers/Y700Usb/build.sh, drivers/Y700Wifi/build.sh, drivers/Y700WifiNet/build.sh.
set -euo pipefail; cd "$(dirname "$0")/../.."
for f in out/y700-usb/Y700Usb.json out/y700-wifi-net/Y700WifiNet.json out/y700-wifi/Y700WifiFw7.json; do [ -s "$f" ] || { echo "no $f: build it first"; exit 1; }; done
KEEP="$(sed -n 's/^KEEP="\(.*\)" \\$/\1/p' tools/wifi/link.sh) com.apple.iokit.IONetworkingFamily"; [ "${KEEP% *}" != "" ] || { echo "no KEEP in tools/wifi/link.sh"; exit 1; }
s() { for f in out/kc*.bin; do sha256sum "$f"; done | grep -v " out/kc-wifinet.bin$" || true; }
before=$(s)
OUT_NAME=wifinet KEEP="$KEEP" NATIVE="out/y700-usb/Y700Usb.json $(for n in 0 1 2 3 4 5 6 7; do printf "out/y700-wifi/Y700WifiFw%s.json " $n; done)out/y700-wifi-net/Y700WifiNet.json" \
  LIST=tools/wifi/collection-wifinet.txt tools/link-collection.sh
[ "$before" = "$(s)" ] || { echo "another collection changed: refusing"; exit 1; }
ls -la out/kc-wifinet.bin; sha256sum out/kc-wifinet.bin
