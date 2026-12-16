#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# link-store.sh KIND STORE: task W1 (docs/w1-ufs-data.md section 2), on the build host in an agent's repo/. The persistent Data store's collections:
# an existing collection with Y700Ufs replaced by Y700UfsStoreRO or Y700UfsStoreRW, and NativeRamBlock built without its "no store" stub and
# linked against that store build (drivers/Desktop: NativeRamBlockStoreRO/RW, same bundle). The store build comes first in the native list, so
# that NativeRamBlock's native_ufs_store_* calls resolve to it. Each result must be exactly its list; no other collection is touched.
#   KIND desk   (emulator) K4's desktop collection (tools/ufs/link-deskufs.sh): out/kc-deskstore{ro,rw}.bin, tools/ufs/collection-deskufs-store{ro,rw}.txt
#   KIND tablet (tablet)   desk7m3's (tools/cpuperf/link-desk.sh TOUCH=1 NET=1: Y700Usb's network build): out/kc-tabstore{ro,rw}.bin,
#                          tools/ufs/collection-deskgputouch-cpuperf-store{ro,rw}.txt (the same bundles: the network build keeps Y700Usb's ID)
#   KIND ufs    (tablet)   K4's kc-ufs (tools/ufs/link.sh), STORE rw only, for T1: out/kc-ufsstorerw.bin, tools/ufs/collection-ufs-storerw.txt
#   KIND wifi   (tablet)   W2's daily desk: WM's nofw Wi-Fi collection (FW=0 tools/wifi/link-desk.sh, m2h/m2i's), STORE rw only:
#                          out/kc-wifistorerw.bin, tools/ufs/collection-deskwifi-nofw-storerw.txt (after drivers/Y700WifiNet/build.sh's nofw build)
# Run after tools/build-kernel.sh, the drivers those scripts need, drivers/Desktop/build.sh and FLAVOUR=store-ro|store-rw drivers/Y700Ufs/build.sh.
set -euo pipefail; cd "$(dirname "$0")/../.."
K=${1:?desk, tablet, ufs or wifi}; S=${2:?ro or rw}
case "$S" in ro) F=RO;; rw) F=RW;; *) echo "STORE is ro or rw"; exit 1;; esac
STORE=out/drivers/Y700UfsStore$F.json RAM=out/drivers/NativeRamBlockStore$F.json
KEEP=$(sed -n 's/^KEEP="\(.*\)"$/\1/p' tools/ufs/link-deskufs.sh); [ -n "$KEEP" ] || { echo "no KEEP= in tools/ufs/link-deskufs.sh"; exit 1; }
case "$K" in
  desk) O=deskstore$S L=tools/ufs/collection-deskufs-store$S.txt G=graphics
        D="out/drivers/NativeGopDisplay.json out/drivers/NativeSoftGpu.json out/drivers/Y700NullEthernet.json out/drivers/Y700SoftwareAES.json out/drivers/Y700KeyStore.json";;
  tablet) O=tabstore$S L=tools/ufs/collection-deskgputouch-cpuperf-store$S.txt G=graphics
        D="out/drivers/NativeGopDisplay.json out/drivers/Y700NullEthernet.json out/drivers/Y700SoftwareAES.json out/drivers/Y700KeyStore.json out/y700-usb/net/Y700Usb.json out/drivers/Y700A830.json out/y700-touch/Y700Touch.json out/drivers/Y700CpuPerf.json";;
  ufs) [ "$S" = rw ] || { echo "ufs goes with rw (T1)"; exit 1; }; O=ufsstorerw L=tools/ufs/collection-ufs-storerw.txt G= D= RAM= KEEP=;;
  wifi) [ "$S" = rw ] || { echo "wifi goes with rw (the daily desk)"; exit 1; }; O=wifistorerw L=tools/ufs/collection-deskwifi-nofw-storerw.txt G=graphics
        D="out/drivers/NativeGopDisplay.json out/drivers/Y700NullEthernet.json out/drivers/Y700SoftwareAES.json out/drivers/Y700KeyStore.json out/y700-usb/net/Y700Usb.json out/drivers/Y700A830.json out/y700-touch/Y700Touch.json out/drivers/Y700CpuPerf.json out/y700-wifi-net/nofw/Y700WifiNet.json";;
  *) echo "KIND is desk, tablet, ufs or wifi"; exit 1;; esac
N=; for f in $STORE $RAM $D; do [ -s "$f" ] || { echo "no $f"; exit 1; }; N="$N $f"; done
s() { for f in out/kc*.bin; do [ ! -e "$f" ] || [ "$f" = out/kc-$O.bin ] || sha256sum "$f"; done; }   # WF12: none yet in a fresh tree
before=$(s)
if [ -n "$KEEP" ]; then OUT_NAME=$O KEEP="$KEEP" NATIVE="${N# }" LIST=$L tools/link-collection.sh $G
else OUT_NAME=$O NATIVE="${N# }" LIST=$L tools/link-collection.sh; fi
[ "$before" = "$(s)" ] || { echo "another collection changed: refusing"; exit 1; }
ls -la out/kc-$O.bin; sha256sum out/kc-$O.bin
