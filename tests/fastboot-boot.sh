#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# fastboot-boot.sh IMAGE SECONDS [DTB]: in the container, starts a fastboot Image (tools/fastboot-image.sh) as a bootloader starts a Linux kernel: -kernel,
# the device tree's address in x0 (QEMU's own tree, or DTB), MMU off, EL1. Stops after SECONDS and reads the 8 MiB log area from memory: the kernel's log
# (tools/logdec.py) goes to out/klog.txt, the loader's text to out/fblog.txt. No firmware, no card. X= adds emulator options, MEM= sets the memory (2048).
# FBDUMP="ADDRESS LENGTH" also saves that memory to out/fbdump.bin (the tests look there for a red band that must not be drawn).
cd /w; mkdir -p out; rm -f out/dump.bin out/fbdump.bin out/klog.txt out/fblog.txt out/fbmon.txt out/fbserial.txt; F=$(mktemp -u); mkfifo "$F"
( sleep "$2"; printf 'stop\ninfo registers\npmemsave 0x7f800000 0x800000 "/w/out/dump.bin"\n'; [ -z "${FBDUMP:-}" ] || printf 'pmemsave %s "/w/out/fbdump.bin"\n' "$FBDUMP"; sleep 3; echo quit ) > "$F" &
timeout $(($2 + 60)) qemu-system-aarch64 -M virt,gic-version=3 -cpu max -m "${MEM:-2048}" -kernel "$1" ${3:+-dtb "$3"} -display none -net none \
  -serial file:out/fbserial.txt -action reboot=shutdown,shutdown=pause -monitor stdio ${X:-} < "$F" > out/fbmon.txt 2>&1 || echo "qemu rc=$?"
rm -f "$F"; [ -s out/dump.bin ] || { echo "no dump: the emulator stopped"; exit 1; }
python3 tools/fastboot-image.py log out/dump.bin > out/fblog.txt; python3 tools/logdec.py out/dump.bin 2>&1 | cut -c1-210 > out/klog.txt
# a collection built before kernel/0001 took 8 MiB keeps its copies in the first 1 MiB (tools/logdec.py LEGACY)
[ "$(wc -l < out/klog.txt)" -gt 2 ] || { head -c 1048576 out/dump.bin > out/dump1m.bin; python3 tools/logdec.py out/dump1m.bin 2>&1 | cut -c1-210 > out/klog.txt; }
cat out/fblog.txt; echo "--- kernel log: $(wc -l < out/klog.txt) lines"; tail -${L:-8} out/klog.txt
