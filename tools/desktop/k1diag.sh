#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# K1 diagnostics (emulator only): what uses the CPU every 4 minutes and, once, the stacks of the processes named in K1DIAG_STACKS,
# on the console (the kernel log). spindump's text goes through the kernel log of the emulator (stderr-log=2, exec-log=1).
K1DIAG_STACKS="Dock"
sleep 600
for p in $K1DIAG_STACKS; do
  echo "K1DIAG $(date +%T) spindump $p"
  /usr/sbin/spindump "$p" 1 100 -onlyTarget -stdout -noBinary 2>&1 | /usr/bin/grep -v -e '^ *$' -e 'com.apple.kpi' -e '^ *[0-9]* *[0-9]* 0x' | /usr/bin/head -150
done
while :; do
  echo "K1DIAG $(date +%T) ps"
  /bin/ps -axo pid,stat,%cpu,time,comm | /usr/bin/awk '$3 > 2 || /WindowServer|loginwindow|Dock|Finder|SystemUIServer|clocksyncd/'
  sleep 240
done
