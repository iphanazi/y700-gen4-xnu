// SPDX-License-Identifier: BSD-2-Clause-Patent
// Loads \y700\run\BOOT.BIN (the reference's boot_bundle: four sizes, command line, Mach-O, Apple device tree, memory
// disk, trust cache; the last two may be empty; a large disk is a file of its own, disk.h) and enters the kernel
// the way the reference's DarwinLoader.c does. Everything is checked before ExitBootServices; a failed check goes back to Linux.
#define MB2 0x200000ULL
#define UP(v, a) (((v) + (a) - 1) & ~((u64)(a) - 1))
typedef struct { u32 kernel, tree, seed, trust; char cmd[1024]; } BUNDLE;
typedef struct { u16 rev, ver; u32 p0; u64 vbase, pbase, msize, top, video[6]; u32 mach, p1; u64 dt; u32 dtlen; char cmd[1024]; u32 p2; u64 flags, actual; } BARGS;
_Static_assert(__builtin_offsetof(BARGS, video) == 0x28 && __builtin_offsetof(BARGS, dt) == 0x60 && __builtin_offsetof(BARGS, cmd) == 0x6c && __builtin_offsetof(BARGS, actual) == 0x478 && sizeof(BARGS) == 0x480, "boot_args");
typedef struct { u64 va, size, off, file; u32 prot; } SEG;
static SEG seg[64]; static u32 nseg; static u64 kbase, kend, kentry;
static u32 r4(const u8 *p) { u32 v; memcpy(&v, p, 4); return v; }
static u64 r8(const u8 *p) { u64 v; memcpy(&v, p, 8); return v; }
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
// Walk the Apple device tree; find NAME in the node called NODE at depth ND. Returns 0 on a malformed tree.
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
static u8 *slot(u8 *t, u64 n, const char *name) { u32 l; u8 *v = find(t, n, "memory-map", 2, name, &l); return v && l == 16 ? v : 0; }   // {address, size}
// The display node (bundle.sh DISPLAY_ON=1) must name the framebuffer that the kernel gets in its boot arguments. Base 0 (the emulator's tree) is filled in;
// other numbers than the firmware's mean that this tree is for another screen. A tree without the node is fine.
static int display(u8 *t, u64 n, u64 *video, u64 size) {
  static const char *name[5] = {"framebuffer-base", "framebuffer-size", "framebuffer-stride", "framebuffer-width", "framebuffer-height"};
  u64 real[5] = {video[0], size, video[2], video[3], video[4]}, has[5]; u8 *v[5]; u32 l; int same_ = 1;
  if (!find(t, n, "gop-display", 2, "name", &l)) return 1;
  for (int i = 0; i < 5; i++) { v[i] = find(t, n, "gop-display", 2, name[i], &l); if (!v[i] || l != (i < 2 ? 8 : 4)) { s("bad display node\n"); return 0; } has[i] = i < 2 ? r8(v[i]) : r4(v[i]); }
  if (!has[0]) for (int i = 0; i < 5; i++) memcpy(v[i], &real[i], i < 2 ? 8 : 4);
  else { for (int i = 0; i < 5; i++) if (i != 1 && has[i] != real[i]) same_ = 0; if (has[1] < real[2] * real[4]) same_ = 0; }
  s("display node "); x(r8(v[0])); ch(' '); d(r4(v[3])); ch('x'); d(r4(v[4])); s(" row "); d(r4(v[2])); s(" size "); x(r8(v[1])); s(same_ ? "\n" : ": not the firmware's screen; not starting\n"); return same_;
}
// What the loader fills, [a, e), must lie in the kernel's memory [lo, hi), clear of its holes (the N bytes of darwinboot-memory-excluded at EX) and of the log.
// The firmware's own map does not tell: in the emulator it has the holes as free memory.
static int allowed(const char *what, u64 a, u64 e, u64 lo, u64 hi, const u8 *ex, u32 n) {
  int ok = a < e && a >= lo && e <= hi && (e <= keepPA || a >= keepPA + KEEP_SIZE);
  for (u32 i = 0; i < n; i += 16) if (a < r8(ex + i) + r8(ex + i + 8) && r8(ex + i) < e) ok = 0;
  if (!ok) { s(what); ch(' '); x(a); ch('-'); x(e); s(" is not all memory for the kernel; not starting\n"); } return ok;
}
static int freed(MD *m) { return !(m->attr >> 63) && (m->type == 7 || (m->type >= 1 && m->type <= 4)); }

__attribute__((naked, noinline, aligned(64))) static void enter(u64 args, u64 entry, u64 mem, u64 size, u64 fb, u64 fbn) {
  __asm__ volatile(                                            // the reference's DarwinEnter: green bar, clean, MMU and caches off, jump
    "msr daifset, #15\n cbz x4, 2f\n lsr x9, x5, #4\n bic x9, x9, #7\n cbz x9, 2f\n mov w10, #0xFF00\n movk w10, #0xFF00, lsl #16\n mov x11, x4\n"
    "3: stp w10, w10, [x11], #8\n subs x9, x9, #8\n b.hi 3b\n dsb sy\n"
    "2: add x5, x2, x3\n mrs x6, ctr_el0\n ubfx x6, x6, #16, #4\n mov x7, #4\n lsl x6, x7, x6\n sub x7, x6, #1\n bic x4, x2, x7\n dsb sy\n"
    "1: dc civac, x4\n add x4, x4, x6\n cmp x4, x5\n b.lo 1b\n dsb sy\n ic iallu\n dsb sy\n isb\n"
    "mrs x4, sctlr_el1\n bic x4, x4, #1\n bic x4, x4, #4\n bic x4, x4, #0x1000\n msr sctlr_el1, x4\n isb\n tlbi vmalle1\n dsb sy\n isb\n br x1\n");
}
#include "disk.h"
static void xnu(void) {
  u8 *b = 0; u64 bn = 0, t1 = now(); ST r = load(L"\\y700\\run\\BOOT.BIN", 768ULL << 20, &b, &bn);
  if (r) { s("BOOT.BIN "); x(r); s("\n"); return; }
  s("BOOT.BIN "); d(bn >> 20); s(" MB in "); d(ms(t1)); s(" ms\n");
  BUNDLE *B = (BUNDLE *)b; u8 *k = b + sizeof *B, *t0 = k + B->kernel;
  if (bn < sizeof *B || (u64)sizeof *B + B->kernel + B->tree + B->seed + B->trust != bn || B->seed & 4095 || B->cmd[1023]) { s("bad bundle\n"); return; }
  const char *e = macho(k, B->kernel); if (e) { s(e); s("\n"); return; }
  u32 l, lo, lx, lb; u8 *span_ = chosen(t0, B->tree, "darwinboot-memory-size", &l), *out0 = chosen(t0, B->tree, "darwinboot-memory-outside", &lo),
      *ex = chosen(t0, B->tree, "darwinboot-memory-excluded", &lx), *base_ = chosen(t0, B->tree, "y700-main-base", &lb);
  if (!span_ || l != 8 || !out0 || lo != 2048 || !ex || lx % 16 || !base_ || lb != 8) { s("device tree lacks the memory map\n"); return; }
  const char *ram = slot(t0, B->tree, "PackedRAMDisk") ? "PackedRAMDisk" : "RAMDisk";   // K1: the desktop's packed Data seed (NativeRamBlock)
  if ((B->seed && !slot(t0, B->tree, ram)) || (B->trust && !slot(t0, B->tree, "TrustCache"))) { s("device tree lacks the memory disk's slots\n"); return; }
  u64 span = r8(span_), base = r8(base_), slide = kbase & (MB2 - 1), pa = base + slide;
  u64 args = UP(pa + kend - kbase, 0x4000), tree = args + 4096, disk = UP(tree + B->tree, 4096), tc = disk + B->seed, top = UP(tc + B->trust, 0x4000);
  u64 room = top + span / 64 - base; room = UP(room, MB2);     // the kernel bootstraps its tables right after the loaded data
  s("kernel va "); x(kbase); ch('-'); x(kend); s(" entry "); x(kentry); s("\nload pa "); x(pa); s(" args "); x(args); s(" top "); x(top); s(" span "); x(span); s("\n");
  if (!allowed("kernel window", base, base + room, base, base + span, ex, lx)) return;
  u64 a = base; r = bs->allocPages(2, 1, room >> 12, &a); if (r) { s("kernel window is in use "); x(r); s("\n"); return; }
  memset((void *)base, 0, top - base);
  for (u32 i = 0; i < nseg; i++) bs->stall(0), memcpy((void *)(pa + seg[i].va - kbase), k + seg[i].off, seg[i].file);
  memcpy((void *)tree, t0, B->tree);
  u64 put[2][3] = {{disk, B->seed, (u64)ram}, {tc, B->trust, (u64)"TrustCache"}}; u8 *from = t0 + B->tree;
  for (int i = 0; i < 2; i++) if (put[i][1]) { memcpy((void *)put[i][0], from, put[i][1]); from += put[i][1]; memcpy(slot((u8 *)tree, B->tree, (char *)put[i][2]), put[i], 16); s((char *)put[i][2]); ch(' '); x(put[i][0]); ch(' '); x(put[i][1]); s("\n"); }
  GOP *g = 0; if (bs->locProto(&gGOP, 0, (void **)&g) || !g || !g->mode || !g->mode->info || !g->mode->base || g->mode->info->fmt > 1) { s("no usable GOP\n"); return; }
  GINFO *gi = g->mode->info; if (g->mode->fbsz < (u64)gi->ppl * 4 * gi->h || gi->ppl < gi->w) { s("the framebuffer is smaller than its picture; not starting\n"); return; }
  u64 hole = 0; for (u32 i = 0; i < lx; i += 16) hole += r8(ex + i + 8);
  BARGS *A = (BARGS *)args; A->rev = A->ver = 2; A->pbase = base; A->vbase = kbase - slide; A->msize = span; A->actual = span - hole; A->top = top;
  A->dt = A->vbase + tree - base; A->dtlen = B->tree; memcpy(A->cmd, B->cmd, 1024);
  A->video[0] = g->mode->base; A->video[1] = 1; A->video[2] = (u64)gi->ppl * 4; A->video[3] = gi->w; A->video[4] = gi->h; A->video[5] = 32;
  s("args: "); s(B->cmd); s("\nvideo "); x(A->video[0]); ch(' '); d(gi->w); ch('x'); d(gi->h); s(" row "); d(A->video[2]); s("\n");
  if (!display((u8 *)tree, B->tree, A->video, g->mode->fbsz) || !disk_apart((u8 *)tree, B->tree, A)) return;
  // The final map decides which low memory the kernel may have; the span itself must be free except for its holes.
  u8 *ex1 = chosen((u8 *)tree, B->tree, "darwinboot-memory-excluded", &lx), *out = chosen((u8 *)tree, B->tree, "darwinboot-memory-outside", &lo);
  memset((void *)keepPA, 0, KEEP_SIZE);                        // start the kernel's log ring empty
  for (int i = 1; i < 16; i += 2) memset((void *)(keepPA + COPIES + i * COPY_SIZE), 255, COPY_SIZE);   // odd copies are inverted
  KEEP *K = (KEEP *)(keepPA + PAGE_OFF); K->magic = 0x31554e5830303759ULL;
  // SET_TIME takes at most 32768 ms (reference machine_routines.c). The kernel takes the watchdog over at EARLY_BOOT.
  u64 rc[4] = {0}; int ok = arm(30000, 32000, rc); arms(rc);
  if (qcom() && !ok) { s("no watchdog, so a hang would need the power button; not starting\n"); return; }
  memcpy(K->armed, rc, 32);
  s("entering the kernel\n"); save(root, L"\\y700\\run\\log1.txt", log_, ln); show = 0;
  u64 runs[128][2]; u32 nr; 
  for (int tr = 0; ; tr++) {
    u64 sz = sizeof map, key, ds; u32 dv; if (bs->getMap(&sz, map, &key, &ds, &dv)) goto back;
    for (u64 o = 0; o + ds <= sz; o += ds) { MD *m = (MD *)(map + o); u64 lo_ = m->pa, hi = m->pa + (m->pages << 12);
      if (freed(m) || hi <= base || lo_ >= base + span) continue;
      int in = 0; for (u32 i = 0; i < lx; i += 16) if (lo_ >= r8(ex1 + i) && hi <= r8(ex1 + i) + r8(ex1 + i + 8)) in = 1;
      if (!in) { show = 1; s("firmware holds "); x(lo_); ch('-'); x(hi); s(" inside the kernel's memory\n"); goto back; } }
    nr = 0;
    for (u32 i = 0; i < 2048; i += 16) { u64 c = r8(out0 + i), lim = c + r8(out0 + i + 8);
      while (c < lim) { int present = 0, held = 0; u64 nx = lim;
        for (u64 o = 0; o + ds <= sz; o += ds) { MD *m = (MD *)(map + o); u64 q = m->pa, z = q + (m->pages << 12); if (!m->pages) continue;
          if (q > c) { if (q < nx) nx = q; continue; } if (c >= z) continue; present = 1; held |= !freed(m); if (z < nx) nx = z; }
        if (present && !held) { if (nr && runs[nr - 1][0] + runs[nr - 1][1] == c) runs[nr - 1][1] += nx - c; else if (nr < 128) { runs[nr][0] = c; runs[nr++][1] = nx - c; } }
        c = nx; } }
    memset(out, 0, 2048); memcpy(out, runs, nr * 16);
    r = bs->exitBS(img_, key); if (!r) break; if (tr > 4) goto back;
  }
  K->beat = 1; clean(keepPA, KEEP_SIZE); clean((u64)li->base, li->size);
  if (qcom()) smc(0x86000007, 0, 0);
  enter(args, pa + kentry - kbase, base, top - base, A->video[0], A->video[2] * A->video[4]);
  __builtin_unreachable();
back:
  show = 1; if (qcom()) smc(0x86000005, 2, 0); s("not started\n");
}
