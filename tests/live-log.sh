#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# live-log.sh SECONDS: in the container, boots out/BOOT-qemu.BIN, stops after SECONDS and reads the log from memory. If the kernel resets
# before that, shows the log the runner saved on its second boot instead. Also prints the boot CPU's stack if out/k.sym
# (llvm-nm -n kernel.macho) exists. X= adds emulator options, B= names another bundle, L= the number of lines shown. The container does not
# inherit them: tests/run-in-container.sh env X="-smp 8" bash tests/live-log.sh 90
cd /w; mkdir -p out; mkfifo out/in 2>/dev/null || true; rm -rf out/last out/dump.bin out/kmem.bin out/screen.ppm out/mon.txt out/klog.txt   # nothing old may be read as a result
( sleep ${1:-40}; printf 'stop\ninfo registers\npmemsave 0x7f800000 0x800000 "/w/out/dump.bin"\npmemsave 0x50000000 0x10000000 "/w/out/kmem.bin"\nscreendump /w/out/screen.ppm\n'; sleep 5; echo quit ) > out/in &
sed 's#>/dev/null 2>&1 || echo "qemu rc=$?"#< /w/out/in > /w/out/mon.txt 2>\&1 || echo "qemu rc=$?"#' tests/boot.sh > tests/boot-mon.sh
T=$((${1:-40}+60)) QX="-monitor stdio ${X:-}" bash tests/boot-mon.sh xnu ${B:-out/BOOT-qemu.BIN}; rm -f tests/boot-mon.sh out/in
if [ -s out/dump.bin ]; then D=out/dump.bin; [ ! -e out/k.sym ] || python3 tests/stack.py; else D=out/last/retained.bin; echo "THE KERNEL RESET: log saved by the second boot"; fi
python3 tools/logdec.py $D 2>&1 | cut -c1-210 > out/klog.txt; wc -l out/klog.txt; tail -${L:-60} out/klog.txt
