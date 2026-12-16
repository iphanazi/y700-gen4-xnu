#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# link.sh: task K4, on the build host in an agent's repo/, after tools/build-kernel.sh and drivers/Y700Ufs/build.sh: out/kc-ufs.bin, the
# collection of out/kc.bin (the software-only Apple kexts, tools/link-collection.sh) plus the read-only UFS driver Y700Ufs. It must be exactly
# tools/ufs/collection-ufs.txt. It holds a storage driver, so it must never boot Apple's RestoreRamDisk or BaseSystem: tools/bundle.sh and
# tools/all-packages.sh refuse it with any disk but our own out/root. out/kc.bin and out/kc-graphics.bin are never touched.
set -euo pipefail; cd "$(dirname "$0")/../.."
[ -s out/drivers/Y700Ufs.json ] || { echo "no out/drivers/Y700Ufs.json: run drivers/Y700Ufs/build.sh first"; exit 1; }
s() { for f in out/kc.bin out/kc-graphics.bin; do sha256sum "$f" 2>/dev/null || echo "absent $f"; done; }
before=$(s)
OUT_NAME=ufs NATIVE=out/drivers/Y700Ufs.json LIST=tools/ufs/collection-ufs.txt tools/link-collection.sh
[ "$before" = "$(s)" ] || { echo "out/kc.bin or out/kc-graphics.bin changed: refusing"; exit 1; }
ls -la out/kc-ufs.bin; sha256sum out/kc-ufs.bin
