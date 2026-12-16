#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# K1 diagnostics (emulator only): WindowServer's own picture of the Dock strip (screencapture), base64 on the console (kernel log), at kernel
# uptimes T for comparison with the emulator's framebuffer screenshots; plus WindowServer's and the Dock's stacks at the first time.
boot=$(/usr/sbin/sysctl -n kern.boottime | /usr/bin/sed 's/^{ sec = \([0-9]*\),.*/\1/')
n=0
echo "K1SHOT start boot $boot now $(/bin/date +%s)"
for t in 1200 1350; do
  now=$(/bin/date +%s); [ $((boot + t)) -gt "$now" ] && /bin/sleep $((boot + t - now))
  n=$((n + 1))
  echo "K1SHOT $n uptime $(( $(/bin/date +%s) - boot ))"
  if /usr/sbin/screencapture -x -t png -R0,546,800,54 /tmp/k1dock$n.png 2>&1; then
    echo "K1SHOT $n bytes $(/usr/bin/stat -f %z /tmp/k1dock$n.png)"
    /usr/bin/base64 -b 96 -i /tmp/k1dock$n.png | /usr/bin/sed "s/^/K1B$n /"
    echo "K1SHOT $n end"
  else
    echo "K1SHOT $n screencapture failed"
  fi
  if [ $n = 1 ]; then
    for p in Dock WindowServer; do
      echo "K1DIAG spindump $p"
      /usr/sbin/spindump "$p" 1 100 -onlyTarget -stdout -noBinary 2>&1 | /usr/bin/grep -v -e '^ *$' -e 'com.apple.kpi' -e '^ *[0-9]* *[0-9]* 0x' | /usr/bin/head -120
    done
  fi
done
