// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// Shared freestanding UEFI definitions and the on-screen log.
typedef unsigned char u8; typedef unsigned short u16; typedef unsigned int u32; typedef unsigned long long u64;
typedef u64 ST; typedef void *H; typedef u16 C16;
typedef struct { u32 a; u16 b, c; u8 d[8]; } GUID;
typedef struct { u64 sig; u32 rev, size, crc, rsv; } HDR;
typedef struct CONOUT { void *reset; ST (*out)(struct CONOUT *, C16 *); void *test, *query, *setmode, *attr; ST (*clear)(struct CONOUT *); } CONOUT;
typedef struct { GUID g; void *t; } CFG;
typedef struct { u32 type, pad; u64 pa, va, pages, attr; } MD;
typedef struct {
  HDR h; void *raiseTpl, *restoreTpl;
  ST (*allocPages)(u32, u32, u64, u64 *); ST (*freePages)(u64, u64); ST (*getMap)(u64 *, void *, u64 *, u64 *, u32 *);
  ST (*allocPool)(u32, u64, void **); ST (*freePool)(void *);
  void *ev[6]; void *inst, *reinst, *uninst; ST (*handleProto)(H, GUID *, void **); void *rsv, *regNotify, *locHandle, *locPath, *instCfg;
  void *loadImg, *startImg, *exit, *unload; ST (*exitBS)(H, u64); void *mono; ST (*stall)(u64); ST (*watchdog)(u64, u64, u64, void *);
  void *conn, *disc, *openP, *closeP, *openInfo, *protoPer; ST (*locHB)(u32, GUID *, void *, u64 *, H **); ST (*locProto)(GUID *, void *, void **);
} BS;
typedef struct { HDR h; void *t[4]; void *setVA, *conv; void *v[3]; void *mono; void (*reset)(u32, ST, u64, void *); } RS;
typedef struct { HDR h; C16 *vendor; u32 rev, pad; H inH; void *in; H outH; CONOUT *out; H errH; void *err; RS *rs; BS *bs; u64 ncfg; CFG *cfg; } SYS;
typedef struct { u32 rev; H parent; SYS *st; H dev; void *path, *rsv; u32 optSize; void *opt; void *base; u64 size; } LOADED;
typedef struct FILE_ { u64 rev; ST (*open)(struct FILE_ *, struct FILE_ **, C16 *, u64, u64); ST (*close)(struct FILE_ *); ST (*del)(struct FILE_ *); ST (*read)(struct FILE_ *, u64 *, void *); ST (*write)(struct FILE_ *, u64 *, void *); void *gp, *sp; ST (*gi)(struct FILE_ *, GUID *, u64 *, void *); void *si; ST (*flush)(struct FILE_ *); } FIL;
typedef struct FS { u64 rev; ST (*vol)(struct FS *, FIL **); } FS;
typedef struct { u32 ver, w, h, fmt, m[4], ppl; } GINFO;
typedef struct { u32 max, mode; GINFO *info; u64 sz, base, fbsz; } GMODE;
typedef struct { void *q, *s, *b; GMODE *mode; } GOP;
static GUID gLI = {0x5B1B31A1,0x9562,0x11d2,{0x8E,0x3F,0,0xA0,0xC9,0x69,0x72,0x3B}};
static GUID gFS = {0x964e5b22,0x6459,0x11d2,{0x8e,0x39,0,0xa0,0xc9,0x69,0x72,0x3b}};
static GUID gGOP = {0x9042a9de,0x23dc,0x4a38,{0x96,0xfb,0x7a,0xde,0xd0,0x80,0x51,0x6a}};
static GUID gDT = {0xb1b621d5,0xf19c,0x41a5,{0x83,0x0b,0xd9,0x15,0x2c,0x69,0xaa,0xe0}};
static SYS *st; static char log_[131072]; static u64 ln; static u8 map[262144];
void *memset(void *d, int c, u64 n) { volatile u8 *p = d; while (n--) *p++ = c; return d; }
void *memcpy(void *d, const void *s, u64 n) { volatile u8 *p = d; const u8 *q = s; while (n--) *p++ = *q++; return d; }
static int show = 1;
static void ch(char c) { if (ln < sizeof log_) log_[ln++] = c; if (show && st->out) { C16 b[3] = {0}; if (c == '\n') { b[0] = 13; b[1] = 10; } else b[0] = (u8)c; st->out->out(st->out, b); } }
static void s(const char *p) { while (*p) ch(*p++); }
static void x(u64 v) { s("0x"); int i = 60; while (i > 0 && !((v >> i) & 15)) i -= 4; for (; i >= 0; i -= 4) ch("0123456789abcdef"[(v >> i) & 15]); }
static void d(u64 v) { char b[24]; int i = 0; do b[i++] = '0' + v % 10; while (v /= 10); while (i) ch(b[--i]); }
static void guid(GUID *g) { x(g->a); ch('-'); x(g->b); ch('-'); x(g->c); ch('-'); for (int i = 0; i < 8; i++) { ch("0123456789abcdef"[g->d[i] >> 4]); ch("0123456789abcdef"[g->d[i] & 15]); } }
static int eq(GUID *a, GUID *b) { u8 *p = (u8 *)a, *q = (u8 *)b; for (int i = 0; i < 16; i++) if (p[i] != q[i]) return 0; return 1; }
#define RD(r) ({ u64 v_; __asm__ volatile("mrs %0, " r : "=r"(v_)); v_; })
static ST save(FIL *root, C16 *name, void *p, u64 n) {
  FIL *f; ST r = root->open(root, &f, name, 3, 0); if (!r) f->del(f);           // replace an old result
  r = root->open(root, &f, name, 0x8000000000000003ULL, 0); if (r) return r;
  u64 want = n; r = f->write(f, &n, p); if (!r && n != want) r = 1; if (!r) r = f->flush(f); f->close(f); return r;
}
