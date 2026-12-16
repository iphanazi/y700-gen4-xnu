/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* fastboot.ld: one flat, position-independent image; the payload follows on a page boundary.
   Ported from onepluspad-2pro-macos@403128f:boot/diagnostic/layout.ld (BSD-2-Clause-Patent). */
ENTRY(_start)
SECTIONS {
    . = 0;
    .head : { KEEP(*(.head)) }
    .text : { *(.text*) }
    .rodata : { *(.rodata*) }
    .got : { *(.got*) }
    ASSERT(SIZEOF(.got) == 0, "absolute pointers in the position-independent loader")
    /* zeros, stacks and all, are part of the file: nothing after it may be taken for them */
    .data : { *(.data*) . = ALIGN(16); *(.bss*) *(COMMON) *(.scratch) LONG(0) . = ALIGN(4096); }
    payload = .;
    /DISCARD/ : { *(.comment*) *(.eh_frame*) *(.note*) }
}
