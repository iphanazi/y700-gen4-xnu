#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# In the container: builds the memory root disk into out/root.hfs and its trust cache into out/root.tc.
set -eu; cd "$(dirname "$0")/.."; mkdir -p out
clang --target=aarch64-none-elf -std=gnu11 -O2 -Wall -Wextra -Wno-unused-parameter -Wno-misleading-indentation -ffreestanding -fno-stack-protector -fno-builtin -fno-pic -c ramdisk/init.c -o out/init.o
ld.lld -T ramdisk/link.ld -o out/init.elf out/init.o; python3 tools/mkramdisk.py out/init.elf out/root
