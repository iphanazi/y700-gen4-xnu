#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# link-desk.sh: task C1, on the build host in an agent's repo/: out/kc-deskgpucpu.bin, desk7's GPU desktop collection (tools/ufs/link-deskufs.sh
# with GPU=1 USB=1: out/kc-deskgpu.bin) plus the CPU level driver Y700CpuPerf. It must be exactly tools/cpuperf/collection-deskgpu-cpuperf.txt
# (= tools/ufs/collection-deskgpu.txt + com.y700.driver.Y700CpuPerf), which tools/mkadt.py --desktop also accepts. Same kexts to keep as
# link-deskufs.sh (read from it), same drivers as its GPU=1 USB=1 case; no other collection is touched. Run after tools/build-kernel.sh,
# tools/build-drivers.sh, drivers/Y700Services/build.sh, drivers/Desktop/build.sh, drivers/Y700Ufs/build.sh, drivers/Y700Usb/build.sh,
# drivers/Y700A830/build.sh and drivers/Y700CpuPerf/build.sh (as link-deskufs.sh GPU=1 USB=1 needs, plus this one).
# TOUCH=1: the touch desktop instead (link-deskufs.sh TOUCH=1 GPU=1 USB=1: out/kc-deskgputouch.bin, plus drivers/Y700Touch/build.sh) plus Y700CpuPerf:
# out/kc-deskgputouchcpu.bin, exactly tools/cpuperf/collection-deskgputouch-cpuperf.txt.
# NET=1 (task N1): the same collection with Y700Usb's network build (out/y700-usb/net/Y700Usb.json: the CDC-NCM controller for
# y700-usb-net=1, IONetworkingFamily as a library, which these lists have) in place of out/y700-usb/Y700Usb.json; the result is
# out/kc-deskgpucpun.bin or out/kc-deskgputouchcpun.bin (the same list), and the collection without the n is not touched.
set -euo pipefail; cd "$(dirname "$0")/../.."
KEEP=$(sed -n 's/^KEEP="\(.*\)"$/\1/p' tools/ufs/link-deskufs.sh); [ -n "$KEEP" ] || { echo "no KEEP= in tools/ufs/link-deskufs.sh"; exit 1; }
case "${TOUCH:-0}" in 0) O=deskgpucpu L=tools/cpuperf/collection-deskgpu-cpuperf.txt T=;;
  1) O=deskgputouchcpu L=tools/cpuperf/collection-deskgputouch-cpuperf.txt T=out/y700-touch/Y700Touch.json;; *) echo "TOUCH is 0 or 1"; exit 1;; esac
case "${NET:-0}" in 0) U=out/y700-usb/Y700Usb.json;; 1) U=out/y700-usb/net/Y700Usb.json O=${O}n;; *) echo "NET is 0 or 1"; exit 1;; esac
N=; for f in out/drivers/NativeGopDisplay.json out/drivers/Y700NullEthernet.json out/drivers/Y700SoftwareAES.json out/drivers/Y700KeyStore.json \
             out/drivers/NativeRamBlock.json out/drivers/Y700Ufs.json $U out/drivers/Y700A830.json $T out/drivers/Y700CpuPerf.json; do
  [ -s "$f" ] || { echo "no $f"; exit 1; }; N="$N $f"; done
s() { for f in out/kc.bin out/kc-graphics.bin out/kc-desktop.bin out/kc-ufs.bin out/kc-deskufs.bin out/kc-deskufsusb.bin out/kc-deskgpu.bin out/kc-deskgputouch.bin out/kc-cpuperf.bin out/kc-deskgpucpu.bin out/kc-deskgputouchcpu.bin out/kc-deskgpucpun.bin out/kc-deskgputouchcpun.bin; do
  sha256sum "$f" 2>/dev/null || echo "absent $f"; done; }
before=$(s | grep -v " out/kc-$O.bin$\|^absent out/kc-$O.bin$")
OUT_NAME=$O KEEP="$KEEP" NATIVE="${N# }" LIST=$L tools/link-collection.sh graphics
[ "$before" = "$(s | grep -v " out/kc-$O.bin$\|^absent out/kc-$O.bin$")" ] || { echo "another collection changed: refusing"; exit 1; }
ls -la out/kc-$O.bin; sha256sum out/kc-$O.bin
