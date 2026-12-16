#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# link.sh: task C1, on the build host in an agent's repo/, after tools/build-kernel.sh, drivers/Y700Ufs/build.sh and drivers/Y700CpuPerf/build.sh:
# out/kc-cpuperf.bin, K4's out/kc-ufs.bin (the software-only Apple kexts plus Y700Ufs, whose y700-cpu-mhz measures the clocks) plus the CPU
# performance level driver Y700CpuPerf. It must be exactly tools/cpuperf/collection-cpuperf.txt. Y700Ufs is in it, so tools/bundle.sh and
# tools/all-packages.sh allow only our own disk out/root or none (K4's rule). out/kc.bin, out/kc-graphics.bin and out/kc-ufs.bin are never touched.
# Follows tools/ufs/link.sh (task K4).
set -euo pipefail; cd "$(dirname "$0")/../.."
for d in Y700Ufs Y700CpuPerf; do [ -s out/drivers/$d.json ] || { echo "no out/drivers/$d.json: run drivers/$d/build.sh first"; exit 1; }; done
s() { for f in out/kc.bin out/kc-graphics.bin out/kc-ufs.bin; do sha256sum "$f" 2>/dev/null || echo "absent $f"; done; }
before=$(s)
OUT_NAME=cpuperf NATIVE="out/drivers/Y700Ufs.json out/drivers/Y700CpuPerf.json" LIST=tools/cpuperf/collection-cpuperf.txt tools/link-collection.sh
[ "$before" = "$(s)" ] || { echo "out/kc.bin, out/kc-graphics.bin or out/kc-ufs.bin changed: refusing"; exit 1; }
ls -la out/kc-cpuperf.bin; sha256sum out/kc-cpuperf.bin
