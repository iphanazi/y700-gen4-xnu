#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# In the container (tests/run-in-container.sh): builds run.efi into out/.
set -eu; cd "$(dirname "$0")/.."; mkdir -p out
for p in loader/run ${EXTRA:-}; do n=$(basename $p)
  clang --target=aarch64-unknown-windows -std=gnu11 -O2 -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -Wno-misleading-indentation -Wno-dangling-else -ffreestanding -fshort-wchar -fno-stack-protector -mno-stack-arg-probe -mgeneral-regs-only -c $p.c -o out/$n.o
  lld-link /nologo /subsystem:efi_application /entry:EfiMain /nodefaultlib /out:out/$n.efi out/$n.o
done
sha256sum out/run.efi
