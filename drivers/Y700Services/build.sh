#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Build pure-software Y700Services kexts (Y700NullEthernet, Y700SoftwareAES, Y700KeyStore)
# on the Linux build host using reference A's pinned kernel-build container (same pattern as
# tools/build-drivers.sh). Outputs out/drivers/{Y700NullEthernet,Y700SoftwareAES,Y700KeyStore}.json
# and their object files for tools/mkcollection.py --native.
set -euo pipefail
cd "$(dirname "$0")/../.."
O=out/drivers

if [ "$(uname)" = Darwin ]; then
  echo "Y700Services kexts are statically linked kernel objects; run this script on the Linux build host (after tools/build-kernel.sh)." >&2
  exit 2
fi

. tools/where.sh
[ -s "$K/builder/out/k27/kernel.macho" ] || { echo "no kernel in $K: run tools/build-kernel.sh first"; exit 1; }
IMG=$(python3 -c "import tomllib;print(tomllib.load(open('$P/pins/kernel-build.lock.toml','rb'))['container']['image'])")

for n in Y700NullEthernet Y700SoftwareAES Y700KeyStore; do
  rm -rf "${O:?}/$n" "$O/$n.json"
done
mkdir -p "$O"

(cd "$P" && python3 -I -c 'import runpy, sys, pathlib as l; runpy.run_path("tools/build")["ensure_kernel_sdk"](l.Path(sys.argv[1]), l.Path(sys.argv[2]))' "$K" "$B/inputs") > "$O/y700services-sdk.log" 2>&1 || { tail -20 "$O/y700services-sdk.log"; exit 1; }

docker run --rm --network none -u "$(id -u):$(id -g)" --tmpfs /build:mode=1777,exec \
  -e HOME=/tmp -e PYTHONDONTWRITEBYTECODE=1 -e SOURCE_DATE_EPOCH=1794009600 -e CCACHE_DISABLE=1 \
  -v "$K/builder:/build/builder:ro" \
  -v "$B/out/m0-erhai-2/driver-inputs:/build/driver-inputs:ro" \
  -v "$P:/project:ro" -v "$B:/y:ro" -v "$PWD:/w" -w /build/builder \
  "$IMG" python3 /w/drivers/Y700Services/compile.py

sha256sum "$O"/Y700*/*.o
echo 'ok: Y700Services compiled -> out/drivers/{Y700NullEthernet,Y700SoftwareAES,Y700KeyStore}.json'
