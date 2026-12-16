// SPDX-License-Identifier: BSD-2-Clause-Patent
// A memory disk too large for BOOT.BIN, and the read-only speed test of the card. The disk stays an ordinary file (DISK.IMG) on the Linux partition of the
// card; install.sh writes down in \y700\run\DISK.MAP on which blocks of that partition it lies, and this reads them through the firmware's block driver.
// BOOT.BIN's device tree has the file's size and the CRC-32 of every piece (/chosen y700-disk, tools/mkadt.py), so a wrong map, a moved file or a bad
// read cannot reach the kernel. The structure below has no write call, and only partitions of the card this program was started from are ever read.
typedef struct { u32 id; u8 removable, present, part, ro, cache, pad[3]; u32 bs, align; u64 last; } MEDIA;
typedef struct BIO_ { u64 rev; MEDIA *m; void *reset; ST (*read)(struct BIO_ *, u32, u64, u64, void *); } BIO;
_Static_assert(__builtin_offsetof(MEDIA, bs) == 12 && __builtin_offsetof(MEDIA, last) == 24, "EFI_BLOCK_IO_MEDIA");
static GUID gBIO = {0x964e5b21,0x6459,0x11d2,{0x8e,0x39,0,0xa0,0xc9,0x69,0x72,0x3b}};
static GUID gDP = {0x09576e91,0x6d3f,0x11d2,{0x8e,0x39,0,0xa0,0xc9,0x69,0x72,0x3b}};
static u64 ms(u64 t) { return (now() - t) / (hz() / 1000); }

// A partition's device path is its disk's path and a last node with the partition's GUID. Returns where that node starts, 0 if it is no GPT partition.
static u64 lastnode(const u8 *p) {
  for (u64 o = 0; o < 4096;) { u64 l = p[o + 2] | (u64)p[o + 3] << 8; if (l < 4 || o + l + 4 > 4096 || p[o] == 0x7f) return 0;
    if (p[o + l] == 0x7f) return p[o] == 4 && p[o + 1] == 1 && l == 42 && p[o + 41] == 2 ? o : 0; o += l; }
  return 0;
}
static void guidtext(const u8 *g) {                             // as Linux shows it
  static const u8 o[20] = {3,2,1,0,99,5,4,99,7,6,99,8,9,99,10,11,12,13,14,15};
  for (int i = 0; i < 20; i++) if (o[i] == 99) ch('-'); else { ch("0123456789abcdef"[g[o[i]] >> 4]); ch("0123456789abcdef"[g[o[i]] & 15]); }
}
// The card's partition with this GUID, or with none the largest one but ours; *own is the one this program came from. Refuses when two have the GUID.
static BIO *card(const u8 *guid, BIO **own) {
  H *h = 0; u64 n = 0; const u8 *me, *p; BIO *b, *hit = 0; int hits = 0; *own = 0;
  if (bs->handleProto(li->dev, &gDP, (void **)&me) || !me || bs->locHB(2, &gBIO, 0, &n, &h) || !h) return 0;
  u64 at = lastnode(me); if (!at) return 0;
  for (u64 i = 0; i < n; i++) {
    if (bs->handleProto(h[i], &gDP, (void **)&p) || !p || lastnode(p) != at || bs->handleProto(h[i], &gBIO, (void **)&b) || !b || !b->m) continue;
    int eq_ = 1; for (u64 j = 0; j < at; j++) eq_ &= p[j] == me[j];
    if (!eq_ || !b->m->present || !b->m->part || !b->m->bs || 4096 % b->m->bs) continue;        // another disk, such as the internal storage
    int mine = 1, same_ = 1; for (int j = 0; j < 16; j++) { mine &= p[at + 24 + j] == me[at + 24 + j]; if (guid) same_ &= p[at + 24 + j] == guid[j]; }
    u64 mb = (b->m->last + 1) * b->m->bs >> 20; s("card partition "); d(r4(p + at + 4)); ch(' '); guidtext(p + at + 24); ch(' '); d(mb); s(mine ? " MB, started from here\n" : " MB\n");
    if (mine) *own = b;
    if (guid ? same_ : !mine && (!hit || b->m->last > hit->m->last)) { hit = b; hits++; }
  }
  bs->freePool(h); return guid && hits != 1 ? 0 : hit;
}
static ST blocks(BIO *b, u64 at, u64 n, void *to) {             // bytes; all multiples of 4096
  if (at + n > (b->m->last + 1) * b->m->bs || at + n < at) return RET(2);
  return b->read(b, b->m->id, at / b->m->bs, n, to);
}

static void speed1(BIO *b, const char *what, u64 mb, u64 step, u8 *buf) {
  u64 have = ((b->m->last + 1) * b->m->bs) >> 20, t; if (mb > have) mb = have; mb &= ~3ULL;
  s(what); s(", requests of "); d(step >> 10); s(" KB:\n"); t = now();
  for (u64 at = 0; at < mb << 20; at += step) { if (!(at & 0xffffff)) bs->watchdog(180, 0x10000, 0, 0);
    ST r = blocks(b, at, step, buf); if (r) { s("card read error "); x(r); s(" at "); x(at); s("\n"); return; } }
  t = ms(t); s("card read "); d(mb); s(" MB in "); d(t); s(" ms\n");
}
static void speed(void) {                                      // then the reset of the retain test, whose second boot goes back to Linux
  BIO *own, *other = card(0, &own); u64 p = 0;
  if (bs->allocPages(0, 2, 1024, &p)) s("card read error: no memory\n");
  else if (!own) s("card read error: the firmware shows no partition of the card\n");
  else { speed1(own, "this partition", 256, 1 << 20, (u8 *)p); if (other) { speed1(other, "the largest partition", 256, 1 << 20, (u8 *)p); speed1(other, "the largest partition", 512, 4 << 20, (u8 *)p); }
    else s("the firmware shows no other partition of the card, so a disk there could not be read\n"); }
  bs->watchdog(180, 0x10000, 0, 0); save(root, L"\\y700\\run\\log1.txt", log_, ln); reset_now();
}

typedef struct { u64 from, at, n; } EXT;                        // 4096-byte blocks: place in the file, place on the partition, length
static int number(const u8 **p, const u8 *e, u64 *v) {
  while (*p < e && (**p == ' ' || **p == '\n')) ++*p; const u8 *q = *p; *v = 0;
  while (*p < e && **p >= '0' && **p <= '9') { if (*v >> 44) return 0; *v = *v * 10 + *(*p)++ - '0'; } return *p > q;
}
// DISK.MAP: "y700-disk 1 PARTUUID BYTES", then one line "from at n" for each extent, in the order of the file. What no line covers is a hole: zeros.
static const char *readmap(u8 *m, u64 mn, u8 *guid, u64 size, EXT **ext, u64 *ne) {
  static const char *head = "y700-disk 1 "; static const u8 order[16] = {3,2,1,0,5,4,7,6,8,9,10,11,12,13,14,15};   // a GUID's text and its bytes
  if (!m || !mn) return "empty";
  const u8 *p = m, *e = m + mn; u64 v, end = 0, k = 0; for (const char *h = head; *h; h++) if (p >= e || *p++ != (u8)*h) return "not a map";
  for (int i = 0; i < 32; p++) { u8 c = p < e ? *p : 0; if (c == '-') continue; c |= 32; u8 h = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : 99;
    if (h == 99) return "bad GUID"; u8 *g = &guid[order[i / 2]]; *g = i & 1 ? (u8)(*g | h) : (u8)(h << 4); i++; }
  if (!number(&p, e, &v) || v != size) return "it is for a file of another size";
  if (bs->allocPool(2, sizeof(EXT) * (mn / 6 + 1), (void **)ext)) return "no memory";
  for (EXT *x_ = *ext; number(&p, e, &x_->from); x_++, k++) {
    if (!number(&p, e, &x_->at) || !number(&p, e, &x_->n) || !x_->n || x_->from < end || x_->from + x_->n > size >> 12) return "bad extent"; end = x_->from + x_->n; }
  while (p < e && *p == '\n') p++; *ne = k; return p == e && k ? 0 : "not read to its end";
}
static u32 crc(const u8 *p, u64 n) {                            // CRC-32 as in zlib, by the processor's instruction; n is a multiple of 8
  u32 c = ~0u; for (; n; n -= 8, p += 8) __asm__(".arch_extension crc\n\tcrc32x %w0, %w0, %1" : "+r"(c) : "r"(*(const u64 *)p)); return ~c;
}
static u64 room(u64 lo, u64 hi, u64 size) {                     // the lowest free 2 MiB block in [lo, hi) with SIZE bytes behind it, 0 if none
  u64 sz = sizeof map, key, ds, best = 0; u32 dv; if (bs->getMap(&sz, map, &key, &ds, &dv)) return 0;
  for (int say = 0; say < 2 && !best; say++) for (u64 o = 0; o + ds <= sz; o += ds) {       // without success once more, to log what is free
    MD *m = (MD *)(map + o); u64 a = UP(m->pa > lo ? m->pa : lo, MB2), e = m->pa + (m->pages << 12); if (e > hi) e = hi; if (m->type != 7 || a >= e) continue;
    if (say) { s("free "); x(a); ch('-'); x(e); s("\n"); } else if (size <= e - a && (!best || a < best)) best = a; }
  return best;
}
// Reads the disk that the tree asks for, gives the kernel its address, and takes its memory away from the kernel. A tree without y700-disk is fine.
static int disk_apart(u8 *t, u64 tn, BARGS *A) {
  u32 l, lx; u8 *w = chosen(t, tn, "y700-disk", &l), *slot_ = slot(t, tn, "RAMDisk"), *ex, *m, guid[16]; if (!w) return 1;   // {lowest, end, size, piece, CRCs}
  if (l < 32 || (l - 28) % 4) { s("bad y700-disk\n"); return 0; }
  u64 lo = r8(w), hi = r8(w + 8), size = r8(w + 16), piece = r4(w + 24), mn, ne = 0, a, pn, t0; EXT *ext = 0; BIO *own, *b;
  if (!slot_ || lo >= hi || !size || !piece || (size | piece) & 4095 || (l - 28) / 4 != (size + piece - 1) / piece) { s("bad y700-disk\n"); return 0; }
  ST r = load(L"\\y700\\run\\DISK.MAP", 1 << 20, &m, &mn); if (r) { s("DISK.MAP "); x(r); s("\n"); return 0; }
  const char *e = readmap(m, mn, guid, size, &ext, &ne); if (e) { s("DISK.MAP: "); s(e); s("\n"); return 0; }
  b = card(guid, &own); if (!b) { s("DISK.MAP names a partition that is not on this card\n"); return 0; }
  ex = chosen(t, tn, "darwinboot-memory-excluded", &lx); if (!ex) lx = 0; lx &= ~15u; a = room(lo, hi, size); if (a && !allowed("disk window", a, a + size, A->pbase, A->pbase + A->msize, ex, lx)) return 0;
  if (!a || bs->allocPages(2, 2, size >> 12, &a)) { s("no room for the disk between "); x(lo); s(" and "); x(hi); s("\n"); return 0; }
  s("disk "); d(size); s(" bytes to "); x(a); s(", extents "); d(ne); s("\n"); t0 = now(); EXT *x_ = ext, *xe = ext + ne;
  for (u64 at = 0, i = 0; at < size; at += pn, i++) {
    pn = size - at < piece ? size - at : piece; bs->watchdog(180, 0x10000, 0, 0);
    for (u64 o = at, n; o < at + pn; o += n) {
      while (x_ < xe && (x_->from + x_->n) << 12 <= o) x_++;
      u64 from = x_ < xe ? x_->from << 12 : size; n = at + pn - o;
      if (from > o) { if (n > from - o) n = from - o; for (u64 *z = (u64 *)(a + o), *ze = (u64 *)(a + o + n); z < ze; z++) *(volatile u64 *)z = 0; continue; }
      if (n > from + (x_->n << 12) - o) n = from + (x_->n << 12) - o;
      r = blocks(b, (x_->at << 12) + o - from, n, (void *)(a + o)); if (r) { s("card read error "); x(r); s(" in the disk at "); x(o); s("\n"); return 0; }
    }
    if (crc((u8 *)a + at, pn) != r4(w + 28 + i * 4)) { s("the disk is wrong in its piece "); d(i); s(" at "); x(at); s(", not starting\n"); return 0; }
    if (!((at + pn) & 0xfffffff)) { d((at + pn) >> 20); s(" MB\n"); }
  }
  s("disk right, "); d(size >> 20); s(" MB in "); d(ms(t0)); s(" ms\n"); clean(a, size); bs->freePool(ext);
  // The kernel maps a disk that lies in excluded memory and never uses the pages for anything else (kernel/0020).
  u64 put[2] = {a, size}, i = 0; while (i < lx && r8(ex + i + 8)) i += 16;
  if (i >= lx) { s("no free pair in darwinboot-memory-excluded\n"); return 0; }
  memcpy(ex + i, put, 16); memcpy(slot_, put, 16); A->actual -= size; return 1;
}
