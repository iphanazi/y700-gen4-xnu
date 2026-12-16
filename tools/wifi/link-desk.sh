#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# link-desk.sh: task WM, on the build host in an agent's repo/: out/kc-deskwifi.bin, desk7m's collection (tools/cpuperf/link-desk.sh with
# TOUCH=1 NET=1: out/kc-deskgputouchcpun.bin) plus Y700WifiNet: WF's Wi-Fi core (Y700Wifi's objects, unchanged) and WM's macOS side
# (PianoWifiEthernet and PianoWifi80211, docs/wifi-macos.md) as one kext (drivers/Y700WifiNet/compile.py says why). It must be exactly
# tools/wifi/collection-deskwifi.txt (= tools/cpuperf/collection-deskgputouch-cpuperf.txt + com.y700.driver.Y700WifiNet + WF's eight firmware
# holders com.y700.driver.Y700WifiFw0..7, which the core names as libraries and reads through IOResources), which tools/mkadt.py
# --desktop also accepts. Inert without boot arguments: the core without y700-wifi=N (and, in WF's stage 1-3 build, beside y700-gpu-stage it
# runs at most the read-only survey), the macOS side without y700-wifi-net=1|2 and without the resource PianoWifiLink (level 6 and up).
# Run after the drivers of link-desk.sh TOUCH=1 NET=1 (agents/k5g/build.sh's list), drivers/Y700Wifi/build.sh and drivers/Y700WifiNet/build.sh.
# No other collection is touched.
set -euo pipefail; cd "$(dirname "$0")/../.."
KEEP=$(sed -n 's/^KEEP="\(.*\)"$/\1/p' tools/ufs/link-deskufs.sh); [ -n "$KEEP" ] || { echo "no KEEP= in tools/ufs/link-deskufs.sh"; exit 1; }
# FW=0: without WF's firmware holders (the desk collection has no __TEXT gap for their 1 MiB parts: "Y700WifiFw6: no room"), with
# out/y700-wifi-net/nofw/Y700WifiNet.json: out/kc-deskwifinofw.bin, exactly tools/wifi/collection-deskwifi-nofw.txt. Its core serves no
# firmware (stage 4 cannot begin); the macOS side and the user space are the same.
case "${FW:-1}" in 1) O=deskwifi L=tools/wifi/collection-deskwifi.txt H=$(for n in 0 1 2 3 4 5 6 7; do printf "out/y700-wifi/Y700WifiFw%s.json " $n; done) J=out/y700-wifi-net/Y700WifiNet.json;;
  0) O=deskwifinofw L=tools/wifi/collection-deskwifi-nofw.txt H= J=out/y700-wifi-net/nofw/Y700WifiNet.json;; *) echo "FW is 0 or 1"; exit 1;; esac
N=; for f in out/drivers/NativeGopDisplay.json out/drivers/Y700NullEthernet.json out/drivers/Y700SoftwareAES.json out/drivers/Y700KeyStore.json \
             out/drivers/NativeRamBlock.json out/drivers/Y700Ufs.json out/y700-usb/net/Y700Usb.json out/drivers/Y700A830.json out/y700-touch/Y700Touch.json \
             out/drivers/Y700CpuPerf.json $H$J; do
  [ -s "$f" ] || { echo "no $f"; exit 1; }; N="$N $f"; done
s() { for f in out/kc*.bin; do sha256sum "$f"; done | grep -v " out/kc-$O.bin$" || true; }
before=$(s)
OUT_NAME=$O KEEP="$KEEP" NATIVE="${N# }" LIST=$L tools/link-collection.sh graphics
[ "$before" = "$(s)" ] || { echo "another collection changed: refusing"; exit 1; }
ls -la out/kc-$O.bin; sha256sum out/kc-$O.bin
