#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# runs.sh PREFIX N "T1 T2 ...": task K1, the acceptance: N desktop boots in a row (tools/desktop/run.sh PREFIX1 .. PREFIXN), one after the other,
# each judged by tools/desktop/judge.py on its own fresh folder ../runs/PREFIXi (run.sh removes an earlier one first). Stops at the first run that
# fails to produce its screenshots; prints one line per run and DESKTOP_RUNS PASSED/FAILED, and exits nonzero unless all passed. QEXTRA, DESK as for run.sh.
set -u; cd "$(dirname "$0")/../.."; p=$1; n=$2; t=$3; ok=0
[[ "$p" =~ ^[a-z][a-z0-9-]{0,13}$ ]] && [[ "$n" =~ ^[1-9]$ ]] || { echo "PREFIX: ^[a-z][a-z0-9-]{0,13}\$, N: 1-9"; exit 1; }
mkdir -p ../runs
for i in $(seq "$n"); do
  if ! tools/desktop/run.sh "$p$i" "$t" > "../runs/$p$i.log" 2>&1; then
    echo "$p$i: run.sh failed (../runs/$p$i.log)"; echo "DESKTOP_RUNS FAILED $ok/$n"; exit 1
  fi
  if python3 tools/desktop/judge.py "../runs/$p$i"; then ok=$((ok + 1)); fi
done
if [ "$ok" = "$n" ]; then echo "DESKTOP_RUNS PASSED $ok/$n"; else echo "DESKTOP_RUNS FAILED $ok/$n"; exit 1; fi
