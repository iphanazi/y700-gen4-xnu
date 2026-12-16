// SPDX-License-Identifier: BSD-2-Clause-Patent
// Process 1 of tests/kexts.sh: mounts a tmpfs, the way /sbin/mount_tmpfs does, and checks that it behaves like a file system in memory. The helpers
// are those of ramdisk/init.c; its own start is renamed and never runs. Prints ALL KEXT STEPS DONE only when no step failed.
#define start init_start
#define _start init__start
#include "init.c"
#undef start
#undef _start
enum { MUNMAP = 73, UNMOUNT = 159, MMAP = 197, RENAME = 128, MKDIR = 136, RMDIR = 137, FTRUNCATE = 201 };
#define T "/tmpfs-test"
static int bad; static u8 big[1 << 20] __attribute__((aligned(16384)));
static void check(const char *what, i64 r) { if (!step(what, r)) bad = 1; }
static void refused(const char *what, i64 r, i64 want) { head(what); s(" gives errno "); d(-r); if (r != want) { s(": FAILED"); bad = 1; } else s(": ok"); nl(); }
static void fill(u64 seed) { u64 x = seed; for (u64 i = 0; i < sizeof big / 8; i++) { x = x * 6364136223846793005ULL + 1442695040888963407ULL; ((volatile u64 *)big)[i] = x; } }
static int right(const u8 *p, u64 seed) { u64 x = seed; for (u64 i = 0; i < sizeof big / 8; i++) { x = x * 6364136223846793005ULL + 1442695040888963407ULL; if (((const volatile u64 *)p)[i] != x) return 0; } return 1; }
static int there(const char *type) {                           // is there a mount of this type on T?
  i64 n = S(GETFSSTAT64, buf, sizeof buf, 2);
  for (i64 i = 0; i < n; i++) { const char *m = (const char *)buf + i * 2168, *a = m + 72, *b = type, *c = m + 88, *e = T; while (*a && *a == *b) a++, b++; while (*c && *c == *e) c++, e++; if (*a == *b && *c == *e) return 1; }
  return 0;
}
static void tmpfs(void) {
  struct { const char *from; u32 uid, gid, mask; u32 tz[2]; int flags; u32 jsize, jdisable; } h; memset(&h, 0, sizeof h);
  check("remount / read-write for a mount point", sys(MOUNT, (u64)"hfs", (u64)"/", 0x10000, (u64)&h, 0, 0, 0)); check("mkdir " T, S(MKDIR, T, 0755, 0));
  struct { u64 pages, nodes, nocase; } a = {2048, 100, 0};      // what mount_tmpfs passes: the limits in pages and in files, and case-insensitive names
  i64 page = number("hw.pagesize"), r = sys(MOUNT, (u64)"tmpfs", (u64)T, 0, (u64)&a, 0, 0, 0); check("mount a tmpfs", r); if (r < 0) return;
  mounts(); check("the kernel lists it as tmpfs", there("tmpfs") ? 0 : -5);
  i64 f = S(OPEN, T "/a", 0x0602, 0644); check("create a file", f); int ok = 1;
  for (u64 i = 0; i < 4; i++) { fill(i + 1); if (S(WRITE, f, big, sizeof big) != sizeof big) ok = 0; } check("write 4 MiB", ok ? 0 : -5); check("fsync", S(FSYNC, f, 0, 0)); S(CLOSE, f, 0, 0);
  check("mkdir in it", S(MKDIR, T "/dir", 0755, 0)); check("rename into that folder", S(RENAME, T "/a", T "/dir/b", 0)); refused("opening the old name", S(OPEN, T "/a", 0, 0), -2);
  f = S(OPEN, T "/dir/b", 2, 0); check("open the new name", f);
  for (u64 i = 0; i < 4; i++) { memset(big, 0, 4096); if (S(READ, f, big, sizeof big) != sizeof big || !right(big, i + 1)) ok = 0; } check("read the 4 MiB back, every byte right", ok ? 0 : -5);
  i64 m = sys(MMAP, 0, sizeof big, 3, 1, (u64)f, 2 << 20, 0); check("map its third MiB, shared", m);     // the pager's way in, which the dynamic linker needs
  if (m > 0) { check("the mapping holds the same bytes", right((const u8 *)m, 3) ? 0 : -5); ((volatile u8 *)m)[5] ^= 1; check("a changed byte makes it differ", right((const u8 *)m, 3) ? -5 : 0); ((volatile u8 *)m)[5] ^= 1; check("unmap", S(MUNMAP, m, sizeof big, 0)); }
  S(CLOSE, f, 0, 0); list(T); list(T "/dir");
  f = S(OPEN, T "/full", 0x0602, 0644); i64 w = 0, n = 0; while (n < 64 && (w = S(WRITE, f, big, sizeof big)) == sizeof big) n++; S(CLOSE, f, 0, 0);
  head("page size "); d(page); s(", limit "); d((i64)a.pages * page >> 20); s(" MiB, room for "); d(n); s(" MiB more"); nl(); refused("writing past the limit", w < 0 ? w : -5, -28);
  check("unlink both", S(UNLINK, T "/full", 0, 0) | S(UNLINK, T "/dir/b", 0, 0)); check("rmdir", S(RMDIR, T "/dir", 0, 0));
  check("unmount", S(UNMOUNT, T, 0, 0)); check("it is gone", there("tmpfs") ? -5 : 0);
  r = sys(MOUNT, (u64)"tmpfs", (u64)T, 0, (u64)&a, 0, 0, 0); check("mount a second one", r); refused("which is empty: opening dir", S(OPEN, T "/dir", 0, 0), -2);
}
// The I/O registry, asked with hand-made Mach messages: is there an object at this path? Every class named in the boot argument kext-paths= must be there.
static u32 trap(i64 n, u64 a, u64 b, u64 c, u64 d4) {
  register u64 x16 __asm__("x16") = (u64)n, x0 __asm__("x0") = a, x1 __asm__("x1") = b, x2 __asm__("x2") = c, x3 __asm__("x3") = d4;
  __asm__ volatile("svc #0x80" : "+r"(x0), "+r"(x1) : "r"(x16), "r"(x2), "r"(x3) : "cc", "memory", "x17"); return (u32)x0;
}
static u32 msg[256], reply;
static u32 ask(u32 port, u32 id, const char *path) {           // one port in the answer, or 0. mach_msg2, as a program of the system may not use the older call
  memset(msg, 0, sizeof msg); u64 n = 24, bits = 19 | 21 << 8;                                                  // COPY_SEND, MAKE_SEND_ONCE
  if (path) { u32 l = (u32)len(path) + 1; msg[7] = 1; msg[9] = l; memcpy(msg + 10, path, l); n = 40 + (l + 3 & ~3U); }        // NDR record (little endian), offset, length, text
  register u64 x16 __asm__("x16") = (u64)-47, x0 __asm__("x0") = (u64)msg, x1 __asm__("x1") = 0x200000003 /* a kernel object; send, receive */, x2 __asm__("x2") = bits | n << 32;
  register u64 x3 __asm__("x3") = port | (u64)reply << 32, x4 __asm__("x4") = (u64)id << 32, x5 __asm__("x5") = (u64)reply << 32, x6 __asm__("x6") = sizeof msg, x7 __asm__("x7") = 0;
  __asm__ volatile("svc #0x80" : "+r"(x0), "+r"(x1) : "r"(x16), "r"(x2), "r"(x3), "r"(x4), "r"(x5), "r"(x6), "r"(x7) : "cc", "memory", "x17");
  if (x0) { head("mach_msg2 "); d((i64)x0); nl(); return 0; }
  return msg[0] >> 31 ? msg[7] : 0;                            // complex: the port descriptor follows the count
}
static void registry(void) {
  static char a[2048]; if (ctl("kern.bootargs", a, sizeof a) < 0) return;
  char *p = a; while (*p) { const char *k = "kext-paths=", *q = p; while (*k && *q == *k) q++, k++; if (!*k) { p = (char *)q; break; } p++; } if (!*p) return;
  u64 reply_port[3] = {0x1000};      // mach_port_options: the kernel takes calls to its own objects only with a port made for replies
  u32 k = trap(-24, trap(-28, 0, 0, 0, 0), (u64)reply_port, 0, (u64)&reply); check("make a reply port", k ? -(i64)k : 0); u32 io = ask(trap(-29, 0, 0, 0, 0), 205, 0); check("get the I/O registry's port", io ? 0 : -5);
  check("nothing at a made-up name", io && !ask(io, 2809, "IOService:/IOResources/NoSuchDriver") ? 0 : -5);
  while (io && *p && *p != ' ') { char path[200] = "IOService:/IOResources/"; u64 n = len(path); while (*p && *p != ' ' && *p != ',' && n < sizeof path - 1) path[n++] = *p++; if (*p == ',') p++; path[n] = 0; check(path, ask(io, 2809, path) ? 0 : -2); }
}
__attribute__((used, noreturn)) static void start(u64 *sp) {
  (void)sp; i64 c = S(OPEN, "/dev/console", 2, 0); for (int i = 0; c >= 0 && i < 3; i++) S(DUP2, c, i, 0);
  head("process 1 of the kext test"); nl(); cores(); tmpfs(); sleep_ms(3000); registry();      // the drivers start in threads of their own
  head(bad ? "KEXT STEPS FAILED" : "ALL KEXT STEPS DONE"); nl();
  for (;;) sleep_ms(10000);
}
__attribute__((naked, used)) void _start(void) { __asm__ volatile("mov x0, sp\n\tand sp, x0, #-16\n\tb %0" :: "i"(start)); }
