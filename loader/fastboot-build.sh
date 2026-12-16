#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# In the container (tests/run-in-container.sh): builds the fastboot loader into out/fastboot/loader.bin (flat; tools/fastboot-image.py appends the payload).
# MMU off, so: strict alignment, general registers only, no jump tables; no absolute pointers (they would be wrong wherever ABL puts the image).
# Flags from onepluspad-2pro-macos@403128f:boot/stage0/Makefile and tools/boot-build-diagnostics.py (BSD-2-Clause-Patent).
set -eu; cd "$(dirname "$0")/.."; O=out/fastboot; mkdir -p $O
F="--target=aarch64-none-elf -O2 -std=gnu11 -ffreestanding -fno-builtin -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables
   -fpie -fvisibility=hidden -fno-jump-tables -fno-zero-initialized-in-bss -mgeneral-regs-only -mstrict-align -Wall -Wextra -Werror
   -Wno-unused-parameter -Wno-misleading-indentation -Wno-dangling-else"
clang $F -c loader/fastboot.c -o $O/fastboot.o
clang $F -c loader/fastboot.S -o $O/fastboot-entry.o
if llvm-objdump -r $O/fastboot.o $O/fastboot-entry.o | grep -E 'R_AARCH64_(ABS|PREL64|GLOB_DAT|ADR_GOT|LD64_GOT)'; then echo "absolute or GOT relocations in the loader"; exit 1; fi
if llvm-objdump -d $O/fastboot.o | grep -qE '\s(ldr|str|ldp|stp)\s+q[0-9]|\sv[0-9]+\.'; then echo "the loader uses SIMD registers"; exit 1; fi
ld.lld --no-undefined -T loader/fastboot.ld $O/fastboot-entry.o $O/fastboot.o -o $O/loader.elf
llvm-objcopy -O binary $O/loader.elf $O/loader.bin
P=$(llvm-nm $O/loader.elf | awk '$3 == "payload" { print $1 }'); [ $((16#$P)) = $(stat -c %s $O/loader.bin) ] || { echo "payload is not at the end of loader.bin"; exit 1; }
sha256sum $O/loader.bin
