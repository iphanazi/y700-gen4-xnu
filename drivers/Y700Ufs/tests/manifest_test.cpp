// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task K4): Y700RoManifest.h on the build machine: a manifest made as tools/desktop/assemble_root.py makes it must pass, with its windows in
// the order SystemOS, OS; every corruption below must be refused. drivers/Y700Ufs/compile.py builds and runs it.
//   manifest_test [FILE PARTITION_BYTES]: also parse the first 4096 bytes of FILE (e.g. agents/k6/out/root.img) and print the result.
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <cstdlib>
#include "Y700RoManifest.h"
typedef unsigned char u8; typedef unsigned int u32; typedef unsigned long long u64;
static void *memcpy_ (void *d, const void *s, unsigned long n) { return std::memcpy (d, s, n); }
#define memcpy memcpy_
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

#undef memcpy
static void sha256 (const uint8_t *data, size_t length, uint8_t out[32])
{
  struct sha c; char hex[65]; sha_init (&c); sha_add (&c, data, length); sha_hex (&c, hex);
  for (int i = 0; i < 32; ++i) { unsigned v; std::sscanf (hex + 2 * i, "%2x", &v); out[i] = uint8_t (v); }
}
static int failures = 0, passed = 0;
static void expect (bool ok, const char *what) { if (ok) ++passed; else { ++failures; std::printf ("FAIL %s\n", what); } }
static void put32 (uint8_t *p, uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = uint8_t (v >> (8 * i)); }
static void put64 (uint8_t *p, uint64_t v) { for (int i = 0; i < 8; ++i) p[i] = uint8_t (v >> (8 * i)); }
struct W { const char *name; uint64_t offset, size; };
static void make (uint8_t *h, const W *w, unsigned n, uint64_t image, uint32_t version = 1)
{
  std::memset (h, 0, 4096); std::memcpy (h, "SHNGROOT", 8); put32 (h + 8, version); put32 (h + 12, n); put64 (h + 16, image);
  for (unsigned i = 0; i < n; ++i) { uint8_t *e = h + 24 + 128 * i; std::strncpy ((char *) e, w[i].name, 32); put64 (e + 32, w[i].offset); put64 (e + 40, w[i].size); put32 (e + 48, 512); put32 (e + 52, 1); }
  sha256 (h, 4064, h + 4064);
}
static void reseal (uint8_t *h) { sha256 (h, 4064, h + 4064); }
static const char *parse (const uint8_t *h, uint64_t part, y700ro::RootManifest *m) { return y700ro::parseRootManifest (h, part, sha256, m); }
int main (int argc, char **argv)
{
  static uint8_t h[4096], g[4096]; y700ro::RootManifest m;
  const uint64_t MIB = 1 << 20, os = 14493417472ULL, sys = 17179869184ULL, image = 31674335232ULL, part = 48ULL << 30;
  const W real[2] = { {"OS", MIB, os}, {"SystemOS", MIB + ((os + MIB - 1) / MIB) * MIB, sys} };
  make (h, real, 2, image);
  const char *why = parse (h, part, &m);
  expect (!why && m.windows == 2 && !std::strcmp (m.window[m.order[0]].name, "SystemOS") && !std::strcmp (m.window[m.order[1]].name, "OS"), "the real layout");
  expect (!parse (h, image, &m), "partition exactly the image");
  expect (parse (h, image - 4096, &m) != nullptr, "image larger than the partition");
  struct { const char *what; void (*f) (uint8_t *); bool seal; } bad[] = {
    {"magic", [] (uint8_t *x) { x[0] = 'T'; }, true},
    {"version 2", [] (uint8_t *x) { put32 (x + 8, 2); }, true},
    {"count 1", [] (uint8_t *x) { put32 (x + 12, 1); }, true},
    {"count 5", [] (uint8_t *x) { put32 (x + 12, 5); }, true},
    {"digest", [] (uint8_t *x) { x[4064] ^= 1; }, false},
    {"no reseal", [] (uint8_t *x) { x[30] ^= 1; }, false},
    {"image unaligned", [] (uint8_t *x) { put64 (x + 16, 31674335232ULL + 512); }, true},
    {"block 4096", [] (uint8_t *x) { put32 (x + 24 + 48, 4096); }, true},
    {"flag 3", [] (uint8_t *x) { put32 (x + 24 + 52, 3); }, true},
    {"offset unaligned", [] (uint8_t *x) { put64 (x + 24 + 32, (1 << 20) + 512); }, true},
    {"offset 0", [] (uint8_t *x) { put64 (x + 24 + 32, 0); }, true},
    {"size 0", [] (uint8_t *x) { put64 (x + 24 + 40, 0); }, true},
    {"size odd", [] (uint8_t *x) { put64 (x + 24 + 40, 14493417472ULL + 1); }, true},
    {"beyond the image", [] (uint8_t *x) { put64 (x + 152 + 40, 17179869184ULL + 4096); }, true},
    {"huge size wraps", [] (uint8_t *x) { put64 (x + 152 + 40, ~0ULL - 4095); }, true},
    {"overlap", [] (uint8_t *x) { put64 (x + 152 + 32, (1 << 20) + 4096); put64 (x + 152 + 40, 4096); }, true},
    {"same names", [] (uint8_t *x) { std::memset (x + 152, 0, 32); std::memcpy (x + 152, "OS", 2); }, true},
    {"no SystemOS", [] (uint8_t *x) { std::memset (x + 152, 0, 32); std::memcpy (x + 152, "Other", 5); }, true},
    {"name not ASCII", [] (uint8_t *x) { x[24 + 1] = 0xe9; }, true},
    {"name not terminated", [] (uint8_t *x) { std::memset (x + 24, 'A', 32); }, true},
    {"garbage after the name", [] (uint8_t *x) { x[24 + 10] = 'x'; }, true},
    {"bytes after the entries", [] (uint8_t *x) { x[24 + 256 + 5] = 1; }, true},
    {"entry padding", [] (uint8_t *x) { x[24 + 100] = 1; }, true},
  };
  for (auto &b : bad) { std::memcpy (g, h, 4096); b.f (g); if (b.seal) reseal (g); expect (parse (g, part, &m) != nullptr, b.what); }
  const W three[3] = { {"OS", MIB, 8 * MIB}, {"Extra", 10 * MIB, 4096}, {"SystemOS", 11 * MIB, 4 * MIB} };
  make (h, three, 3, 16 * MIB);
  expect (!parse (h, 16 * MIB, &m) && !std::strcmp (m.window[m.order[0]].name, "SystemOS") && !std::strcmp (m.window[m.order[1]].name, "Extra") &&
          !std::strcmp (m.window[m.order[2]].name, "OS"), "three windows, order");
  if (argc == 3) {
    FILE *f = std::fopen (argv[1], "rb"); if (!f || std::fread (g, 1, 4096, f) != 4096) { std::printf ("cannot read %s\n", argv[1]); return 2; }
    std::fclose (f);
    why = parse (g, std::strtoull (argv[2], nullptr, 10), &m);
    std::printf ("%s: %s\n", argv[1], why ? why : "valid");
    for (unsigned k = 0; !why && k < m.windows; ++k) { const auto &w = m.window[m.order[k]]; std::printf ("  publish %u: %s offset %llu size %llu\n", k + 1, w.name, (unsigned long long) w.offset, (unsigned long long) w.size); }
    if (why) failures++;
  }
  std::printf ("%s manifest_test: %d checks passed, %d failed\n", failures ? "FAIL" : "ok  ", passed, failures);
  return failures ? 1 : 0;
}
