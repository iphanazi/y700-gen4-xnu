// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700-WF (WF11, docs/status/wf11.md): the host-side crypto of a WPA3-Personal (SAE) and PSK-SHA256 join, for the kernel: SHA-1 and
// PBKDF2-HMAC-SHA1 (the PSK of a passphrase, IEEE 802.11 J.4), HMAC-SHA256, the 802.11 KDF (12.7.1.6.2) and HKDF (RFC 5869),
// AES-128 (FIPS 197), AES-CMAC (RFC 4493), the AES key wrap (RFC 3394), and the NIST P-256 group (FIPS 186-4 D.1.2.3: the field, the
// scalars, points in Jacobian coordinates, the square root and the quadratic-residue test SAE needs). SHA-256 is reference A's
// WifiSha256.h. Written for this repository from the standards' definitions; nothing is taken from another implementation.
//
// Portable C++ (the kext and the host tests compile the same text): no allocation, no kernel import, no static initialiser (every
// constant is constexpr), small stacks. Nothing here is constant-time beyond the comparisons of MICs and confirms (ctEqual): a
// station's SAE secrets live for one join (docs/status/wf11.md, risks).
#pragma once
#include <stdint.h>
#include <stddef.h>
#include "WifiSha256.h"

namespace pianowifi {
namespace y700c {

inline void wipe(void *p, size_t n)
{
  volatile uint8_t *v = static_cast<volatile uint8_t *>(p);
  while (n--) *v++ = 0;
}
inline void copy(uint8_t *to, const uint8_t *from, size_t n)
{
  for (size_t i = 0; i < n; ++i) to[i] = from[i];
}
inline bool ctEqual(const uint8_t *a, const uint8_t *b, size_t n)
{
  uint8_t d = 0;
  for (size_t i = 0; i < n; ++i) d |= uint8_t(a[i] ^ b[i]);
  return d == 0;
}

// ------------------------------------------------------------------------------------------------------------------ SHA-1
struct Sha1 {
  uint32_t h[5] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0};
  uint64_t bytes = 0;
  uint8_t block[64] = {};
  uint32_t used = 0;
};
inline uint32_t rol(uint32_t x, unsigned n) { return x << n | x >> (32 - n); }
inline void sha1Compress(Sha1 &s, const uint8_t *b)
{
  uint32_t w[80];
  for (unsigned i = 0; i < 16; ++i) w[i] = uint32_t(b[4 * i]) << 24 | uint32_t(b[4 * i + 1]) << 16 | uint32_t(b[4 * i + 2]) << 8 | b[4 * i + 3];
  for (unsigned i = 16; i < 80; ++i) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
  uint32_t a = s.h[0], bb = s.h[1], c = s.h[2], d = s.h[3], e = s.h[4];
  for (unsigned i = 0; i < 80; ++i) {
    uint32_t f, k;
    if (i < 20) f = (bb & c) | (~bb & d), k = 0x5a827999;
    else if (i < 40) f = bb ^ c ^ d, k = 0x6ed9eba1;
    else if (i < 60) f = (bb & c) | (bb & d) | (c & d), k = 0x8f1bbcdc;
    else f = bb ^ c ^ d, k = 0xca62c1d6;
    const uint32_t t = rol(a, 5) + f + e + k + w[i];
    e = d, d = c, c = rol(bb, 30), bb = a, a = t;
  }
  s.h[0] += a, s.h[1] += bb, s.h[2] += c, s.h[3] += d, s.h[4] += e;
  wipe(w, sizeof w);
}
inline void sha1Update(Sha1 &s, const void *data, size_t n)
{
  const uint8_t *p = static_cast<const uint8_t *>(data);
  s.bytes += n;
  while (n) {
    const uint32_t take = uint32_t(n < 64 - s.used ? n : 64 - s.used);
    copy(s.block + s.used, p, take);
    s.used += take, p += take, n -= take;
    if (s.used == 64) sha1Compress(s, s.block), s.used = 0;
  }
}
inline void sha1Final(Sha1 &s, uint8_t out[20])
{
  const uint64_t bits = s.bytes * 8;
  const uint8_t one = 0x80, zero = 0;
  sha1Update(s, &one, 1);
  while (s.used != 56) sha1Update(s, &zero, 1);
  uint8_t len[8];
  for (unsigned i = 0; i < 8; ++i) len[i] = uint8_t(bits >> (56 - 8 * i));
  sha1Update(s, len, 8);
  for (unsigned i = 0; i < 20; ++i) out[i] = uint8_t(s.h[i / 4] >> (24 - 8 * (i % 4)));
  wipe(&s, sizeof s);
}

// --------------------------------------------------------------------------------------------------------------- HMAC
// One context type for both hashes (block 64 bytes): `sha256` picks the hash. Keys longer than a block are hashed first.
struct Hmac {
  bool sha256 = true;
  Sha256 s2;
  Sha1 s1;
  uint8_t opad[64] = {};
};
inline void hmacInit(Hmac &h, bool sha256, const uint8_t *key, size_t keyLen)
{
  h = Hmac{};
  h.sha256 = sha256;
  uint8_t k[64] = {};
  if (keyLen > 64) {
    if (sha256) { Sha256 t; sha256Update(t, key, keyLen); sha256Final(t, k); }
    else { Sha1 t; sha1Update(t, key, keyLen); sha1Final(t, k); }
  } else {
    copy(k, key, keyLen);
  }
  uint8_t ipad[64];
  for (unsigned i = 0; i < 64; ++i) ipad[i] = uint8_t(k[i] ^ 0x36), h.opad[i] = uint8_t(k[i] ^ 0x5c);
  if (sha256) sha256Update(h.s2, ipad, 64);
  else sha1Update(h.s1, ipad, 64);
  wipe(k, sizeof k);
  wipe(ipad, sizeof ipad);
}
inline void hmacUpdate(Hmac &h, const void *data, size_t n)
{
  if (h.sha256) sha256Update(h.s2, data, n);
  else sha1Update(h.s1, data, n);
}
// out: 32 bytes (SHA-256) or 20 (SHA-1)
inline void hmacFinal(Hmac &h, uint8_t *out)
{
  uint8_t inner[32];
  if (h.sha256) {
    sha256Final(h.s2, inner);
    Sha256 o;
    sha256Update(o, h.opad, 64);
    sha256Update(o, inner, 32);
    sha256Final(o, out);
  } else {
    sha1Final(h.s1, inner);
    Sha1 o;
    sha1Update(o, h.opad, 64);
    sha1Update(o, inner, 20);
    sha1Final(o, out);
  }
  wipe(inner, sizeof inner);
  wipe(&h, sizeof h);
}
inline void hmacSha256(const uint8_t *key, size_t keyLen, const uint8_t *data, size_t n, uint8_t out[32])
{
  Hmac h;
  hmacInit(h, true, key, keyLen);
  hmacUpdate(h, data, n);
  hmacFinal(h, out);
}

// PBKDF2-HMAC-SHA1 (RFC 8018), 4096 iterations, 32 bytes: the PMK of a WPA passphrase and the network's name (802.11 J.4.1).
inline void pskFromPassphrase(const uint8_t *pass, size_t passLen, const uint8_t *ssid, size_t ssidLen, uint8_t pmk[32])
{
  for (uint32_t block = 1; block <= 2; ++block) {
    uint8_t u[20], t[20];
    const uint8_t index[4] = {0, 0, 0, uint8_t(block)};
    Hmac h;
    hmacInit(h, false, pass, passLen);
    hmacUpdate(h, ssid, ssidLen);
    hmacUpdate(h, index, 4);
    hmacFinal(h, u);
    copy(t, u, 20);
    for (uint32_t i = 1; i < 4096; ++i) {
      hmacInit(h, false, pass, passLen);
      hmacUpdate(h, u, 20);
      hmacFinal(h, u);
      for (unsigned k = 0; k < 20; ++k) t[k] ^= u[k];
    }
    copy(pmk + 20 * (block - 1), t, block == 1 ? 20 : 12);
    wipe(u, sizeof u);
    wipe(t, sizeof t);
  }
}

// The 802.11 KDF with SHA-256 (12.7.1.6.2, KDF-Hash-Length): HMAC-SHA256(K, i || label || context || length) for i = 1, 2, ...,
// i and the length in bits as 16-bit little-endian numbers, the label without its terminating zero; `bits` a multiple of 8.
inline void kdfSha256(const uint8_t *key, size_t keyLen, const char *label, const uint8_t *ctx, size_t ctxLen, uint8_t *out, uint32_t bits)
{
  size_t labelLen = 0;
  while (label[labelLen]) ++labelLen;
  const uint32_t bytes = bits / 8;
  const uint8_t len[2] = {uint8_t(bits), uint8_t(bits >> 8)};
  for (uint32_t i = 1, at = 0; at < bytes; ++i) {
    const uint8_t idx[2] = {uint8_t(i), uint8_t(i >> 8)};
    uint8_t d[32];
    Hmac h;
    hmacInit(h, true, key, keyLen);
    hmacUpdate(h, idx, 2);
    hmacUpdate(h, label, labelLen);
    hmacUpdate(h, ctx, ctxLen);
    hmacUpdate(h, len, 2);
    hmacFinal(h, d);
    const uint32_t take = bytes - at < 32 ? bytes - at : 32;
    copy(out + at, d, take);
    at += take;
    wipe(d, sizeof d);
  }
}

// HKDF-Expand with SHA-256 (RFC 5869 2.3); HKDF-Extract is hmacSha256(salt, ikm).
inline void hkdfExpand(const uint8_t prk[32], const uint8_t *info, size_t infoLen, uint8_t *out, size_t outLen)
{
  uint8_t t[32];
  size_t tLen = 0, at = 0;
  for (uint8_t i = 1; at < outLen; ++i) {
    Hmac h;
    hmacInit(h, true, prk, 32);
    hmacUpdate(h, t, tLen);
    hmacUpdate(h, info, infoLen);
    hmacUpdate(h, &i, 1);
    hmacFinal(h, t);
    tLen = 32;
    const size_t take = outLen - at < 32 ? outLen - at : 32;
    copy(out + at, t, take);
    at += take;
  }
  wipe(t, sizeof t);
}

// ---------------------------------------------------------------------------------------------------------------- AES-128
inline constexpr uint8_t kSbox[256] = {
  0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76, 0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0,
  0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0, 0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
  0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75, 0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0,
  0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84, 0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
  0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8, 0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5,
  0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2, 0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
  0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb, 0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c,
  0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79, 0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
  0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a, 0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e,
  0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e, 0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
  0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16};

struct InvSbox {
  uint8_t v[256] = {};
};
constexpr InvSbox makeInvSbox()
{
  InvSbox t;
  for (unsigned i = 0; i < 256; ++i) t.v[kSbox[i]] = uint8_t(i);
  return t;
}
inline constexpr InvSbox kInvSbox = makeInvSbox();

inline uint8_t xtime(uint8_t x) { return uint8_t(x << 1 ^ ((x >> 7) * 0x1b)); }
inline uint8_t gmul(uint8_t a, uint8_t b)
{
  uint8_t r = 0;
  for (unsigned i = 0; i < 8; ++i) {
    if (b & 1) r ^= a;
    a = xtime(a);
    b >>= 1;
  }
  return r;
}

struct Aes128 {
  uint8_t rk[176] = {};
};
inline void aesInit(Aes128 &a, const uint8_t key[16])
{
  copy(a.rk, key, 16);
  uint8_t rcon = 1;
  for (unsigned i = 16; i < 176; i += 4) {
    uint8_t t[4] = {a.rk[i - 4], a.rk[i - 3], a.rk[i - 2], a.rk[i - 1]};
    if (i % 16 == 0) {
      const uint8_t f = t[0];
      t[0] = uint8_t(kSbox[t[1]] ^ rcon), t[1] = kSbox[t[2]], t[2] = kSbox[t[3]], t[3] = kSbox[f];
      rcon = xtime(rcon);
    }
    for (unsigned k = 0; k < 4; ++k) a.rk[i + k] = uint8_t(a.rk[i - 16 + k] ^ t[k]);
  }
}
inline void aesEncrypt(const Aes128 &a, const uint8_t in[16], uint8_t out[16])
{
  uint8_t s[16];
  for (unsigned i = 0; i < 16; ++i) s[i] = uint8_t(in[i] ^ a.rk[i]);
  for (unsigned round = 1; round <= 10; ++round) {
    uint8_t t[16];
    for (unsigned c = 0; c < 4; ++c)   // SubBytes and ShiftRows: column c row r takes column (c + r) % 4
      for (unsigned r = 0; r < 4; ++r) t[4 * c + r] = kSbox[s[4 * ((c + r) % 4) + r]];
    if (round < 10)
      for (unsigned c = 0; c < 4; ++c) {   // MixColumns
        const uint8_t a0 = t[4 * c], a1 = t[4 * c + 1], a2 = t[4 * c + 2], a3 = t[4 * c + 3];
        t[4 * c] = uint8_t(xtime(a0) ^ (xtime(a1) ^ a1) ^ a2 ^ a3);
        t[4 * c + 1] = uint8_t(a0 ^ xtime(a1) ^ (xtime(a2) ^ a2) ^ a3);
        t[4 * c + 2] = uint8_t(a0 ^ a1 ^ xtime(a2) ^ (xtime(a3) ^ a3));
        t[4 * c + 3] = uint8_t((xtime(a0) ^ a0) ^ a1 ^ a2 ^ xtime(a3));
      }
    for (unsigned i = 0; i < 16; ++i) s[i] = uint8_t(t[i] ^ a.rk[16 * round + i]);
  }
  copy(out, s, 16);
  wipe(s, sizeof s);
}
inline void aesDecrypt(const Aes128 &a, const uint8_t in[16], uint8_t out[16])
{
  uint8_t s[16];
  for (unsigned i = 0; i < 16; ++i) s[i] = uint8_t(in[i] ^ a.rk[160 + i]);
  for (int round = 9; round >= 0; --round) {
    uint8_t t[16];
    for (unsigned c = 0; c < 4; ++c)   // InvShiftRows and InvSubBytes: column (c + r) % 4 row r takes column c
      for (unsigned r = 0; r < 4; ++r) t[4 * ((c + r) % 4) + r] = kInvSbox.v[s[4 * c + r]];
    for (unsigned i = 0; i < 16; ++i) t[i] = uint8_t(t[i] ^ a.rk[16 * round + i]);
    if (round > 0)
      for (unsigned c = 0; c < 4; ++c) {   // InvMixColumns
        const uint8_t a0 = t[4 * c], a1 = t[4 * c + 1], a2 = t[4 * c + 2], a3 = t[4 * c + 3];
        t[4 * c] = uint8_t(gmul(a0, 14) ^ gmul(a1, 11) ^ gmul(a2, 13) ^ gmul(a3, 9));
        t[4 * c + 1] = uint8_t(gmul(a0, 9) ^ gmul(a1, 14) ^ gmul(a2, 11) ^ gmul(a3, 13));
        t[4 * c + 2] = uint8_t(gmul(a0, 13) ^ gmul(a1, 9) ^ gmul(a2, 14) ^ gmul(a3, 11));
        t[4 * c + 3] = uint8_t(gmul(a0, 11) ^ gmul(a1, 13) ^ gmul(a2, 9) ^ gmul(a3, 14));
      }
    copy(s, t, 16);
  }
  copy(out, s, 16);
  wipe(s, sizeof s);
}

// AES-128-CMAC (RFC 4493): the MIC of the EAPOL-Key frames of AKM 6 and 8 (802.11 12.7.3, 16 bytes).
// zeroAt/zeroLen: a range read as zeros (an EAPOL-Key frame's own MIC field), so the frame need not be copied.
inline void aesCmac(const uint8_t key[16], const uint8_t *msg, size_t n, uint8_t mac[16], size_t zeroAt = 0, size_t zeroLen = 0)
{
  auto byte = [&](size_t i) -> uint8_t { return i >= zeroAt && i < zeroAt + zeroLen ? 0 : msg[i]; };
  Aes128 a;
  aesInit(a, key);
  uint8_t l[16] = {}, k1[16], k2[16];
  aesEncrypt(a, l, l);
  auto dbl = [](const uint8_t *in, uint8_t *out) {
    const uint8_t carry = in[0] >> 7;
    for (unsigned i = 0; i < 15; ++i) out[i] = uint8_t(in[i] << 1 | in[i + 1] >> 7);
    out[15] = uint8_t(in[15] << 1 ^ (carry ? 0x87 : 0));
  };
  dbl(l, k1);
  dbl(k1, k2);
  const size_t blocks = n ? (n + 15) / 16 : 1;
  const bool whole = n && n % 16 == 0;
  uint8_t x[16] = {};
  for (size_t b = 0; b < blocks; ++b) {
    uint8_t m[16];
    if (b + 1 < blocks) {
      for (unsigned i = 0; i < 16; ++i) m[i] = byte(16 * b + i);
    } else {
      const size_t rest = n - 16 * b;
      for (unsigned i = 0; i < 16; ++i) m[i] = i < rest ? byte(16 * b + i) : i == rest ? 0x80 : 0;
      for (unsigned i = 0; i < 16; ++i) m[i] ^= whole ? k1[i] : k2[i];
    }
    for (unsigned i = 0; i < 16; ++i) x[i] ^= m[i];
    aesEncrypt(a, x, x);
  }
  copy(mac, x, 16);
  wipe(&a, sizeof a);
  wipe(l, 16), wipe(k1, 16), wipe(k2, 16), wipe(x, 16);
}

// The AES key wrap (RFC 3394) with a 128-bit KEK: `n` the unwrapped length (a multiple of 8, at least 16); the wrapped form is 8
// bytes longer. Unwrap returns false when the integrity check fails (nothing usable is left in `out`).
inline bool aesUnwrap(const uint8_t kek[16], const uint8_t *in, size_t inLen, uint8_t *out)
{
  if (inLen < 24 || inLen % 8) return false;
  const size_t n = inLen / 8 - 1;
  Aes128 a;
  aesInit(a, kek);
  uint8_t A[8], B[16];
  copy(A, in, 8);
  copy(out, in + 8, 8 * n);
  for (int j = 5; j >= 0; --j)
    for (size_t i = n; i >= 1; --i) {
      const uint64_t t = uint64_t(n) * uint64_t(j) + i;
      for (unsigned k = 0; k < 8; ++k) B[k] = uint8_t(A[k] ^ uint8_t(t >> (56 - 8 * k)));
      copy(B + 8, out + 8 * (i - 1), 8);
      aesDecrypt(a, B, B);
      copy(A, B, 8);
      copy(out + 8 * (i - 1), B + 8, 8);
    }
  bool ok = true;
  for (unsigned k = 0; k < 8; ++k) ok = ok && A[k] == 0xa6;
  wipe(&a, sizeof a);
  wipe(B, sizeof B);
  if (!ok) wipe(out, 8 * n);
  return ok;
}
inline void aesWrap(const uint8_t kek[16], const uint8_t *in, size_t n, uint8_t *out)   // the host tests' authenticator
{
  const size_t blocks = n / 8;
  Aes128 a;
  aesInit(a, kek);
  uint8_t A[8], B[16];
  for (unsigned k = 0; k < 8; ++k) A[k] = 0xa6;
  copy(out + 8, in, n);
  for (unsigned j = 0; j <= 5; ++j)
    for (size_t i = 1; i <= blocks; ++i) {
      copy(B, A, 8);
      copy(B + 8, out + 8 * i, 8);
      aesEncrypt(a, B, B);
      const uint64_t t = uint64_t(blocks) * j + i;
      for (unsigned k = 0; k < 8; ++k) A[k] = uint8_t(B[k] ^ uint8_t(t >> (56 - 8 * k)));
      copy(out + 8 * i, B + 8, 8);
    }
  copy(out, A, 8);
  wipe(&a, sizeof a);
}

// -------------------------------------------------------------------------------------------------------------------- P-256
// Numbers are four 64-bit limbs, least significant first. Field elements are kept below p, in Montgomery form (x * 2^256 mod p)
// inside the point arithmetic; bytes are big-endian (SEC 1, as SAE's scalar and element fields carry them).
typedef unsigned __int128 u128;
struct U256 {
  uint64_t v[4] = {};
};
inline constexpr U256 kP = {{0xffffffffffffffffull, 0x00000000ffffffffull, 0x0000000000000000ull, 0xffffffff00000001ull}};
inline constexpr U256 kN = {{0xf3b9cac2fc632551ull, 0xbce6faada7179e84ull, 0xffffffffffffffffull, 0xffffffff00000000ull}};
inline constexpr U256 kB = {{0x3bce3c3e27d2604bull, 0x651d06b0cc53b0f6ull, 0xb3ebbd55769886bcull, 0x5ac635d8aa3a93e7ull}};
inline constexpr U256 kGx = {{0xf4a13945d898c296ull, 0x77037d812deb33a0ull, 0xf8bce6e563a440f2ull, 0x6b17d1f2e12c4247ull}};
inline constexpr U256 kGy = {{0xcbb6406837bf51f5ull, 0x2bce33576b315eceull, 0x8ee7eb4a7c0f9e16ull, 0x4fe342e2fe1a7f9bull}};

constexpr bool geq(const U256 &a, const U256 &b)
{
  for (int i = 3; i >= 0; --i)
    if (a.v[i] != b.v[i]) return a.v[i] > b.v[i];
  return true;
}
constexpr bool isZero(const U256 &a) { return !(a.v[0] | a.v[1] | a.v[2] | a.v[3]); }
constexpr bool same(const U256 &a, const U256 &b) { return a.v[0] == b.v[0] && a.v[1] == b.v[1] && a.v[2] == b.v[2] && a.v[3] == b.v[3]; }
constexpr uint64_t addTo(U256 &r, const U256 &a, const U256 &b)
{
  uint64_t c = 0;
  for (int i = 0; i < 4; ++i) {
    const u128 s = u128(a.v[i]) + b.v[i] + c;
    r.v[i] = uint64_t(s);
    c = uint64_t(s >> 64);
  }
  return c;
}
constexpr uint64_t subTo(U256 &r, const U256 &a, const U256 &b)
{
  uint64_t borrow = 0;
  for (int i = 0; i < 4; ++i) {
    const u128 d = u128(a.v[i]) - b.v[i] - borrow;
    r.v[i] = uint64_t(d);
    borrow = uint64_t(d >> 64) & 1;
  }
  return borrow;
}
// (a + b) mod m, a and b below m
constexpr U256 addMod(const U256 &a, const U256 &b, const U256 &m)
{
  U256 r;
  const uint64_t c = addTo(r, a, b);
  if (c || geq(r, m)) subTo(r, r, m);
  return r;
}
constexpr U256 subMod(const U256 &a, const U256 &b, const U256 &m)
{
  U256 r;
  if (subTo(r, a, b)) addTo(r, r, m);
  return r;
}

// Montgomery multiplication modulo p (CIOS): a * b * 2^-256 mod p.
constexpr uint64_t negInv64(uint64_t x)
{
  uint64_t inv = 1;
  for (int i = 0; i < 7; ++i) inv *= 2 - x * inv;
  return 0 - inv;
}
inline constexpr uint64_t kPInv = negInv64(0xffffffffffffffffull);
constexpr U256 montMul(const U256 &a, const U256 &b)
{
  uint64_t t[6] = {};
  for (int i = 0; i < 4; ++i) {
    uint64_t c = 0;
    for (int j = 0; j < 4; ++j) {
      const u128 s = u128(a.v[j]) * b.v[i] + t[j] + c;
      t[j] = uint64_t(s);
      c = uint64_t(s >> 64);
    }
    u128 s = u128(t[4]) + c;
    t[4] = uint64_t(s);
    t[5] = uint64_t(s >> 64);
    const uint64_t m = t[0] * kPInv;
    s = u128(m) * kP.v[0] + t[0];
    c = uint64_t(s >> 64);
    for (int j = 1; j < 4; ++j) {
      s = u128(m) * kP.v[j] + t[j] + c;
      t[j - 1] = uint64_t(s);
      c = uint64_t(s >> 64);
    }
    s = u128(t[4]) + c;
    t[3] = uint64_t(s);
    t[4] = t[5] + uint64_t(s >> 64);
  }
  U256 r = {{t[0], t[1], t[2], t[3]}};
  if (t[4] || geq(r, kP)) subTo(r, r, kP);
  return r;
}
// 2^512 mod p (to Montgomery form) and 2^256 mod p (Montgomery's 1), by doubling
constexpr U256 powTwoModP(int bits)
{
  U256 r = {{1, 0, 0, 0}};
  for (int i = 0; i < bits; ++i) r = addMod(r, r, kP);
  return r;
}
inline constexpr U256 kR2 = powTwoModP(512);
inline constexpr U256 kOne = powTwoModP(256);
constexpr U256 toMont(const U256 &a) { return montMul(a, kR2); }
constexpr U256 fromMont(const U256 &a) { return montMul(a, U256{{1, 0, 0, 0}}); }
constexpr U256 shiftRight(const U256 &a, unsigned n)   // n < 64
{
  U256 r;
  for (int i = 0; i < 4; ++i) r.v[i] = a.v[i] >> n | (i < 3 && n ? a.v[i + 1] << (64 - n) : 0);
  return r;
}
constexpr U256 pMinus(uint64_t k)
{
  U256 r;
  subTo(r, kP, U256{{k, 0, 0, 0}});
  return r;
}
inline constexpr U256 kExpInv = pMinus(2);                       // a^(p-2) = a^-1
inline constexpr U256 kExpLegendre = shiftRight(pMinus(1), 1);   // a^((p-1)/2): 1, p-1 or 0
constexpr U256 kExpSqrtOf()
{
  U256 r;
  addTo(r, kP, U256{{1, 0, 0, 0}});   // p + 1 does not overflow (p < 2^256 - 1)
  return shiftRight(r, 2);
}
inline constexpr U256 kExpSqrt = kExpSqrtOf();                   // p = 3 mod 4: a^((p+1)/4)
inline constexpr U256 kBm = toMont(kB);
inline constexpr U256 kThreeM = toMont(U256{{3, 0, 0, 0}});

inline U256 fPow(const U256 &a, const U256 &e)   // Montgomery in and out
{
  U256 r = kOne;
  for (int i = 255; i >= 0; --i) {
    r = montMul(r, r);
    if (e.v[i / 64] >> (i % 64) & 1) r = montMul(r, a);
  }
  return r;
}
inline U256 fInv(const U256 &a) { return fPow(a, kExpInv); }
// x^3 - 3x + b (Montgomery)
inline U256 curveRhs(const U256 &x)
{
  const U256 x3 = montMul(montMul(x, x), x);
  return addMod(subMod(x3, montMul(kThreeM, x), kP), kBm, kP);
}
// 1: a non-zero quadratic residue, 0: zero, -1: a non-residue (Montgomery in)
inline int fLegendre(const U256 &a)
{
  const U256 l = fPow(a, kExpLegendre);
  if (isZero(l)) return 0;
  return same(l, kOne) ? 1 : -1;
}
// the square root of a residue (Montgomery); false when `a` is not a square
inline bool fSqrt(const U256 &a, U256 &root)
{
  root = fPow(a, kExpSqrt);
  return same(montMul(root, root), a);
}

inline void fromBytes(U256 &r, const uint8_t b[32])
{
  for (int i = 0; i < 4; ++i) {
    uint64_t w = 0;
    for (int k = 0; k < 8; ++k) w = w << 8 | b[8 * (3 - i) + k];
    r.v[i] = w;
  }
}
inline void toBytes(const U256 &a, uint8_t b[32])
{
  for (int i = 0; i < 4; ++i)
    for (int k = 0; k < 8; ++k) b[8 * (3 - i) + k] = uint8_t(a.v[i] >> (56 - 8 * k));
}
// A 48-byte big-endian number reduced modulo p (SAE's hash to element: 12.4.4.2.3, len = 48 for group 19), plain (not Montgomery).
inline U256 reduce384(const uint8_t b[48])
{
  uint8_t hiBytes[32] = {}, loBytes[32];
  copy(hiBytes + 16, b, 16);
  copy(loBytes, b + 16, 32);
  U256 hi, lo;
  fromBytes(hi, hiBytes);
  fromBytes(lo, loBytes);
  if (geq(lo, kP)) subTo(lo, lo, kP);
  // hi * 2^256 mod p = montMul(hi, R^2) (hi < 2^128 < p)
  const U256 hiShifted = montMul(hi, kR2);
  return addMod(hiShifted, lo, kP);
}

// Points: Jacobian (X, Y, Z) in Montgomery form; Z = 0 is the point at infinity.
struct Pt {
  U256 x, y, z;
};
inline bool ptInfinity(const Pt &p) { return isZero(p.z); }
inline Pt ptDouble(const Pt &p)
{
  if (ptInfinity(p) || isZero(p.y)) return Pt{};
  const U256 delta = montMul(p.z, p.z), gamma = montMul(p.y, p.y), beta = montMul(p.x, gamma);
  const U256 alpha = montMul(kThreeM, montMul(subMod(p.x, delta, kP), addMod(p.x, delta, kP)));
  const U256 beta4 = addMod(addMod(beta, beta, kP), addMod(beta, beta, kP), kP), beta8 = addMod(beta4, beta4, kP);
  Pt r;
  r.x = subMod(montMul(alpha, alpha), beta8, kP);
  const U256 yz = addMod(p.y, p.z, kP);
  r.z = subMod(subMod(montMul(yz, yz), gamma, kP), delta, kP);
  const U256 g2 = montMul(gamma, gamma), g4 = addMod(addMod(g2, g2, kP), addMod(g2, g2, kP), kP), g8 = addMod(g4, g4, kP);
  r.y = subMod(montMul(alpha, subMod(beta4, r.x, kP)), g8, kP);   // alpha (4 beta - X3) - 8 gamma^2
  return r;
}
inline Pt ptAdd(const Pt &p, const Pt &q)
{
  if (ptInfinity(p)) return q;
  if (ptInfinity(q)) return p;
  const U256 z1z1 = montMul(p.z, p.z), z2z2 = montMul(q.z, q.z);
  const U256 u1 = montMul(p.x, z2z2), u2 = montMul(q.x, z1z1);
  const U256 s1 = montMul(montMul(p.y, q.z), z2z2), s2 = montMul(montMul(q.y, p.z), z1z1);
  const U256 h = subMod(u2, u1, kP), rr0 = subMod(s2, s1, kP);
  if (isZero(h)) return isZero(rr0) ? ptDouble(p) : Pt{};
  const U256 h2 = addMod(h, h, kP), i = montMul(h2, h2), j = montMul(h, i);
  const U256 rr = addMod(rr0, rr0, kP), v = montMul(u1, i);
  Pt r;
  r.x = subMod(subMod(montMul(rr, rr), j, kP), addMod(v, v, kP), kP);
  const U256 s1j = montMul(s1, j);
  r.y = subMod(montMul(rr, subMod(v, r.x, kP)), addMod(s1j, s1j, kP), kP);
  const U256 zz = addMod(p.z, q.z, kP);
  r.z = montMul(subMod(subMod(montMul(zz, zz), z1z1, kP), z2z2, kP), h);
  return r;
}
inline Pt ptMul(const U256 &k, const Pt &p)   // k * P, k plain
{
  Pt r;
  for (int i = 255; i >= 0; --i) {
    r = ptDouble(r);
    if (k.v[i / 64] >> (i % 64) & 1) r = ptAdd(r, p);
  }
  return r;
}
// Affine coordinates of a point (Montgomery); false at infinity.
inline bool ptAffine(const Pt &p, U256 &x, U256 &y)
{
  if (ptInfinity(p)) return false;
  const U256 zi = fInv(p.z), zi2 = montMul(zi, zi);
  x = montMul(p.x, zi2);
  y = montMul(p.y, montMul(zi2, zi));
  return true;
}
inline Pt ptFromAffine(const U256 &x, const U256 &y) { return Pt{x, y, kOne}; }
// A point of the wire (x || y, 64 bytes big-endian) checked: both coordinates below p, on the curve (not infinity, which has no such
// form). P-256's cofactor is 1, so a point on the curve is in the group.
inline bool ptFromBytes(const uint8_t b[64], Pt &p)
{
  U256 x, y;
  fromBytes(x, b);
  fromBytes(y, b + 32);
  if (geq(x, kP) || geq(y, kP)) return false;
  const U256 xm = toMont(x), ym = toMont(y);
  if (!same(montMul(ym, ym), curveRhs(xm))) return false;
  p = ptFromAffine(xm, ym);
  return true;
}
inline bool ptToBytes(const Pt &p, uint8_t b[64])
{
  U256 x, y;
  if (!ptAffine(p, x, y)) return false;
  toBytes(fromMont(x), b);
  toBytes(fromMont(y), b + 32);
  return true;
}
inline Pt ptNeg(const Pt &p)
{
  Pt r = p;
  if (!isZero(p.y)) r.y = subMod(U256{}, p.y, kP);
  return r;
}
inline Pt ptGenerator() { return ptFromAffine(toMont(kGx), toMont(kGy)); }

}  // namespace y700c
}  // namespace pianowifi
