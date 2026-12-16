// SPDX-License-Identifier: BSD-2-Clause-Patent
// Process 1 of the memory-disk test: a static program without libc, installed as /sbin/launchd on the RAM disk (tools/mkramdisk.sh).
// Checks one step after another and prints a line for each, then stays alive (the kernel panics when process 1 ends).
// Also installed as /bin/child, which only reports that it was started.
typedef unsigned char u8; typedef unsigned int u32; typedef unsigned long long u64; typedef long long i64;
static i64 sys(u64 n, u64 a, u64 b, u64 c, u64 d, u64 e, u64 f, u64 *second) {     // negative errno on failure
  register u64 x16 __asm__("x16") = n, x0 __asm__("x0") = a, x1 __asm__("x1") = b, x2 __asm__("x2") = c, x3 __asm__("x3") = d, x4 __asm__("x4") = e, x5 __asm__("x5") = f;
  __asm__ volatile("svc #0x80\n\tb.cc 1f\n\tneg x0, x0\n1:" : "+r"(x0), "+r"(x1) : "r"(x16), "r"(x2), "r"(x3), "r"(x4), "r"(x5) : "cc", "memory", "x17");
  if (second) *second = x1;
  return (i64)x0;
}
#define S(n, a, b, c) sys(n, (u64)(a), (u64)(b), (u64)(c), 0, 0, 0, 0)
enum { EXIT = 1, FORK, READ, WRITE, OPEN, CLOSE, WAIT4, UNLINK = 10, KILL = 37, IOCTL = 54, EXECVE = 59, DUP2 = 90, SELECT = 93, FSYNC = 95, MOUNT = 167, SYSCTLBYNAME = 274, GETDIRENTRIES64 = 344, GETFSSTAT64 = 347 };
void *memset(void *d, int c, unsigned long n) { volatile u8 *p = d; while (n--) *p++ = (u8)c; return d; }
void *memcpy(void *d, const void *s, unsigned long n) { volatile u8 *p = d; const u8 *q = s; while (n--) *p++ = *q++; return d; }
static u64 len(const char *s) { u64 n = 0; while (s[n]) n++; return n; }
static char line[512]; static u64 ll;
static void s(const char *p) { while (*p && ll < sizeof line - 1) line[ll++] = *p++; }
static void d(i64 v) { char b[24]; int i = 0; if (v < 0) { s("-"); v = -v; } do b[i++] = (char)('0' + v % 10); while (v /= 10); while (i) { char c[2] = {b[--i], 0}; s(c); } }
static void nl(void) { line[ll++] = '\n'; S(WRITE, 1, line, ll); ll = 0; }          // one write per line, so lines never mix
static void head(const char *p) { s("Y700 init: "); s(p); }
static int result(i64 r) { if (r < 0) { s(": FAILED, errno "); d(-r); } else { s(": ok"); } nl(); return r >= 0; }
static int step(const char *what, i64 r) { head(what); return result(r); }
static u64 now_ms(void) { u64 t, f; __asm__ volatile("isb\n\tmrs %0, cntvct_el0\n\tmrs %1, cntfrq_el0" : "=r"(t), "=r"(f)); return t / (f / 1000); }
static void sleep_ms(u64 ms) { struct { i64 s; i64 us; } t = {(i64)(ms / 1000), (i64)(ms % 1000 * 1000)}; sys(SELECT, 0, 0, 0, 0, (u64)&t, 0, 0); }
static i64 ctl(const char *name, void *out, u64 n) { memset(out, 0, n); u64 l = n - 1; return sys(SYSCTLBYNAME, (u64)name, len(name), (u64)out, (u64)&l, 0, 0, 0); }
static void show(const char *name) { char v[200]; i64 r = ctl(name, v, sizeof v); head(name); s(" = "); if (r < 0) { s("errno "); d(-r); } else s(v); nl(); }
static i64 number(const char *name) { u8 v[16]; i64 r = ctl(name, v, sizeof v); u64 n; memcpy(&n, v, 8); return r < 0 ? r : (i64)n; }
static i64 fork_(void) { u64 child = 0; i64 r = sys(FORK, 0, 0, 0, 0, 0, 0, &child); return r < 0 ? r : child ? 0 : r; }
static i64 wait_(i64 pid, int *st) { return sys(WAIT4, (u64)pid, (u64)st, 0, 0, 0, 0, 0); }

static u8 buf[16384] __attribute__((aligned(16)));
static int root_apfs;
static void mounts(void) {                                    // struct statfs, 64-bit inodes: 2168 bytes, flags at 64, type name at 72, then the two paths
  i64 n = S(GETFSSTAT64, buf, sizeof buf, 2);
  for (i64 i = 0; i < n; i++) { char *m = (char *)buf + i * 2168; head("mounted "); s(m + 1112); s(" on "); s(m + 88); s(" ("); s(m + 72); s(m[64] & 1 ? ", read-only)" : ")"); nl();
    if (m[88] == '/' && !m[89]) root_apfs = m[72] == 'a'; }
  if (n < 0) step("getfsstat", n);
}
static void list(const char *dir) {
  i64 f = S(OPEN, dir, 0, 0); u64 base = 0; if (f < 0) { step(dir, f); return; }
  head(dir); s(" holds:"); i64 n = sys(GETDIRENTRIES64, (u64)f, (u64)buf, 4096, (u64)&base, 0, 0, 0);
  for (i64 o = 0; o + 21 < n;) { u8 *e = buf + o; u32 rl = e[16] | (u32)e[17] << 8; if (!rl) break; s(" "); s((char *)e + 21); o += rl; }
  nl(); S(CLOSE, f, 0, 0);
}
static void writes(void) {                                    // remount read-write, write a file, read it back
  struct { const char *from; u32 uid, gid, mask; u32 tz[2]; int flags; u32 jsize, jdisable; } h; memset(&h, 0, sizeof h);
  // An APFS root stays read-only: the kernel remounts it by the name it was mounted from, /dev/md0, which names no volume. (A tmpfs would need its kext.)
  if (root_apfs) { i64 e = S(OPEN, "/written", 0x0602, 0644); step("the APFS root refuses to be written", e == -30 ? 0 : e < 0 ? e : -1); return; }
  if (!step("remount / read-write", sys(MOUNT, (u64)"hfs", (u64)"/", 0x10000, (u64)&h, 0, 0, 0))) return;
  i64 f = S(OPEN, "/written", 0x0602, 0644); if (!step("create /written", f)) return;
  for (u64 i = 0; i < sizeof buf; i++) buf[i] = (u8)(i * 7 + (i >> 8));
  i64 w = S(WRITE, f, buf, sizeof buf), y = S(FSYNC, f, 0, 0); S(CLOSE, f, 0, 0); memset(buf, 0, sizeof buf);
  f = S(OPEN, "/written", 0, 0); i64 r = S(READ, f, buf, sizeof buf); S(CLOSE, f, 0, 0); int same = w == sizeof buf && r == w && !y;
  for (u64 i = 0; same && i < sizeof buf; i++) same = buf[i] == (u8)(i * 7 + (i >> 8));
  step("write, sync and read back 16 KiB", same ? 0 : w < 0 ? w : y < 0 ? y : -5);
}
static void pattern_at(const char *path, int required) {      // tools/mkapfs.sh: a file that fills most of the disk, every 8 bytes of block N are N
  i64 f = S(OPEN, path, 0, 0), r; u64 n = 0, t0 = now_ms(); if (f < 0) { if (required) { head("open "); s(path); result(f); } return; }
  while ((r = S(READ, f, buf, sizeof buf)) == sizeof buf) { for (u64 i = 0; i < sizeof buf; i += 8) if (*(u64 *)(buf + i) != n) { r = -5; break; } if (r < 0) break; n++; }
  S(CLOSE, f, 0, 0); head(path); s(": "); d((i64)(n >> 6)); s(" MiB right, "); d((i64)(now_ms() - t0)); s(" ms"); nl(); step("read the whole pattern", r ? (r < 0 ? r : -5) : n == 16384 ? 0 : -5);
}
static void pattern(void) { pattern_at("/pattern", root_apfs); }
// SHA-256 (FIPS 180-4), for init-rdisk-sha= below.
static const u32 K256[64] = {0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,
  0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,0x983e5152,0xa831c66d,
  0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
  0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,
  0x5b9cca4f,0x682e6ff3,0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
struct sha { u32 h[8]; u64 n; u8 b[64]; };
static u32 ror(u32 x, int r) { return x >> r | x << (32 - r); }
static void sha_block(struct sha *c, const u8 *p) {
  u32 w[64], a[8];
  for (int i = 0; i < 16; i++) w[i] = (u32)p[4 * i] << 24 | (u32)p[4 * i + 1] << 16 | (u32)p[4 * i + 2] << 8 | p[4 * i + 3];
  for (int i = 16; i < 64; i++) w[i] = w[i - 16] + (ror(w[i - 15], 7) ^ ror(w[i - 15], 18) ^ w[i - 15] >> 3) + w[i - 7] + (ror(w[i - 2], 17) ^ ror(w[i - 2], 19) ^ w[i - 2] >> 10);
  for (int i = 0; i < 8; i++) a[i] = c->h[i];
  for (int i = 0; i < 64; i++) {
    u32 t1 = a[7] + (ror(a[4], 6) ^ ror(a[4], 11) ^ ror(a[4], 25)) + ((a[4] & a[5]) ^ (~a[4] & a[6])) + K256[i] + w[i];
    u32 t2 = (ror(a[0], 2) ^ ror(a[0], 13) ^ ror(a[0], 22)) + ((a[0] & a[1]) ^ (a[0] & a[2]) ^ (a[1] & a[2]));
    a[7] = a[6]; a[6] = a[5]; a[5] = a[4]; a[4] = a[3] + t1; a[3] = a[2]; a[2] = a[1]; a[1] = a[0]; a[0] = t1 + t2;
  }
  for (int i = 0; i < 8; i++) c->h[i] += a[i];
}
static void sha_init(struct sha *c) { static const u32 h0[8] = {0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19}; memcpy(c->h, h0, 32); c->n = 0; }
static void sha_add(struct sha *c, const u8 *p, u64 n) { while (n--) { c->b[c->n++ % 64] = *p++; if (!(c->n % 64)) sha_block(c, c->b); } }
static void sha_hex(struct sha *c, char out[65]) {
  u64 bits = c->n * 8; u8 one = 0x80, zero = 0; sha_add(c, &one, 1); while (c->n % 64 != 56) sha_add(c, &zero, 1);
  for (int i = 7; i >= 0; i--) { u8 x = (u8)(bits >> (8 * i)); sha_add(c, &x, 1); }
  for (int i = 0; i < 32; i++) { u8 x = (u8)(c->h[i / 4] >> (24 - 8 * (i % 4))); out[2 * i] = "0123456789abcdef"[x >> 4]; out[2 * i + 1] = "0123456789abcdef"[x & 15]; }
  out[64] = 0;
}
static int bootstr(const char *name, char *out, u64 size);
static u64 bootarg(const char *name, u64 none);
// init-apfs=1 (task K4, tests/roblock.sh): an APFS volume of a disk of the kernel's (the read-only test partition): mounted read-only on /bin
// (after /bin/child has been used), its /pattern read, a write refused; then every /dev/rdiskN is opened for writing, and must refuse.
// init-rdisk-sha=HEX (task K4): every /dev/rdiskN of at most 64 MiB (by its block size and count; the published read-only partition: through
// the BSD node, the whole stack) is read from its start to its end, never further; its size and SHA-256 are logged, and compared with HEX ("match" or "MISMATCH"). Only the hash is
// logged, never the content (the tablet's proinfo holds device identifiers). The disk may appear a little after process 1: up to 30 s.
static void rdisk_hash(void) {
  char want[80]; if (!bootstr("init-rdisk-sha=", want, sizeof want)) return;
  char raw[] = "/dev/rdisk0"; u64 t0 = now_ms(); i64 f0;
  while ((f0 = S(OPEN, raw, 0, 0)) == -2 && now_ms() - t0 < 30000) sleep_ms(100);
  if (f0 >= 0) S(CLOSE, f0, 0, 0);
  for (int n = 0; n < 10; n++) {
    raw[10] = (char)('0' + n); i64 f = S(OPEN, raw, 0, 0); if (f == -2) continue;
    head("read "); s(raw); if (f < 0) { result(f); continue; }
    // The size first (DKIOCGETBLOCKSIZE, DKIOCGETBLOCKCOUNT); a disk over 64 MiB is not read at all, any other exactly to its size.
    u32 bs = 0; u64 blocks = 0; i64 e1 = S(IOCTL, f, 0x40046418, &bs), e2 = S(IOCTL, f, 0x40086419, &blocks);
    if (e1 < 0 || e2 < 0 || !bs) { S(CLOSE, f, 0, 0); s(": size unknown"); result(e1 < 0 ? e1 : e2 < 0 ? e2 : -22); continue; }
    u64 size = blocks * bs;
    if (blocks > (64ULL << 20) / bs) { S(CLOSE, f, 0, 0); s(": "); d((i64)size); s(" bytes, larger than 64 MiB, not hashed"); nl(); continue; }
    struct sha c; sha_init(&c); u64 total = 0; i64 r = 0;
    while (total < size) { u64 left = size - total; if ((r = S(READ, f, buf, left < sizeof buf ? left : sizeof buf)) <= 0) break; total += (u64)r; sha_add(&c, buf, (u64)r); }
    S(CLOSE, f, 0, 0);
    if (r < 0 || total != size) { s(" after "); d((i64)total); s(" of "); d((i64)size); s(" bytes"); result(r < 0 ? r : -5); continue; }
    char hex[65]; sha_hex(&c, hex); int same = len(want) == 64; for (int i = 0; same && i < 64; i++) same = (want[i] | 32) == hex[i];
    s(": "); d((i64)total); s(" bytes, sha256 "); s(hex); s(same ? ", match" : ", MISMATCH"); nl();
  }
}
// init-rdisk-mib=NAME:MIB[,NAME:MIB...] (task K4, the UFS read speed): from the start of the read-only device that Y700RoBlock registered
// as NAME (an SHNGROOT window such as SystemOS or OS, or a partition) MIB MiB are read (never past its end), in 1 MiB reads; its size, whether
// it begins with an APFS container (NXSB at byte 32), the bytes, the time and MB/s are logged. The device is found by its name in
// machdep.y700_roblock ("SystemOS disk0 OS disk2", the driver's own record), never by the order of the BSD names: on the tablet APFS
// attached SystemOS's container as disk1 before OS registered (2026-12-13). Only reads. Up to 60 s in all for the names to appear.
#include "rdisk-names.h"
static u8 big[1 << 20] __attribute__((aligned(16384)));
static void rdisk_speed(void) {
  char list[300]; if (!bootstr("init-rdisk-mib=", list, sizeof list)) return;
  char names[8][32]; u64 mib[8]; int count = len(list) < sizeof list - 1 ? rn_list(list, names, mib) : 0;     // a list cut short is refused
  if (!count) { step("init-rdisk-mib= is NAME:MIB[,NAME:MIB...], at most 8", -22); return; }
  char known[200] = ""; u64 t0 = now_ms();
  for (int n = 0; n < count; n++) {
    char raw[16]; int found;
    while (!(found = ctl("machdep.y700_roblock", known, sizeof known) >= 0 && rn_find(known, names[n], raw)) && now_ms() - t0 < 60000) sleep_ms(100);
    head("speed "); s(names[n]);
    if (!found) { s(": no such device in machdep.y700_roblock ('"); s(known); s("')"); result(-2); continue; }
    s(" "); s(raw); i64 f = S(OPEN, raw, 0, 0); if (f < 0) { result(f); continue; }
    u32 bs = 0; u64 blocks = 0; i64 e1 = S(IOCTL, f, 0x40046418, &bs), e2 = S(IOCTL, f, 0x40086419, &blocks);
    if (e1 < 0 || e2 < 0 || !bs) { S(CLOSE, f, 0, 0); s(": size unknown"); result(e1 < 0 ? e1 : e2 < 0 ? e2 : -22); continue; }
    u64 size = blocks * bs, want = mib[n] << 20, total = 0; if (want > size) want = size;
    i64 r = 0; int nxsb = -1; u64 t1 = now_ms();
    while (total < want) { u64 left = want - total; if ((r = S(READ, f, big, left < sizeof big ? left : sizeof big)) <= 0) break;
      if (nxsb < 0) nxsb = r > 35 && big[32] == 'N' && big[33] == 'X' && big[34] == 'S' && big[35] == 'B'; total += (u64)r; }
    u64 ms = now_ms() - t1; S(CLOSE, f, 0, 0);
    s(": size "); d((i64)size); s(" bytes, NXSB "); s(nxsb < 0 ? "not read" : nxsb ? "yes" : "no"); s(", read "); d((i64)total); s(" bytes in "); d((i64)ms); s(" ms, ");
    if (ms) { u64 x = total * 10 / (ms * 1000); d((i64)(x / 10)); s("."); d((i64)(x % 10)); s(" MB/s"); } else s("too fast to time");
    if (r < 0 || total != want) { s(", stopped early"); result(r < 0 ? r : -5); } else nl();
  }
  head("speed: machdep.y700_roblock is '"); s(known); s("'"); nl();
}
static void apfs_test(void) {
  if (bootarg("init-apfs=", 0) != 1) return;
  static u64 args[160];                                          // struct apfs_mount_args: the device's path first, apfs_flags, the mount mode
  char dev[] = "/dev/disk0s1", raw[] = "/dev/rdisk0"; i64 r = -2; u32 mode = 1;
  for (int n = 0; n < 10 && r < 0; n++) {
    dev[9] = (char)('0' + n);
    for (mode = 1; ; mode--) {
      memset(args, 0, sizeof args); args[0] = (u64)dev; ((u32 *)args)[4] = mode;
      r = sys(MOUNT, (u64)"apfs", (u64)"/bin", 1, (u64)args, 0, 0, 0);   // 1: MNT_RDONLY
      if (r != -2) { head("mount "); s(dev); s(" (apfs, mount mode "); d(mode); s(") read-only on /bin"); result(r); }
      if (r >= 0 || r == -2 || !mode) break;
    }
  }
  if (r < 0) { step("mount an APFS volume of a disk read-only on /bin", r); return; }
  mounts(); pattern_at("/bin/pattern", 1);
  i64 e = S(OPEN, "/bin/written", 0x0602, 0644); step("the test volume refuses to be written", e == -30 ? 0 : e < 0 ? e : -1);
  for (int n = 0; n < 10; n++) {
    raw[10] = (char)('0' + n); i64 f = S(OPEN, raw, 2, 0); if (f == -2) continue;   // 2: O_RDWR
    head("open "); s(raw); s(" for writing: "); if (f < 0) { s("refused, errno "); d(-f); } else { s("OPENED"); S(CLOSE, f, 0, 0); } nl();
  }
}
static int bootstr(const char *name, char *out, u64 size) {      // the word after NAME (which ends in =) in the boot arguments
  static char a[2048]; if (ctl("kern.bootargs", a, sizeof a) < 0) return 0;
  for (u64 i = 0, n = len(name); a[i]; i++) {
    if (i && a[i - 1] != ' ' && a[i - 1] != '\t') continue;
    u64 j = 0; while (j < n && a[i + j] == name[j]) j++; if (j < n) continue;
    u64 k = 0; for (const char *p = a + i + n; *p && *p != ' ' && *p != '\t' && k + 1 < size; p++) out[k++] = *p;
    out[k] = 0; return k > 0;
  }
  return 0;
}
static u64 bootarg(const char *name, u64 none) {               // the number after NAME (which ends in =) in the boot arguments, decimal or 0x;
  static char a[2048]; i64 r = ctl("kern.bootargs", a, sizeof a); if (r < 0) { step("read the boot arguments", r); return none; }   // anything else FAILED
  for (u64 i = 0, n = len(name); a[i]; i++) {
    if (i && a[i - 1] != ' ' && a[i - 1] != '\t') continue;
    u64 j = 0; while (j < n && a[i + j] == name[j]) j++; if (j < n) continue;
    const char *p = a + i + n; u64 v = 0, base = 10, digits = 0; if (p[0] == '0' && p[1] == 'x') { base = 16; p += 2; }
    for (;; p++, digits++) {
      u64 c = (u8)*p, l = c | 32, x = c >= '0' && c <= '9' ? c - '0' : l >= 'a' && l <= 'f' ? l - 'a' + 10 : 99;
      if (digits && (!c || c == ' ' || c == '\t')) return v;
      if (x >= base || (v = v * base + x) > 0xffffffff) { step(name, -22); return none; }
    }
  }
  return none;
}
static u64 cpus;                                               // the cores the boot arguments ask for, one bit each
static void cores(void) {                                      // a kernel thread starts the other cores, sometimes after process 1: wait up to 10 s
  cpus = (bootarg("sheng-smp=", 0) == 1 ? bootarg("smp-mask=", 255) | 1 : 1) & 255; u64 t0 = now_ms(); i64 want = 0, up;
  for (int i = 0; i < 8; i++) want += cpus >> i & 1;
  while ((up = number("hw.activecpu")) < want && now_ms() - t0 < 10000) sleep_ms(20);
  head("waited "); d((i64)(now_ms() - t0)); s(" ms for the cores, "); d(up); s(" of "); d(want); s(" active"); nl();
}
static int spread_bad;                                        // a child did not start, did not end in time or ended in another way
static u64 spread(u64 count, u64 until) {                                // children that all compute for a while; which CPUs did they run on?
  if (count > 64) count = 64;
  u64 mask = 0, brk = bootarg("init-break=", 0); i64 pid[64];   // init-break=: tests/smp.sh, 1 no fork, 2 a signal, 3 a child that hangs
  for (u64 i = 0; i < count; i++) { pid[i] = brk == 1 && i == 1 ? -35 : fork_(); if (!pid[i]) { if (brk == 2 && i == 1) *(volatile int *)8 = 0; while (brk == 3 && i == 1) sleep_ms(1000); u64 e = now_ms() + 400, c, m = 0; while (now_ms() < e) { __asm__ volatile("mrs %0, tpidr_el0" : "=r"(c)); m |= 1ULL << (c & 7); } S(EXIT, m, 0, 0); } }   // the exit code holds 8 CPUs
  for (u64 i = 0; i < count; i++) {
    int st = 0; i64 w = pid[i]; if (w < 0) { spread_bad = 1; step("start a child", w); continue; }
    while (!(w = sys(WAIT4, (u64)pid[i], (u64)&st, 1, 0, 0, 0, 0)) && now_ms() < until) sleep_ms(5);   // 1: WNOHANG
    if (w == pid[i] && !(st & 127) && st >> 8 & 255) { mask |= st >> 8 & 255; continue; }
    spread_bad = 1; if (!w) { step("a child did not end in time", -60); S(KILL, pid[i], 9, 1); } else step("a child ended by itself", w < 0 ? w : -5);
  }
  return mask;
}
__attribute__((used, noreturn)) static void start(u64 *sp) {
  const char *me = sp[0] ? (const char *)sp[1] : "";
  if (len(me) == 10 && me[1] == 'b') { head("/bin/child runs, exec works"); nl(); S(EXIT, 42, 0, 0); }
  i64 c = S(OPEN, "/dev/console", 2, 0); for (int i = 0; c >= 0 && i < 3; i++) S(DUP2, c, i, 0);
  head("process 1 started from the memory disk"); nl();
  show("kern.version"); show("kern.osversion"); show("hw.model"); cores();
  head("memory "); d(number("hw.memsize") >> 20); s(" MiB, CPUs "); d(number("hw.ncpu")); s(" configured, "); d(number("hw.activecpu")); s(" active"); nl();
  mounts(); list("/"); pattern(); writes();
  i64 p = fork_(); if (!p) { const char *av[] = {"/bin/child", 0}, *ev[] = {0}; i64 r = S(EXECVE, "/bin/child", av, ev); step("exec /bin/child", r); S(EXIT, 1, 0, 0); }
  int st = 0; i64 w = p < 0 ? p : wait_(p, &st); step("start a child and collect its exit code 42", w < 0 ? w : st == 42 << 8 ? 0 : -5);
  // Writing the log to the screen takes a core about 80 ms a line on the tablet, without preemption: one round can miss that core. New rounds
  // start for up to 5 s, and nothing is waited for after 8 s; a child that is still there is reported and killed. The 60 s reset does not depend on it.
  i64 n = number("hw.ncpu"); u64 m = 0, t1 = now_ms(); int k = 0, rounds = 0; do { m |= spread(n > 0 ? (u64)n * 4 : 4, t1 + 8000); rounds++; } while (!spread_bad && (m & cpus) != cpus && now_ms() - t1 < 5000);
  head("children ran on CPUs"); for (int i = 0; i < 64; i++) if (m >> i & 1) { s(" "); d(i); k++; } s(", "); d(k); s(" in all, rounds: "); d(rounds); nl();
  u64 t0 = now_ms(); sleep_ms(1000); u64 dt = now_ms() - t0; head("a sleep of 1000 ms took "); d((i64)dt); nl();
  apfs_test(); rdisk_speed(); rdisk_hash();
  head("ALL STEPS DONE"); nl();
  for (u64 i = 0;; i++) { sleep_ms(10000); head("alive "); d((i64)(i + 1) * 10); s(" s"); nl(); }
}
__attribute__((naked, used)) void _start(void) { __asm__ volatile("mov x0, sp\n\tand sp, x0, #-16\n\tb %0" :: "i"(start)); }
