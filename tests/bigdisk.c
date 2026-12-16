// SPDX-License-Identifier: BSD-2-Clause-Patent
// Process 1 of tests/bigdisk.sh: reads a memory disk of more than 2 GiB from start to end. First the big file through APFS, every 8 bytes of whose
// 16 KiB block N are N, with one process on each core; that also fills the free memory with the file's pages, so pages of the disk that the kernel had taken
// for free memory would be overwritten by now. Then the whole device, whose CRC-32 the script compares with the image's.
#define _start small_start
#include "../ramdisk/init.c"
#undef _start
enum { PREAD = 153, LSEEK = 199 };
static u32 crc(u32 c, const u8 *p, u64 n) { for (; n; n -= 8, p += 8) __asm__(".arch_extension crc\n\tcrc32x %w0, %w0, %1" : "+r"(c) : "r"(*(const u64 *)p)); return c; }
static int check(i64 f, u64 b, u64 end) {                     // blocks [b, end) of the file
  for (; b < end; b++) {
    i64 r = sys(PREAD, f, (u64)buf, sizeof buf, b * sizeof buf, 0, 0, 0); int bad = r != sizeof buf;
    for (u64 i = 0; !bad && i < sizeof buf; i += 8) bad = *(u64 *)(buf + i) != b;
    if (bad) { head("/pattern: block "); d((i64)b); s(" is wrong, read gave "); d(r); nl(); return 1; }
  }
  return 0;
}
__attribute__((used, noreturn)) static void big(void) {
  i64 c = S(OPEN, "/dev/console", 2, 0); for (int i = 0; c >= 0 && i < 3; i++) S(DUP2, c, i, 0);
  head("process 1 started from the big disk"); nl(); cores(); mounts();
  i64 f = S(OPEN, "/pattern", 0, 0), size = S(LSEEK, f, 0, 2), k = number("hw.activecpu"), pid[8]; u64 n = size > 0 ? (u64)size / sizeof buf : 0, t0 = now_ms(); int bad = 0;
  step("open /pattern", f); if (k < 1 || k > 8) k = 1;
  for (i64 i = 0; i < k; i++) if (!(pid[i] = fork_())) S(EXIT, check(f, n * (u64)i / (u64)k, n * (u64)(i + 1) / (u64)k), 0, 0);
  for (i64 i = 0; i < k; i++) { int st = 0; i64 w = pid[i] < 0 ? pid[i] : wait_(pid[i], &st); bad |= w < 0 || st; }
  head("/pattern: "); d((i64)(n >> 6)); s(" MiB read by "); d(k); s(" processes in "); d((i64)(now_ms() - t0)); s(" ms"); nl(); step("the whole pattern is right", bad || !n ? -5 : 0);
  f = S(OPEN, "/dev/rmd0", 0, 0); step("open /dev/rmd0", f); u64 got = 0; u32 v = ~0u; i64 r; t0 = now_ms();
  while ((r = S(READ, f, buf, sizeof buf)) > 0 && !(r & 7)) { v = crc(v, buf, (u64)r); got += (u64)r; }
  head("/dev/rmd0: "); d((i64)got); s(" bytes, CRC-32 "); d((i64)(u32)~v); s(", "); d((i64)(now_ms() - t0)); s(" ms"); nl(); step("read the whole device", r);
  head("ALL STEPS DONE"); nl(); for (;;) sleep_ms(10000);
}
__attribute__((naked, used)) void _start(void) { __asm__ volatile("mov x0, sp\n\tand sp, x0, #-16\n\tb %0" :: "i"(big)); }
