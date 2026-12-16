#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# In the container: every case must end at the stand-in Linux entry. Exits nonzero when one does not.
set -u; cd "$(dirname "$0")/.."; bad=0
mkdir -p out; for v in HANG_FIRST HANG_SECOND; do printf '#define %s\n#include "../loader/run.c"\n' $v > out/$v.c; done
EXTRA="out/HANG_FIRST out/HANG_SECOND" bash loader/build.sh || exit 1
(cd out && clang --target=aarch64-none-elf -c ../tests/fake.S -o fake.o && ld.lld -Ttext=0 -o fake.elf fake.o && llvm-objcopy -O binary fake.elf fake.bin && python3 ../tests/mkfake.py fake.bin fake.macho) || exit 1
python3 tools/mkadt.py --reference /y/onepluspad-2pro-macos --native /y/UniXNU-native --target qemu --kernel out/fake.macho --args=-v --output out/BOOT-fake.BIN >/dev/null || exit 1
bash tools/mkramdisk.sh >/dev/null && python3 tools/mkadt.py --reference /y/onepluspad-2pro-macos --native /y/UniXNU-native --target qemu --kernel out/fake.macho --args="-v rd=md0" --disk out/root --output out/BOOT-fakedisk.BIN >/dev/null || exit 1
head -c 30000 out/BOOT-fake.BIN > out/BOOT-short.BIN; echo garbage > out/bad.efi
check() { n=$1 want=$2; shift 2; o=$(env "$@" 2>&1); l=$(echo "$o" | grep -c "STANDIN LINUX BOOTED"); if [ "$l" -ge 1 ] && echo "$o" | grep -qE "$want"; then echo "ok   $n"; else echo "FAIL $n"; echo "$o"; bad=1; fi; }
b="bash tests/boot.sh"
check "runner retain" "wrong bits 0 of" $b retain
check "runner bite without a watchdog" "second boot, mode b" $b bite
check "runner fake kernel" "HANDOFF OK" $b xnu out/BOOT-fake.BIN
check "runner fake kernel with a memory disk" "HANDOFF OK" $b xnu out/BOOT-fakedisk.BIN
check "runner truncated bundle" "bad bundle" $b xnu out/BOOT-short.BIN
check "runner without a bundle" "done marker ok" $b xnu
check "runner unknown mode" "done marker ok" $b zzz
check "runner on a read-only card" "cannot record" RO=1 $b retain
check "runner corrupt program" "error:" EFI=out/bad.efi $b retain
check "runner missing program" "error:" EFI=none $b retain
check "runner hangs right after its first marker" "second boot" EFI=out/HANG_FIRST.efi T=500 $b retain
check "runner hangs right after its second marker" "retain: pattern" EFI=out/HANG_SECOND.efi T=500 SHOW="=== Y700|retain: |STANDIN" $b retain
[ $bad = 0 ] && echo "all passed"; exit $bad
