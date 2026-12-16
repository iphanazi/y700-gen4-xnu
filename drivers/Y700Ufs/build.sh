#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Task K4, on the build host after tools/build-kernel.sh: the read-only UFS driver (drivers/Y700Ufs/compile.py, which also audits it) as
# out/drivers/Y700Ufs.json and its objects, for tools/ufs/link.sh. Never link it into a collection that boots Apple's RestoreRamDisk or
# BaseSystem: tools/all-packages.sh and tools/bundle.sh refuse that.
set -euo pipefail; cd "$(dirname "$0")/../.."; O=out/drivers
[ "$(uname)" != Darwin ] || { echo "run this on the build host" >&2; exit 2; }
. tools/where.sh; [ -s "$K/builder/out/k27/kernel.macho" ] || { echo "no kernel in $K: run tools/build-kernel.sh first"; exit 1; }
IMG=$(python3 -c "import tomllib;print(tomllib.load(open('$P/pins/kernel-build.lock.toml','rb'))['container']['image'])")
# W1: FLAVOUR=plain (default: K4's read-only Y700Ufs), store-ro (Y700UfsStoreRO) or store-rw (Y700UfsStoreRW), docs/w1-ufs-data.md section 2.
F=${FLAVOUR:-plain}; case "$F" in plain) N=Y700Ufs;; store-ro) N=Y700UfsStoreRO;; store-rw) N=Y700UfsStoreRW;; *) echo "FLAVOUR is plain, store-ro or store-rw"; exit 1;; esac
rm -rf "${O:?}/$N" "$O/$N.json"; mkdir -p "$O"
(cd "$P" && python3 -I -c 'import runpy, sys, pathlib as l; runpy.run_path("tools/build")["ensure_kernel_sdk"](l.Path(sys.argv[1]), l.Path(sys.argv[2]))' "$K" "$B/inputs") > "$O/y700ufs-sdk.log" 2>&1 || { tail -20 "$O/y700ufs-sdk.log"; exit 1; }
docker run --rm --network none -u "$(id -u):$(id -g)" --tmpfs /build:mode=1777,exec -e HOME=/tmp -e PYTHONDONTWRITEBYTECODE=1 -e SOURCE_DATE_EPOCH=1794009600 -e CCACHE_DISABLE=1 \
  -v "$K/builder:/build/builder:ro" -v "$B/out/m0-erhai-2/driver-inputs:/build/driver-inputs:ro" -v "$P:/project:ro" -v "$B:/y:ro" -v "$PWD:/w" -w /build/builder \
  "$IMG" python3 /w/drivers/Y700Ufs/compile.py "$F"
sha256sum "$O"/$N/*.o
