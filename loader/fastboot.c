// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 fastboot loader: the kernel of a boot image that Lenovo's ABL starts with `fastboot boot` (docs/fastboot.md). It does what loader/xnu.h does
// after BOOT.BIN is in memory, without UEFI: BOOT.BIN (unchanged, tools/bundle.sh) is the payload behind this program, ABL's device tree stands in
// for the UEFI memory map, and the framebuffer that ABL leaves running stands in for GOP. Nothing here reads or writes storage.
//   checks       : the kernel's memory (the tree's span, less its holes) and the log area must be RAM in ABL's tree and clear of every /reserved-memory
//                  region; on any failure, or an exception, the log page says why and the tablet resets (the emulator stops).
//   relocation   : when ABL placed this image where the kernel or the log area goes, it copies itself higher up and starts again.
//   kernel entry : as loader/xnu.h: Mach-O segments, boot arguments, tree, memory disk and trust cache, the 16-copy log area, the watchdog, then enter().
// Ported from: loader/xnu.h and loader/run.c (this repository: macho, adt, display, the log area, the watchdog, enter); the device tree walk from
// onepluspad-2pro-macos@403128f:boot/stage0/stage0_fdt.h, and its build rules (MMU off: byte loads where unaligned, no SIMD) from boot/stage0/Makefile
// (BSD-2-Clause-Patent); CRC-32 from loader/disk.h.
typedef unsigned char u8; typedef unsigned short u16; typedef unsigned int u32; typedef unsigned long long u64;
#define MB2 0x200000ULL
#define UP(v, a) (((v) + (a) - 1) & ~((u64)(a) - 1))
#define RD(r) ({ u64 v_; __asm__ volatile("mrs %0, " r : "=r"(v_)); v_; })

// With the MMU off every access is to Device memory, which faults when unaligned: copies use the widest unit both ends allow, through volatile pointers
// so that the compiler neither merges nor replaces them.
static void cp(void *d, const void *s, u64 n) {
  u8 *p = d; const u8 *q = s; u64 g = 8; while (g > 1 && (((u64)p - (u64)q) & (g - 1))) g >>= 1;
  while (n && ((u64)p & (g - 1))) { *(volatile u8 *)p++ = *(const volatile u8 *)q++; n--; }
  if (g == 8) for (; n >= 8; n -= 8, p += 8, q += 8) *(volatile u64 *)p = *(const volatile u64 *)q;
  else if (g == 4) for (; n >= 4; n -= 4, p += 4, q += 4) *(volatile u32 *)p = *(const volatile u32 *)q;
  else if (g == 2) for (; n >= 2; n -= 2, p += 2, q += 2) *(volatile u16 *)p = *(const volatile u16 *)q;
  while (n--) *(volatile u8 *)p++ = *(const volatile u8 *)q++;
}
static void fill(void *d, int c, u64 n) {
  u8 *p = d; u64 w = (u8)c * 0x0101010101010101ULL;
  while (n && ((u64)p & 7)) { *(volatile u8 *)p++ = (u8)c; n--; }
  for (; n >= 8; n -= 8, p += 8) *(volatile u64 *)p = w;
  while (n--) *(volatile u8 *)p++ = (u8)c;
}
void *memcpy(void *d, const void *s, u64 n) { cp(d, s, n); return d; }
void *memset(void *d, int c, u64 n) { fill(d, c, n); return d; }
void *memmove(void *d, const void *s, u64 n) {               // only the relocation needs overlap; it never overlaps (pick_room), but be safe
  if ((u64)d <= (u64)s || (u64)d >= (u64)s + n) { cp(d, s, n); return d; }
  u8 *p = (u8 *)d + n; const u8 *q = (const u8 *)s + n; while (n--) *(volatile u8 *)--p = *(const volatile u8 *)--q; return d;
}

// ---- the log: a text in the log page (loader/run.c: KEEP page at 0x7ff000), read back from retained.bin by tools/fastboot-image.py log ----
#define KEEP_SIZE 0x800000ULL
#define COPIES    0x10000ULL
#define COPY_SIZE 0x7ef00ULL
#define PAGE_OFF  0x7ff000ULL
#define TEXT_OFF  0x100ULL               // the text: "Y7FBLOG1", u32 length, u32 0, then the characters; up to the vote area at 0x800
#define TEXT_MAX  (0x800ULL - TEXT_OFF - 16)
_Static_assert(COPIES + 16ULL * COPY_SIZE == PAGE_OFF && PAGE_OFF + 4096ULL == KEEP_SIZE, "keep layout");
typedef struct { u64 magic, beat, limit, armed[4], total; } KEEP;
#define MAGIC_XNU 0x31554e5830303759ULL   // "Y700XNU1": as loader/xnu.h, the kernel was entered
#define MAGIC_NO  0x4f4e424630303759ULL   // "Y700FBNO": this loader refused or crashed; the reason is in the text
static u64 keepPA; static char text[2048]; static u64 tn; static int keep_ok;   // keep_ok: ABL's tree shows the log area as free RAM
static void ch(char c) { if (tn < sizeof text) text[tn++] = c; }
static void s(const char *p) { while (*p) ch(*p++); }
static void x(u64 v) { s("0x"); int i = 60; while (i > 0 && !((v >> i) & 15)) i -= 4; for (; i >= 0; i -= 4) ch("0123456789abcdef"[(v >> i) & 15]); }
static void d(u64 v) { char b[24]; int i = 0; do b[i++] = '0' + v % 10; while (v /= 10); while (i) ch(b[--i]); }

static u64 smc(u64 f, u64 a, u64 b) {                          // loader/run.c
  register u64 x0 __asm__("x0") = f, x1 __asm__("x1") = a, x2 __asm__("x2") = b, x3 __asm__("x3") = 0;
  __asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3) :: "x4","x5","x6","x7","x8","x9","x10","x11","x12","x13","x14","x15","x16","x17","memory");
  return x0;
}
static int qcom(void) { return (RD("midr_el1") >> 24 & 255) == 0x51; }
static void clean(u64 a, u64 n) {
  u64 l = 4ULL << (RD("ctr_el0") >> 16 & 15), e = a + n; __asm__ volatile("dsb sy");
  for (a &= ~(l - 1); a < e; a += l) __asm__ volatile("dc civac, %0" :: "r"(a)); __asm__ volatile("dsb sy\n\tisb");
}
// Gunyah's watchdog (Linux drivers/watchdog/gunyah_wdt.c), as loader/run.c arms it. Returns 1 when every call was accepted.
static int arm(u64 bark, u64 bite, u64 *rc) {
  if (!qcom()) { for (int i = 0; i < 4; i++) rc[i] = 99; return 0; }
  rc[0] = smc(0x86000006, 0, 0); rc[1] = smc(0x86000008, bark, bite); rc[2] = smc(0x86000005, 3, 0); rc[3] = smc(0x86000007, 0, 0);
  return (long long)rc[0] >= 0 && !(rc[0] >> 31 & 1) && !(u32)rc[1] && !(u32)rc[2] && !(u32)rc[3];
}
static u64 fb, fbn, img, isize;                                // the screen, once ABL's tree has shown it is there (0: none); this image
static int meets(u64 a, u64 e, u64 b, u64 f) { return a < f && b < e; }
static void put_text(u64 magic) {                              // not over this image, should ABL have put it there
  if (!keep_ok || meets(keepPA + PAGE_OFF, keepPA + KEEP_SIZE, img, img + isize)) return;   // never into memory not known to be ours
  u8 *t = (u8 *)(keepPA + PAGE_OFF + TEXT_OFF); u64 n = tn < TEXT_MAX ? tn : TEXT_MAX; u32 hdr[2] = {(u32)n, 0};
  cp(t, "Y7FBLOG1", 8); cp(t + 8, hdr, 8); cp(t + 16, text, n); KEEP *K = (KEEP *)(keepPA + PAGE_OFF); K->magic = magic;
  clean(keepPA + PAGE_OFF, 4096);
}
__attribute__((noreturn)) static void stop(const char *why) {    // refuse: say why, a red band on the screen, then back to the normal boot
  s(why); s("\nnot started\n"); put_text(MAGIC_NO);
  if (fb) { for (u64 i = 0; i < fbn / 8; i += 4) *(volatile u32 *)(fb + i) = 0xffff0000; clean(fb, fbn / 8); }
  if (qcom()) { smc(0x86000007, 0, 0); u64 t = RD("cntvct_el0"), f = RD("cntfrq_el0"); while (RD("cntvct_el0") - t < 5 * f) {} smc(0x84000009, 0, 0); }   // 5 s to see it, then PSCI SYSTEM_RESET
  for (;;) __asm__ volatile("wfi");                              // the emulator: tests/fastboot-boot.sh reads the page
}
void exception(u64 esr, u64 elr, u64 far, u64 n) {
  s("exception "); d(n); s(" esr "); x(esr); s(" elr "); x(elr); s(" far "); x(far); stop("");
}

// ---- ABL's device tree (only read): RAM, reserved regions, the command line ----
// The token walk with its checks is stage0_fdt.h's (byte loads only, so it runs safely with the MMU off).
#define NMEM 64
#define NRES 160
// resmap: 1 no-map; resdisp: a /reserved-memory child that is positively the display's splash buffer (its name or its label says so); never /memreserve/
static u64 mem[NMEM][2], res[NRES][2]; static char resname[NRES][20]; static u32 nmem, nres, resmap[NRES], resdisp[NRES]; static u64 fdt_size; static char bootargs[160];
static u32 be4(const u8 *p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }
static u64 cells(const u8 *p, u32 n) { u64 v = 0; for (u32 i = 0; i < n; i++) v = v << 32 | be4(p + 4 * i); return v; }
static int streq(const u8 *a, const char *b) { while (*b && *a == (u8)*b) a++, b++; return !*b && !*a; }
static int prefix(const u8 *a, const char *b) { while (*b && *a == (u8)*b) a++, b++; return !*b && (!*a || *a == '@'); }
// The splash buffer's names: splash-region@fc800000 in this tablet's tree (inputs/y700-live.dtb) and tb322fc's, splash_region with the label
// cont_splash_region in Qualcomm's trees (onepluspad-2pro-macos@403128f:tools/boot-hook.py ensure_splash_dtb).
static int splash_name(const u8 *n) { return prefix(n, "splash-region") || prefix(n, "splash_region") || prefix(n, "cont-splash-region") || prefix(n, "cont_splash_region"); }
static int okay(const u8 *v, u32 n) { return !v || (n == 5 && streq(v, "okay")) || (n == 3 && streq(v, "ok")); }   // a /memory bank: no status = okay
static int disabled(const u8 *v, u32 n) { return v && n == 9 && streq(v, "disabled"); }   // a reservation is ignored only when disabled; any other status reserves
// Appends the (address, size) tuples of a reg property; anything that is not a whole number of tuples fails the tree.
static const char *tuples(const u8 *v, u32 n, u32 ac, u32 sc, u64 (*to)[2], u32 *k, u32 cap, int isres, const u8 *name, int nomap, int disp) {
  if (!ac || ac > 2 || !sc || sc > 2) return "unsupported #address-cells or #size-cells";
  if (!n || n % (4 * (ac + sc))) return "a reg property is not a whole number of (address, size) pairs";
  for (u32 o = 0; o < n; o += 4 * (ac + sc)) { u64 a = cells(v + o, ac), z = cells(v + o + 4 * ac, sc); if (!z) continue;
    if (a + z < a) return "a reg range wraps"; if (*k == cap) return "too many ranges in the device tree";
    to[*k][0] = a; to[*k][1] = a + z;
    if (isres) { resmap[*k] = nomap; resdisp[*k] = disp; int i = 0; for (; i < 19 && name[i] && name[i] != '@'; i++) resname[*k][i] = name[i]; resname[*k][i] = 0; }
    ++*k; }
  return 0;
}
static const char *fdt_read(const u8 *f) {
  if (!f || be4(f) != 0xd00dfeedu) return "no device tree from the bootloader";
  u32 total = be4(f + 4), pos = be4(f + 8), strings = be4(f + 12), ssize = be4(f + 32), size = be4(f + 36), depth = 0, end;
  if (total < 40 || total > (64u << 20) || be4(f + 20) < 17 || be4(f + 24) > 17 || pos < 40 || pos % 4 || size % 4 || strings < pos || strings > total ||
      size > strings - pos || ssize > total - strings) return "bad device tree header";
  fdt_size = total; end = pos + size;
  for (u32 o = be4(f + 16); ; o += 16) {                       // the memory reservation block (/memreserve/): reserved, never the screen
    if (o < 40 || o > total - 16 || o % 8) return "bad device tree header";
    u64 a = cells(f + o, 2), z = cells(f + o + 8, 2); if (!z) break;
    if (a + z < a || nres == NRES) return "bad /memreserve/"; res[nres][0] = a; res[nres][1] = a + z; resmap[nres] = 1; resdisp[nres] = 0; cp(resname[nres], "/memreserve/", 13); nres++; }
  u32 ac = 2, sc = 1, rac = 2, rsc = 1, node = 0;              // node at depth 2: 1 memory, 2 reserved-memory, 3 chosen; 4 = a reserved region at depth 3
  const u8 *regp = 0, *stat = 0, *name = 0; u32 regn = 0, statn = 0; int nomap = 0, label = 0;
  while (pos < end) {
    u32 tok = be4(f + pos); pos += 4;
    if (tok == 1) {                                            // FDT_BEGIN_NODE
      const u8 *n = f + pos; u32 l = 0; while (pos + l < end && n[l]) l++; if (pos + l == end || depth > 30) return "bad device tree";
      depth++;
      if (depth == 2) { node = prefix(n, "memory") ? 1 : streq(n, "reserved-memory") ? 2 : streq(n, "chosen") ? 3 : 0; regp = stat = 0; }
      if (depth == 3 && node == 2) { node = 4; regp = stat = 0; nomap = label = 0; name = n; }
      pos += (l + 4) & ~3u;
    } else if (tok == 2) {                                     // FDT_END_NODE: a node's properties are all known now
      if (!depth) return "bad device tree";
      const char *e = 0;
      if (depth == 3 && node == 4) { if (regp && !disabled(stat, statn)) e = tuples(regp, regn, rac, rsc, res, &nres, NRES, 1, name, nomap, splash_name(name) || label); node = 2; }
      else if (depth == 2 && node == 1 && regp && okay(stat, statn)) e = tuples(regp, regn, ac, sc, mem, &nmem, NMEM, 0, 0, 0, 0);
      if (e) return e;
      if (depth == 2) node = 0;
      depth--;
    } else if (tok == 3) {                                     // FDT_PROP
      if (!depth || end - pos < 8) return "bad device tree";
      u32 n = be4(f + pos), nm = be4(f + pos + 4); pos += 8; if (n > end - pos || nm >= ssize) return "bad device tree";
      const u8 *pn = f + strings + nm, *v = f + pos; { u32 k = nm; while (k < ssize && f[strings + k]) k++; if (k == ssize) return "bad device tree strings"; }
      if (depth == 1 && streq(pn, "#address-cells")) { if (n != 4) return "bad #address-cells"; ac = be4(v); }
      if (depth == 1 && streq(pn, "#size-cells")) { if (n != 4) return "bad #size-cells"; sc = be4(v); }
      if (depth == 2 && node == 2 && streq(pn, "#address-cells")) { if (n != 4) return "bad #address-cells"; rac = be4(v); }
      if (depth == 2 && node == 2 && streq(pn, "#size-cells")) { if (n != 4) return "bad #size-cells"; rsc = be4(v); }
      if ((depth == 2 && node == 1) || (depth == 3 && node == 4)) {
        if (streq(pn, "reg")) { regp = v; regn = n; }
        if (streq(pn, "status")) { stat = v; statn = n; }
        if (node == 4 && streq(pn, "no-map")) nomap = 1;
        if (node == 4 && streq(pn, "label") && n == 19 && streq(v, "cont_splash_region")) label = 1;
      }
      if (depth == 2 && node == 3 && streq(pn, "bootargs")) { u32 i = 0; for (; i + 1 < sizeof bootargs && i < n && v[i]; i++) bootargs[i] = v[i]; bootargs[i] = 0; }
      pos += (n + 3) & ~3u;
    } else if (tok == 9) return depth ? "bad device tree" : 0;  // FDT_END
    else if (tok != 4) return "bad device tree";               // FDT_NOP
  }
  return "bad device tree";
}
static int covered(u64 a, u64 e) {                              // [a, e) is RAM in ABL's tree
  for (u64 c = a; c < e;) { u64 nx = c; for (u32 i = 0; i < nmem; i++) if (mem[i][0] <= c && c < mem[i][1] && mem[i][1] > nx) nx = mem[i][1]; if (nx == c) return 0; c = nx; }
  return 1;
}
static int clear(const char *what, u64 a, u64 e) {               // RAM and no reserved region in it
  int ok = covered(a, e);
  if (!ok) { s(what); ch(' '); x(a); ch('-'); x(e); s(" is not all RAM in the bootloader's tree\n"); }
  for (u32 i = 0; i < nres; i++) if (a < res[i][1] && res[i][0] < e) { ok = 0; s(what); s(" meets reserved "); s(resname[i]); ch(' '); x(res[i][0]); ch('-'); x(res[i][1]); s(resmap[i] ? " no-map\n" : "\n"); }
  return ok;
}

// ---- the payload: a header page (tools/fastboot-image.py) and BOOT.BIN, whole or without its zero pages ----
typedef struct { char magic[8]; u32 format, page; u64 size, data, nstored; u32 crc, npages; u64 fb, fbsize; u32 fbw, fbh, fbrow, hcrc; } PAY;   // hcrc: CRC-32 of these 80 bytes with hcrc 0
_Static_assert(sizeof(PAY) == 80, "payload header");
extern const u8 payload[] __attribute__((visibility("hidden")));
static const u8 *bitmap, *pages, *raw; static PAY P;
static u32 crc(const u8 *p, u64 n) {                            // CRC-32 as in zlib, by the processor's instruction (loader/disk.h); n is a multiple of 8
  u32 c = ~0u; for (; n; n -= 8, p += 8) __asm__(".arch_extension crc\n\tcrc32x %w0, %w0, %1" : "+r"(c) : "r"(*(const volatile u64 *)p)); return ~c;
}
static int bit(u64 i) { return bitmap[i >> 3] >> (i & 7) & 1; }
// Bytes [off, off + n) of BOOT.BIN to dst. A missing page is zeros, which need not be written into memory that is zero already.
static void get(u64 off, u64 n, void *dst, int zeroed) {
  u8 *t = dst; if (!n) return; if (raw) { cp(t, raw + off, n); return; }
  u64 pg = off >> 12, rank = 0, i = 0; for (; i + 8 <= pg; i += 8) rank += (u64)__builtin_popcount(bitmap[i >> 3]); for (; i < pg; i++) rank += (u64)bit(i);
  while (n) { u64 in = off & 4095, c = 4096 - in; if (c > n) c = n;
    if (bit(pg)) cp(t, pages + (rank++ << 12) + in, c); else if (!zeroed) fill(t, 0, c);
    t += c; off += c; n -= c; pg++; }
}

// ---- from loader/xnu.h, unchanged but for the file reads ----
typedef struct { u32 kernel, tree, seed, trust; char cmd[1024]; } BUNDLE;
typedef struct { u16 rev, ver; u32 p0; u64 vbase, pbase, msize, top, video[6]; u32 mach, p1; u64 dt; u32 dtlen; char cmd[1024]; u32 p2; u64 flags, actual; } BARGS;
_Static_assert(__builtin_offsetof(BARGS, video) == 0x28 && __builtin_offsetof(BARGS, dt) == 0x60 && __builtin_offsetof(BARGS, cmd) == 0x6c && __builtin_offsetof(BARGS, actual) == 0x478 && sizeof(BARGS) == 0x480, "boot_args");
typedef struct { u64 va, size, off, file; u32 prot; } SEG;
static SEG seg[64]; static u32 nseg; static u64 kbase, kend, kentry;
static u32 r4(const u8 *p) { u32 v; cp(&v, p, 4); return v; }
static u64 r8(const u8 *p) { u64 v; cp(&v, p, 8); return v; }
static int same(const char *a, const char *b) { while (*a && *a == *b) a++, b++; return *a == *b; }
static const char *macho(const u8 *k, u64 n) {
  if (n < 32 || r4(k) != 0xfeedfacf || r4(k + 4) != 0x100000c) return "not an arm64 Mach-O";
  u32 type = r4(k + 12), cmds = r4(k + 16); u64 end = 32 + (u64)r4(k + 20), o = 32; int entry = 0, exec = 0;
  if ((type != 2 && type != 12) || end > n) return "unexpected Mach-O type or size";
  nseg = 0; kbase = ~0ULL; kend = 0;
  for (u32 i = 0; i < cmds; i++) {
    if (end - o < 8) return "bad load command";
    u32 c = r4(k + o), l = r4(k + o + 4); if (l < 8 || l & 7 || l > end - o) return "bad load command";
    if (c == 0x19 && l >= 72 && r8(k + o + 32)) {
      if (nseg == 64) return "too many segments";
      SEG *g = &seg[nseg++]; *g = (SEG){r8(k + o + 24), r8(k + o + 32), r8(k + o + 40), r8(k + o + 48), r4(k + o + 60)};
      if (g->file > g->size || g->off > n || g->file > n - g->off || g->size > 0x10000000 || g->va > ~0ULL - g->size) return "bad segment";
      if (g->va < kbase) kbase = g->va; if (g->va + g->size > kend) kend = g->va + g->size;
    } else if (c == 5) { if (entry || l != 288 || r4(k + o + 8) != 6 || r4(k + o + 12) != 68) return "bad entry"; kentry = r8(k + o + 272); entry = 1; }
    o += l;
  }
  if (!entry || !nseg || o != end) return "no entry point";
  for (u32 i = 0; i < nseg; i++) { if (kentry >= seg[i].va && kentry - seg[i].va < seg[i].file && seg[i].prot & 4) exec = 1;
    for (u32 j = 0; j < i; j++) if (seg[i].va < seg[j].va + seg[j].size && seg[j].va < seg[i].va + seg[i].size) return "overlapping segments"; }
  return exec && !(kentry & 3) && !(kbase & 4095) && kend - kbase < 0x10000000 ? 0 : "bad kernel layout";
}
static int adt(u8 *t, u64 n, u64 *o, int depth, const char *node, int nd, const char *name, u8 **val, u32 *len) {
  if (depth > 64 || n - *o < 8) return 0;
  u32 props = r4(t + *o), kids = r4(t + *o + 4); *o += 8; int hit = 0; u8 *v = 0; u32 vl = 0; u64 nl = 1; while (node[nl - 1]) nl++;
  for (u32 i = 0; i < props; i++) {
    if (n - *o < 36) return 0; const char *p = (char *)t + *o; u32 l = r4(t + *o + 32); *o += 36;
    if (p[31] || l > n - *o) return 0;
    if (depth == nd && same(p, "name") && l == nl && !t[*o + l - 1] && same((char *)t + *o, node)) hit = 1;
    if (same(p, name)) { v = t + *o; vl = l; }
    *o += UP(l, 4); if (*o > n) return 0;
  }
  if (hit && v) { *val = v; *len = vl; }
  for (u32 i = 0; i < kids; i++) if (!adt(t, n, o, depth + 1, node, nd, name, val, len)) return 0;
  return 1;
}
static u8 *find(u8 *t, u64 n, const char *node, int nd, const char *name, u32 *len) { u64 o = 0; u8 *v = 0; *len = 0; return adt(t, n, &o, 0, node, nd, name, &v, len) && o == n ? v : 0; }
static u8 *chosen(u8 *t, u64 n, const char *name, u32 *len) { return find(t, n, "chosen", 1, name, len); }
static u8 *slot(u8 *t, u64 n, const char *name) { u32 l; u8 *v = find(t, n, "memory-map", 2, name, &l); return v && l == 16 ? v : 0; }
// The display node (bundle.sh DISPLAY_ON=1) must name the screen the kernel gets in its boot arguments. Base 0 (the emulator's tree) is filled in.
static int display(u8 *t, u64 n, u64 *video, u64 size) {
  static const char name[5][20] = {"framebuffer-base", "framebuffer-size", "framebuffer-stride", "framebuffer-width", "framebuffer-height"};
  u64 real[5] = {video[0], size, video[2], video[3], video[4]}, has[5]; u8 *v[5]; u32 l; int same_ = 1;
  if (!find(t, n, "gop-display", 2, "name", &l)) return 1;
  if (!video[0]) { s("the tree has a display node but there is no screen\n"); return 0; }
  for (int i = 0; i < 5; i++) { v[i] = find(t, n, "gop-display", 2, name[i], &l); if (!v[i] || l != (i < 2 ? 8u : 4u)) { s("bad display node\n"); return 0; } has[i] = i < 2 ? r8(v[i]) : r4(v[i]); }
  if (!has[0]) for (int i = 0; i < 5; i++) cp(v[i], &real[i], i < 2 ? 8 : 4);
  else { for (int i = 0; i < 5; i++) if (i != 1 && has[i] != real[i]) same_ = 0; if (has[1] < real[2] * real[4] || has[1] > real[1]) same_ = 0; }   // no larger than what was checked
  s("display node "); x(r8(v[0])); ch(' '); d(r4(v[3])); ch('x'); d(r4(v[4])); s(" row "); d(r4(v[2])); s(" size "); x(r8(v[1])); s(same_ ? "\n" : ": not this screen\n"); return same_;
}
__attribute__((naked, noinline, aligned(64))) static void enter(u64 args, u64 entry, u64 mem_, u64 size, u64 fb_, u64 fbn_) {
  __asm__ volatile(                                            // loader/xnu.h, the reference's DarwinEnter: green bar, clean, MMU and caches off, jump
    "msr daifset, #15\n cbz x4, 2f\n lsr x9, x5, #4\n bic x9, x9, #7\n cbz x9, 2f\n mov w10, #0xFF00\n movk w10, #0xFF00, lsl #16\n mov x11, x4\n"
    "3: stp w10, w10, [x11], #8\n subs x9, x9, #8\n b.hi 3b\n dsb sy\n"
    "2: add x5, x2, x3\n mrs x6, ctr_el0\n ubfx x6, x6, #16, #4\n mov x7, #4\n lsl x6, x7, x6\n sub x7, x6, #1\n bic x4, x2, x7\n dsb sy\n"
    "1: dc civac, x4\n add x4, x4, x6\n cmp x4, x5\n b.lo 1b\n dsb sy\n ic iallu\n dsb sy\n isb\n"
    "mrs x4, sctlr_el1\n bic x4, x4, #1\n bic x4, x4, #4\n bic x4, x4, #0x1000\n msr sctlr_el1, x4\n isb\n tlbi vmalle1\n dsb sy\n isb\n br x1\n");
}

static u8 khead[0x10000], tbuf[0x80000];                       // the kernel's load commands and the tree, read before anything is placed
// The lowest 2 MiB block of [lo, hi) with N bytes that meet none of the excluded holes or the AVOID ranges.
static u64 pick_room(u64 lo, u64 hi, u64 n, const u8 *ex, u32 lx, u64 (*avoid)[2], int na) {
  for (u64 a = UP(lo, MB2); a + n <= hi && a + n > a; a += MB2) { int bad = 0;
    for (u32 i = 0; i < lx; i += 16) if (meets(a, a + n, r8(ex + i), r8(ex + i) + r8(ex + i + 8))) bad = 1;
    for (int i = 0; i < na; i++) if (meets(a, a + n, avoid[i][0], avoid[i][1])) bad = 1;
    if (!bad) return a; }
  return 0;
}

u64 fastboot_main(const u8 *fdt, const u8 *head) {
  keepPA = qcom() ? 0xaff800000ULL : 0x7f800000ULL;            // as loader/run.c; bundle.sh's pstore-console and log-copies point here
  u64 rc[4] = {0}; int dog = arm(30000, 32000, rc);            // first: a hang from here on ends in a reset after 32 s
  nmem = nres = 0; raw = 0; fb = fbn = 0; keep_ok = 0;                      // after a move the copy starts again with the first run's values; its log goes on
  img = (u64)head; isize = r8(head + 16); u64 el = RD("CurrentEL") >> 2 & 3;
  s("=== Y700 FASTBOOT LOADER v1 ===\nimage "); x(img); s(" size "); x(isize); s(" EL"); d(el); s(" tree "); x((u64)fdt);
  s("\nwatchdog "); for (int i = 0; i < 4; i++) { x(rc[i]); ch(' '); } ch('\n');
  if (qcom() && !dog) stop("no watchdog, so a hang would need the power button");
  if (el != 1) stop("not at EL1");
  const char *e = fdt_read(fdt); if (e) stop(e);
  s("tree "); x(fdt_size); s(" bytes, RAM"); for (u32 i = 0; i < nmem; i++) { ch(' '); x(mem[i][0]); ch('-'); x(mem[i][1]); } s(", "); d(nres); s(" reserved\nbootargs: "); s(bootargs); ch('\n');
  keep_ok = clear("log area", keepPA, keepPA + KEEP_SIZE) && !meets(keepPA, keepPA + KEEP_SIZE, (u64)fdt, (u64)fdt + fdt_size);
  if (!keep_ok) stop("the log area is not free RAM in the bootloader's tree");   // with no text: the page is not ours to write

  // The payload, checked before anything is read from it.
  u64 poff = (u64)(payload - head); cp(&P, payload, sizeof P);
  u32 hc = P.hcrc; P.hcrc = 0; int m8 = 1; for (int i = 0; i < 8; i++) m8 &= P.magic[i] == "Y7FBPAY1"[i];
  if (!m8 || crc((const u8 *)&P, sizeof P) != hc) stop("bad payload header (magic or its CRC)");
  if (P.page != 4096 || isize < poff + 4096 || !P.data || P.data > isize - poff - 4096 || P.data & 7 || P.format > 1 || P.size < sizeof(BUNDLE) || P.size > (1ULL << 34))
    stop("bad payload header");
  const u8 *data = payload + 4096; u32 c = crc(data, P.data); s("payload "); d(P.data); s(" bytes, crc "); x(c); ch('\n');
  if (c != P.crc) stop("the payload is damaged");
  if (P.format) { u64 bm = UP(((u64)P.npages + 7) / 8, 4096); bitmap = data; pages = data + bm;
    if (!P.npages || P.npages != UP(P.size, 4096) / 4096 || !P.nstored || P.nstored > P.npages || bm > P.data || P.data - bm != P.nstored * 4096) stop("bad payload header");
    u64 k = 0; for (u64 i = 0; i < P.npages; i++) k += (u64)bit(i); if (k != P.nstored) stop("bad payload bitmap"); }
  else { raw = data; if (P.size > P.data) stop("bad payload header"); }

  // The screen (tools/fastboot-image.py: on the Y700 the 1904x3040 one at 0xfc800000, 0x2b00000 bytes, that the UEFI loader found; tools/mkadt.py).
  // XNU needs one: without it the boot progress bar asserts (pexpert/arm/pe_init.c). All of it, as the payload header gives its size (which the
  // display node passes on, as run.efi passes GOP's), must be positively the display in ABL's tree: inside one /reserved-memory child named as the
  // splash buffer, and no other reservation in it; or plain RAM that nobody reserved. Nothing is drawn before it has passed every check (fb stays 0).
  u64 fbA = P.fb, fbE = P.fb + P.fbsize; int where = -1;
  if (!P.fb || P.fb & 4095 || P.fbrow & 15 || !P.fbw || !P.fbh || P.fbrow < (u64)P.fbw * 4 || P.fbsize < (u64)P.fbrow * P.fbh || fbE < fbA) stop("no usable screen in the payload header");
  for (u32 i = 0; i < nres; i++) if (resdisp[i] && res[i][0] <= fbA && fbE <= res[i][1]) where = (int)i;
  for (u32 i = 0; i < nres; i++) if ((int)i != where && meets(fbA, fbE, res[i][0], res[i][1])) {
    s("screen meets reserved "); s(resname[i]); ch(' '); x(res[i][0]); ch('-'); x(res[i][1]); ch('\n'); where = -2; }
  if (where == -1 && covered(fbA, fbE)) where = NRES;
  if (where < 0) stop("the screen is neither the bootloader's splash region nor plain RAM");
  s("screen "); x(fbA); ch('-'); x(fbE); ch(' '); d(P.fbw); ch('x'); d(P.fbh); if (where == NRES) s(" in plain RAM\n"); else { s(" is reserved "); s(resname[where]); ch('\n'); }
  if (meets(fbA, fbE, img, img + isize) || meets(fbA, fbE, (u64)fdt, (u64)fdt + fdt_size) || meets(fbA, fbE, keepPA, keepPA + KEEP_SIZE))
    stop("the screen meets this image, the bootloader's tree or the log area");

  // loader/xnu.h from here, BOOT.BIN read through get().
  BUNDLE B; if (P.size < sizeof B) stop("bad bundle"); get(0, sizeof B, &B, 0);
  if (P.size < sizeof B || (u64)sizeof B + B.kernel + B.tree + B.seed + B.trust != P.size || B.seed & 4095 || B.cmd[1023]) stop("bad bundle");
  if (B.tree > sizeof tbuf) stop("the tree is too large for this loader");
  get(sizeof B, B.kernel < sizeof khead ? B.kernel : sizeof khead, khead, 0);
  if (32 + (u64)r4(khead + 20) > sizeof khead) stop("the kernel's load commands are too large for this loader");
  e = macho(khead, B.kernel); if (e) stop(e);
  u64 kfile = sizeof B; get(kfile + B.kernel, B.tree, tbuf, 0); u8 *t0 = tbuf;
  u32 l, lo, lx, lb; u8 *span_ = chosen(t0, B.tree, "darwinboot-memory-size", &l), *out0 = chosen(t0, B.tree, "darwinboot-memory-outside", &lo),
      *ex = chosen(t0, B.tree, "darwinboot-memory-excluded", &lx), *base_ = chosen(t0, B.tree, "y700-main-base", &lb);
  if (!span_ || l != 8 || !out0 || lo != 2048 || !ex || lx % 16 || !base_ || lb != 8) stop("device tree lacks the memory map");
  if (chosen(t0, B.tree, "y700-disk", &l)) stop("a disk of its own file (DISK_APART=1) cannot be read here; put it into BOOT.BIN");
  const char *ram = slot(t0, B.tree, "PackedRAMDisk") ? "PackedRAMDisk" : "RAMDisk";
  if ((B.seed && !slot(t0, B.tree, ram)) || (B.trust && !slot(t0, B.tree, "TrustCache"))) stop("device tree lacks the memory disk's slots");
  u64 span = r8(span_), base = r8(base_), slide = kbase & (MB2 - 1), pa = base + slide;
  u64 args = UP(pa + kend - kbase, 0x4000), tree = args + 4096, disk = UP(tree + B.tree, 4096), tc = disk + B.seed, top = UP(tc + B.trust, 0x4000);
  u64 room = top + span / 64 - base; room = UP(room, MB2);     // the kernel bootstraps its tables right after the loaded data
  s("kernel va "); x(kbase); ch('-'); x(kend); s(" entry "); x(kentry); s("\nload pa "); x(pa); s(" args "); x(args); s(" top "); x(top); s(" span "); x(span); ch('\n');

  // ABL's tree in place of the UEFI map: the kernel's memory less its holes, and the log area, must be RAM that nobody reserved.
  if (!span || base + span < base || base & (MB2 - 1)) stop("bad kernel span");
  int ok = room <= span;
  for (u32 i = 0; i < lx; i += 16) if (meets(base, base + room, r8(ex + i), r8(ex + i) + r8(ex + i + 8))) { ok = 0; s("the kernel window meets a hole\n"); }   // loader/xnu.h allowed()
  if (meets(keepPA, keepPA + KEEP_SIZE, base, base + room)) { ok = 0; s("the log area meets the kernel window\n"); }
  for (u64 c0 = base; c0 < base + span;) { u64 nx = base + span; int hole = 0;
    for (u32 i = 0; i < lx; i += 16) { u64 a = r8(ex + i), z = a + r8(ex + i + 8); if (a <= c0 && c0 < z) { hole = 1; nx = z; break; } if (a > c0 && a < nx) nx = a; }
    if (!hole && !clear("kernel memory", c0, nx)) ok = 0;
    c0 = nx; }
  if (!ok) stop("the kernel's memory is not free in the bootloader's tree");
  { int inhole = 0; for (u32 i = 0; i < lx; i += 16) if (r8(ex + i) <= fbA && fbE <= r8(ex + i) + r8(ex + i + 8)) inhole = 1;
    if (meets(fbA, fbE, base, base + span) && !inhole) stop("the screen lies in the kernel's memory"); }

  // This image must lie clear of the kernel's window and of the log area; ABL picks the place, so move when it does not.
  if (meets(img, img + isize, base, base + room) || meets(img, img + isize, keepPA, keepPA + KEEP_SIZE)) {
    u64 av[4][2] = {{img, img + isize}, {keepPA, keepPA + KEEP_SIZE}, {(u64)fdt, (u64)fdt + fdt_size}, {fbA, fbE}};
    u64 to = pick_room(base + room, base + span, isize, ex, lx, av, 4);
    if (!to) stop("no room to move this image to");
    s("moving this image to "); x(to); ch('\n');
    memmove((void *)to, head, isize); clean(to, isize);
    return to;                                                 // fastboot.S starts the copy
  }

  fb = fbA; fbn = (u64)P.fbrow * P.fbh;                        // every check passed: from here on the screen may be drawn on

  fill((void *)base, 0, top - base);
  for (u32 i = 0; i < nseg; i++) get(kfile + seg[i].off, seg[i].file, (void *)(pa + seg[i].va - kbase), 1);
  cp((void *)tree, t0, B.tree);
  u64 put[2][3] = {{disk, B.seed, kfile + B.kernel + B.tree}, {tc, B.trust, kfile + B.kernel + B.tree + B.seed}};
  for (int i = 0; i < 2; i++) if (put[i][1]) { u64 v[2] = {put[i][0], put[i][1]}; get(put[i][2], put[i][1], (void *)put[i][0], 1);
    cp(slot((u8 *)tree, B.tree, i ? "TrustCache" : ram), v, 16); s(i ? "TrustCache " : ram); ch(' '); x(put[i][0]); ch(' '); x(put[i][1]); ch('\n'); }
  u64 hole = 0; for (u32 i = 0; i < lx; i += 16) hole += r8(ex + i + 8);
  BARGS *A = (BARGS *)args; A->rev = A->ver = 2; A->pbase = base; A->vbase = kbase - slide; A->msize = span; A->actual = span - hole; A->top = top;
  A->dt = A->vbase + tree - base; A->dtlen = B.tree; cp(A->cmd, B.cmd, 1024);
  A->video[0] = fb; A->video[1] = 1; A->video[2] = P.fbrow; A->video[3] = P.fbw; A->video[4] = P.fbh; A->video[5] = 32;
  s("args: "); s(B.cmd); s("\nvideo "); x(A->video[0]); ch(' '); d(A->video[3]); ch('x'); d(A->video[4]); s(" row "); d(A->video[2]); ch('\n');
  if (!display((u8 *)tree, B.tree, A->video, P.fbsize)) stop("the display node does not match the screen");
  // No low memory outside the span for the kernel yet: loader/xnu.h takes it from the UEFI map, which is gone here (docs/fastboot.md).
  fill(chosen((u8 *)tree, B.tree, "darwinboot-memory-outside", &lo), 0, 2048);
  fill((void *)keepPA, 0, KEEP_SIZE);                          // start the kernel's log ring empty
  for (int i = 1; i < 16; i += 2) fill((void *)(keepPA + COPIES + i * COPY_SIZE), 255, COPY_SIZE);   // odd copies are inverted
  KEEP *K = (KEEP *)(keepPA + PAGE_OFF); cp(K->armed, rc, 32);
  s("entering the kernel\n"); put_text(MAGIC_XNU); K->beat = 1; clean(keepPA, KEEP_SIZE);
  if (qcom()) smc(0x86000007, 0, 0);
  enter(args, pa + kentry - kbase, base, top - base, A->video[0], A->video[2] * A->video[4]);
  __builtin_unreachable();
}
