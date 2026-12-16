// SPDX-License-Identifier: BSD-2-Clause-Patent
// fastboot.S: the entry of fastboot.c, started by Lenovo's ABL after `fastboot boot` (or by the emulator's -kernel) the way a Linux arm64 kernel is:
// MMU and data cache off, EL1 under Gunyah, x0 = the device tree ABL built. tools/fastboot-image.py appends the payload (a header page and BOOT.BIN,
// docs/fastboot.md) at `payload` and fills in image_size.
// Header, stack and the check for absolute pointers: ported from onepluspad-2pro-macos@403128f:boot/diagnostic/entry.S and boot/diagnostic/layout.ld
// (BSD-2-Clause-Patent). Flags 0xa (4 KiB pages, anywhere): tb322fc-unixnu-macos@8341b1c:firmware/overlays/mu_wide_platforms/BootShim/BootShim.S.
.section .head,"ax"
.global _start
_start:
    b entry
    .long 0
    .quad 0                    // text offset (tools/fastboot-image.py --text-offset, for the emulator's relocation test)
    .quad 0                    // image size: the whole file, written by tools/fastboot-image.py
    .quad 0xa                  // little endian, 4 KiB pages, may be placed anywhere
    .quad 0, 0, 0
    .ascii "ARM\x64"
    .long 0

entry:
    msr daifset, #15
    mov x19, x0                // the device tree, kept for a second start after relocation
    adr x9, stack_end
    mov sp, x9
    adr x9, vectors
    msr vbar_el1, x9
    isb
    mov x0, x19
    adr x1, _start
    bl fastboot_main           // returns only after copying this image elsewhere: x0 = the copy's _start
    adr x1, entry
    adr x2, _start
    sub x1, x1, x2
    add x9, x0, x1
    ic iallu
    dsb sy
    isb
    mov x0, x19
    br x9

// Any exception before the kernel runs: record it in the log page, then reset (on the tablet) or stop (in the emulator). A stack of its own.
.macro vec n
    .balign 128
    adr x9, exc_stack_end
    mov sp, x9
    mrs x0, esr_el1
    mrs x1, elr_el1
    mrs x2, far_el1
    mov x3, #\n
    b exception
.endm
    .balign 2048
vectors:
    vec 0
    vec 1
    vec 2
    vec 3
    vec 4
    vec 5
    vec 6
    vec 7
    vec 8
    vec 9
    vec 10
    vec 11
    vec 12
    vec 13
    vec 14
    vec 15

.section .scratch,"aw",%nobits
    .balign 16
    .space 0x8000
stack_end:
    .space 0x1000
exc_stack_end:
