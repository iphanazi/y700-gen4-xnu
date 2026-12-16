// SPDX-License-Identifier: BSD-2-Clause-Patent
// Stand-in kernel: proves the loader's hand-off (MMU off, boot_args, device tree, clean memory), then resets.
.text
.globl _start
_start: mov x20, x0
  mrs x1, sctlr_el1
  mov x21, #5
  and x21, x1, x21
  movz x9, #0x0900, lsl #16
  adr x10, m1
1: ldrb w11, [x10], #1
  cbz w11, 2f
  str w11, [x9]
  b 1b
2: ldr w1, [x20]              // revision/version 2,2
  movz w2, #2
  movk w2, #2, lsl #16
  cmp w1, w2
  b.ne bad
  cbnz x21, bad
  ldr x1, [x20, #0x60]        // device tree va -> pa
  ldr x2, [x20, #8]
  ldr x3, [x20, #16]
  sub x1, x1, x2
  add x1, x1, x3
  ldr w4, [x1]                // root property count, small and nonzero
  cbz w4, bad
  cmp w4, #64
  b.hi bad
  ldr x5, =bss_probe          // file-less tail must be zero
  ldr x6, =_start
  sub x5, x5, x6
  adr x6, _start
  add x5, x5, x6
  ldr x7, [x5]
  cbnz x7, bad
  adr x10, m2
  b say
bad: adr x10, m3
say: ldrb w11, [x10], #1
  cbz w11, 4f
  str w11, [x9]
  b say
4: movz x0, #0x7ffa, lsl #16  // leave a line in the log area
  ldr x1, =0x4c454e52454b5f46
  str x1, [x0, #16]
  dsb sy
  movz w0, #9
  movk w0, #0x8400, lsl #16
  hvc #0
5: wfi
  b 5b
m1: .asciz "\nFAKE KERNEL ENTERED\n"
m2: .asciz "HANDOFF OK\n"
m3: .asciz "HANDOFF BAD\n"
.balign 8
.ltorg
.balign 4096
bss_probe:
