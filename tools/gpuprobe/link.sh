#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# link.sh: task G0, on the build host in an agent's repo/, after tools/build-kernel.sh and drivers/Y700GpuProbe/build.sh: out/kc-gpuprobe.bin,
# the collection of out/kc.bin (the software-only Apple kexts, tools/link-collection.sh) plus the read-only GPU probe Y700GpuProbe. It must be
# exactly tools/gpuprobe/collection-gpuprobe.txt. The probe never goes into out/kc.bin or out/kc-graphics.bin: those are never touched here.
# Follows tools/ufs/link.sh (task K4).
set -euo pipefail; cd "$(dirname "$0")/../.."
[ -s out/drivers/Y700GpuProbe.json ] || { echo "no out/drivers/Y700GpuProbe.json: run drivers/Y700GpuProbe/build.sh first"; exit 1; }
s() { for f in out/kc.bin out/kc-graphics.bin; do sha256sum "$f" 2>/dev/null || echo "absent $f"; done; }
before=$(s)
OUT_NAME=gpuprobe NATIVE=out/drivers/Y700GpuProbe.json LIST=tools/gpuprobe/collection-gpuprobe.txt tools/link-collection.sh
[ "$before" = "$(s)" ] || { echo "out/kc.bin or out/kc-graphics.bin changed: refusing"; exit 1; }
ls -la out/kc-gpuprobe.bin; sha256sum out/kc-gpuprobe.bin
