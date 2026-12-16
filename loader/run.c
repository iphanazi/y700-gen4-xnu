// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 test runner. Loaded once per boot by a guarded GRUB entry while \y700\run\go exists and \y700\run\done does not.
//   first boot  : records \y700\run\ran, then does the test named in \y700\run\mode ("retain", "bite", "xnu" or "speed")
//   second boot : records \y700\run\done, copies the retained log area to \y700\run\retained.bin and goes back to Linux
// Each marker is written and checked before anything else is attempted, so a hang later on cannot bring the same boot back.
// Writes only below \y700\run\ on the partition it was loaded from, and only files. disk.h reads blocks of that same card, and has no way to write any.
#include "y.h"
#define KEEP_PA   0xaff800000ULL      // ordinary RAM on the Y700 [0xaff800000, 0xb00000000), excluded by y700-memory.json
#define KEEP_SIZE 0x800000ULL
// Layout (8 MiB ending at TOP): 0 pstore ring (64 KiB), 0x10000 the kernel's 16 voted log copies (log-copies=, 16 * 0x7ef00),
// 0x7ff000 this program's page (also log-copies + 0x7ef000 for reset-test=hang).
#define COPIES    0x10000ULL
#define COPY_SIZE 0x7ef00ULL
#define PAGE_OFF  0x7ff000ULL
_Static_assert(COPIES + 16ULL * COPY_SIZE == PAGE_OFF && PAGE_OFF + 4096ULL == KEEP_SIZE, "keep layout");
#define WORDS     (PAGE_OFF / 4)
#define MAGIC     0x3150454b30303759ULL
typedef struct { u64 magic, beat, limit, armed[4], total; } KEEP;
#define RET(x) (0x8000000000000000ULL | (x))
static BS *bs; static H img_; static FIL *root; static LOADED *li; static u64 keepPA = KEEP_PA;

static u64 smc(u64 f, u64 a, u64 b) {
  register u64 x0 __asm__("x0") = f, x1 __asm__("x1") = a, x2 __asm__("x2") = b, x3 __asm__("x3") = 0;
  __asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3) :: "x4","x5","x6","x7","x8","x9","x10","x11","x12","x13","x14","x15","x16","x17","memory");
  return x0;
}
static u64 now(void) { __asm__ volatile("isb"); return RD("cntvct_el0"); }
static u64 hz(void) { return RD("cntfrq_el0"); }
static int qcom(void) { return (RD("midr_el1") >> 24 & 255) == 0x51; }
static void clean(u64 a, u64 n) {
  u64 l = 4ULL << (RD("ctr_el0") >> 16 & 15), e = a + n; __asm__ volatile("dsb sy");
  for (a &= ~(l - 1); a < e; a += l) __asm__ volatile("dc civac, %0" :: "r"(a)); __asm__ volatile("dsb sy\n\tisb");
}
static int exists(C16 *n) { FIL *f; if (root->open(root, &f, n, 1, 0)) return 0; f->close(f); return 1; }
static ST load(C16 *n, u64 limit, u8 **out, u64 *size) {       // whole file into fresh pages
  static GUID fi = {0x09576e92,0x6d3f,0x11d2,{0x8e,0x39,0,0xa0,0xc9,0x69,0x72,0x3b}};
  FIL *f; u64 info[64], k = sizeof info, p = 0; ST r = root->open(root, &f, n, 1, 0); if (r) return r;
  r = f->gi(f, &fi, &k, info); u64 sz = info[1];
  if (!r && (!sz || sz > limit)) r = RET(4);
  if (!r) r = bs->allocPages(0, 2, (sz + 4095) >> 12, &p);
  for (u64 at = 0; !r && at < sz;) { u64 c = sz - at > (4 << 20) ? 4 << 20 : sz - at, w = c; bs->watchdog(180, 0x10000, 0, 0); r = f->read(f, &c, (void *)(p + at)); if (!r && c != w) r = RET(7); at += w; }
  f->close(f); if (!r) { *out = (u8 *)p; *size = sz; } return r;
}
static void reset_now(void) {
  s("reset\n"); bs->stall(1500000); if (st->rs) st->rs->reset(0, 0, 0, 0);
  if (qcom()) smc(0x84000009, 0, 0);
}
static int mark(C16 *n) { return !save(root, n, "x\n", 2) && exists(n); }
static ST finish(const char *why) {                            // no second chance: Linux next
  s(why); s("\n"); int ok = mark(L"\\y700\\run\\done"); s(ok ? "done marker ok\n" : "done marker FAILED\n");
  save(root, L"\\y700\\run\\log2.txt", log_, ln); bs->stall(3000000); return RET(21);   // GRUB continues with its fallback entry, Linux
}
// Gunyah's watchdog (Linux drivers/watchdog/gunyah_wdt.c). Returns 1 when every call was accepted.
static int arm(u64 bark, u64 bite, u64 *rc) {
  if (!qcom()) { for (int i = 0; i < 4; i++) rc[i] = 99; return 0; }
  rc[0] = smc(0x86000006, 0, 0); rc[1] = smc(0x86000008, bark, bite); rc[2] = smc(0x86000005, 3, 0); rc[3] = smc(0x86000007, 0, 0);
  return (long long)rc[0] >= 0 && !(rc[0] >> 31 & 1) && !(u32)rc[1] && !(u32)rc[2] && !(u32)rc[3];
}
static void arms(u64 *rc) { s("watchdog status/set/control/ping "); for (int i = 0; i < 4; i++) { x(rc[i]); ch(' '); } s("\n"); }
static u32 pat(u64 i) { u32 v = (u32)i * 2654435761u + 0x59373030u; return v ^ v >> 15; }

static void drill(int bite) {                                  // fill the area, then reset or let the watchdog do it
  KEEP *k = (KEEP *)(keepPA + PAGE_OFF); u32 *w = (u32 *)keepPA; u64 rc[4]; volatile u32 *vote = (u32 *)(keepPA + PAGE_OFF + 2048);
  for (u64 i = 0; i < WORDS; i++) w[i] = pat(i);
  memset(k, 0, 4096); k->magic = MAGIC; k->limit = bite ? 90 : 0;
  clean(keepPA, KEEP_SIZE);
  if (!bite) { s("retain: pattern written\n"); save(root, L"\\y700\\run\\log1.txt", log_, ln); reset_now(); return; }
  bs->watchdog(0, 0, 0, 0);
  int ok = arm(20000, 23000, rc); arms(rc); memcpy(k->armed, rc, 32); clean((u64)k, 4096);
  s(ok ? "bite: hanging on purpose, expect a reset after 23 s\n" : "bite: watchdog refused, resetting\n");
  save(root, L"\\y700\\run\\log1.txt", log_, ln); if (!ok) { reset_now(); return; }
  u64 t = now(), f = hz(); __asm__ volatile("msr daifset, #15");
  while (k->beat < k->limit) { if (now() - t >= f) { t += f; k->beat++; for (int i = 0; i < 512; i++) vote[i] = k->beat; clean((u64)k, 4096); } }
  smc(0x84000009, 0, 0); for (;;) __asm__ volatile("wfi");
}
#include "xnu.h"

static ST collect(char mode) {                                 // the area decays a little during a reset, so nothing here trusts one copy
  KEEP *k = (KEEP *)(keepPA + PAGE_OFF); u32 *w = (u32 *)keepPA, *vote = (u32 *)(keepPA + PAGE_OFF + 2048); u64 bits = 0;
  s("second boot, mode "); ch(mode); s(", reading the retained area at "); x(keepPA); s("\n");
  s("save retained.bin "); x(save(root, L"\\y700\\run\\retained.bin", (void *)keepPA, KEEP_SIZE)); s("\n");
  u32 beat = 0; for (int b = 0; b < 32; b++) { int c = 0; for (int i = 0; i < 512; i++) c += vote[i] >> b & 1; if (c > 256) beat |= 1u << b; }
  if (mode == 's') return finish("speed test done, see log1.txt");
  if (mode != 'x') {
    for (u64 i = 0; i < WORDS; i++) bits += (u64)__builtin_popcount(w[i] ^ pat(i));
    s("wrong bits "); d(bits); s(" of "); d(WORDS * 32); s("  seconds alive after arming "); d(beat); s("\n");
  } else { s("loader page "); x(k->magic); ch(' '); x(k->beat); s("  seconds alive after the kernel stopped (reset-test=hang) "); d(beat); s("\n"); }
  return finish("collected");
}
ST EfiMain(H img, SYS *sys) {
  st = sys; bs = st->bs; img_ = img; bs->watchdog(180, 0x10000, 0, 0);
  if (st->out) st->out->clear(st->out);
  s("=== Y700 RUNNER v6 ===\n");
  FS *fs; ST r = bs->handleProto(img, &gLI, (void **)&li); if (!r) r = bs->handleProto(li->dev, &gFS, (void **)&fs); if (!r) r = fs->vol(fs, &root);
  if (r) { s("no volume "); x(r); s("\n"); bs->stall(3000000); return r; }
  int second = exists(L"\\y700\\run\\ran");
  if (!mark(second ? L"\\y700\\run\\done" : L"\\y700\\run\\ran")) { s("cannot record this run; not starting\n"); bs->stall(3000000); return RET(21); }
#ifdef HANG_FIRST
  if (!second) for (;;) __asm__ volatile("yield");
#endif
#ifdef HANG_SECOND
  if (second) for (;;) __asm__ volatile("yield");
#endif
  // Own the log area before anything else can. In the emulator it sits at [0x7f800000, 0x80000000).
  if (!qcom()) keepPA = 0x7f800000ULL;
  u64 p = keepPA; ST own = bs->allocPages(2, 0, KEEP_SIZE >> 12, &p);
  s("log area "); x(own); s("\n");
  u8 *m = 0; u64 mn = 0; r = load(L"\\y700\\run\\mode", 4096, &m, &mn);
  if (second) return collect(r ? '?' : (char)m[0]);
  if (r) return finish("no mode file");
  if (own) return finish("log area is in use; not starting");
  if (m[0] == 'r') drill(0); else if (m[0] == 'b') drill(1); else if (m[0] == 'x') xnu(); else if (m[0] == 's') speed(); else return finish("unknown mode");
  return finish("test returned");
}
