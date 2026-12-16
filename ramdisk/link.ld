/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The Mach-O header goes in front of .text (tools/mkramdisk.py); 16 KiB between segments, so the file also loads with 16 KiB pages. */
ENTRY(_start)
PHDRS { text PT_LOAD FLAGS(5); data PT_LOAD FLAGS(6); }
SECTIONS {
  . = 0x100001000; .text : { *(.text*) *(.rodata*) } :text
  . = ALIGN(0x4000); .data : { LONG(1) *(.data*) } :data .bss : { *(.bss*) *(COMMON) } :data
  /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) *(.ARM*) }
}
