// SPDX-License-Identifier: BSD-2-Clause-Patent
// tests/wifi_sae_host.cpp (task WF11, ASan/UBSan): drivers/Y700Wifi/Y700WifiCrypto.h against published vectors (SHA-1 FIPS 180,
// HMAC-SHA256 RFC 4231, PBKDF2 802.11 J.4, HKDF RFC 5869, AES FIPS 197, CMAC RFC 4493, key wrap RFC 3394, P-256 2G), Y700WifiSae.h's
// SAE against IEEE 802.11-2020 Annex J.10 (hunting and pecking: the commit, KCK, PMK, PMKID; hash to element: PT and PWE), two
// SAE instances against each other (confirms, a wrong password, a reflection, a bad element), and the four-way handshake of AKM 6
// and 8 against a model authenticator written separately below (PTK, MICs, key data, the group key, a rekey, a wrong RSN element).
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <vector>
#include "Y700WifiSae.h"

using namespace pianowifi;
using namespace pianowifi::y700c;

static int gFail;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++gFail; } } while (0)

static std::vector<uint8_t> hex(const char *h)
{
  std::vector<uint8_t> v;
  for (; h[0] && h[1]; h += 2) {
    if (h[0] == ' ') { --h; continue; }
    unsigned x;
    std::sscanf(h, "%2x", &x);
    v.push_back(uint8_t(x));
  }
  return v;
}
static bool eq(const uint8_t *a, const char *h) { auto v = hex(h); return std::memcmp(a, v.data(), v.size()) == 0; }

static uint32_t gRngState = 12345;
static void testRng(uint8_t *out, size_t n)
{
  for (size_t i = 0; i < n; ++i) { gRngState = gRngState * 1103515245u + 12345u; out[i] = uint8_t(gRngState >> 16); }
}

static void primitives()
{
  uint8_t d[32];
  { Sha1 s; sha1Update(s, "abc", 3); sha1Final(s, d); CHECK(eq(d, "a9993e364706816aba3e25717850c26c9cd0d89d")); }
  { Sha1 s; const char *m = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"; sha1Update(s, m, std::strlen(m)); sha1Final(s, d);
    CHECK(eq(d, "84983e441c3bd26ebaae4aa1f95129e5e54670f1")); }
  { std::vector<uint8_t> k(20, 0x0b); hmacSha256(k.data(), 20, (const uint8_t *)"Hi There", 8, d);
    CHECK(eq(d, "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7")); }
  { std::vector<uint8_t> k(131, 0xaa); const char *m = "Test Using Larger Than Block-Size Key - Hash Key First";
    hmacSha256(k.data(), k.size(), (const uint8_t *)m, std::strlen(m), d); CHECK(eq(d, "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54")); }
  { pskFromPassphrase((const uint8_t *)"password", 8, (const uint8_t *)"IEEE", 4, d);
    CHECK(eq(d, "f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e")); }
  { pskFromPassphrase((const uint8_t *)"ThisIsAPassword", 15, (const uint8_t *)"ThisIsASSID", 11, d);
    CHECK(eq(d, "0dc0d6eb90555ed6419756b9a15ec3e3209b63df707dd508d14581f8982721af")); }
  {   // RFC 5869 A.1
    auto ikm = hex("0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b"), salt = hex("000102030405060708090a0b0c"), info = hex("f0f1f2f3f4f5f6f7f8f9");
    uint8_t prk[32], okm[42];
    hmacSha256(salt.data(), salt.size(), ikm.data(), ikm.size(), prk);
    CHECK(eq(prk, "077709362c2e32df0ddc3f0dc47bba6390b6c73bb50f9c3122ec844ad7c2b3e5"));
    hkdfExpand(prk, info.data(), info.size(), okm, 42);
    CHECK(eq(okm, "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865"));
  }
  {   // the KDF's own layout (12.7.1.6.2), computed here from HMAC directly: i || label || context || length, little-endian
    const uint8_t key[32] = {1, 2, 3}, ctx[5] = {9, 8, 7, 6, 5};
    uint8_t out[48];
    kdfSha256(key, 32, "label", ctx, 5, out, 384);
    for (unsigned i = 1; i <= 2; ++i) {
      uint8_t m[2 + 5 + 5 + 2] = {uint8_t(i), 0, 'l', 'a', 'b', 'e', 'l', 9, 8, 7, 6, 5, 0x80, 0x01}, w[32];
      hmacSha256(key, 32, m, sizeof m, w);
      CHECK(std::memcmp(out + 32 * (i - 1), w, i == 1 ? 32 : 16) == 0);
    }
  }
  {
    auto k = hex("000102030405060708090a0b0c0d0e0f"), p = hex("00112233445566778899aabbccddeeff");
    Aes128 a; aesInit(a, k.data()); uint8_t c[16], back[16];
    aesEncrypt(a, p.data(), c); CHECK(eq(c, "69c4e0d86a7b0430d8cdb78070b4c55a"));
    aesDecrypt(a, c, back); CHECK(std::memcmp(back, p.data(), 16) == 0);
    uint8_t w[24], u[16];
    aesWrap(k.data(), p.data(), 16, w); CHECK(eq(w, "1fa68b0a8112b447aef34bd8fb5a7b829d3e862371d2cfe5"));
    CHECK(aesUnwrap(k.data(), w, 24, u) && std::memcmp(u, p.data(), 16) == 0);
    w[3] ^= 1; CHECK(!aesUnwrap(k.data(), w, 24, u));
  }
  {
    auto k = hex("2b7e151628aed2a6abf7158809cf4f3c");
    auto m = hex("6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e5130c81c46a35ce411");
    uint8_t mac[16];
    aesCmac(k.data(), m.data(), 0, mac); CHECK(eq(mac, "bb1d6929e95937287fa37d129b756746"));
    aesCmac(k.data(), m.data(), 16, mac); CHECK(eq(mac, "070a16b46b4d4144f79bdd9dd04a287c"));
    aesCmac(k.data(), m.data(), 40, mac); CHECK(eq(mac, "dfa66747de9ae63030ca32611497c827"));
    std::vector<uint8_t> z = m; std::memset(z.data() + 20, 0, 16);
    uint8_t mac2[16]; aesCmac(k.data(), z.data(), 40, mac2); aesCmac(k.data(), m.data(), 40, mac, 20, 16);
    CHECK(std::memcmp(mac, mac2, 16) == 0);
  }
  {
    const Pt g = ptGenerator();
    uint8_t b[64];
    CHECK(ptToBytes(ptDouble(g), b) && eq(b, "7cf27b188d034f7e8a52380304b51ac3c08969e277f21b35a60b48fc47669978"
                                              "07775510db8ed040293d9ac69f7430dbba7dade63ce982299e04b79d227873d1"));
    CHECK(ptToBytes(ptAdd(g, g), b) && eq(b, "7cf27b188d034f7e8a52380304b51ac3c08969e277f21b35a60b48fc47669978"));
    CHECK(ptToBytes(ptMul(U256{{3, 0, 0, 0}}, g), b) && eq(b, "5ecbe4d1a6330a44c8f7ef951d4bf165e6c6b721efada985fb41661bc6e7fd6c"));
    CHECK(ptInfinity(ptMul(kN, g)));
    U256 nm1; subTo(nm1, kN, U256{{1, 0, 0, 0}});
    uint8_t gb[64]; ptToBytes(g, gb);
    CHECK(ptToBytes(ptMul(nm1, g), b) && std::memcmp(b, gb, 32) == 0 && std::memcmp(b + 32, gb + 32, 32) != 0);
    Pt back; CHECK(ptFromBytes(gb, back)); gb[63] ^= 1; CHECK(!ptFromBytes(gb, back));
  }
}

static void annexJ10()
{
  const uint8_t a1[6] = {0x4d, 0x3f, 0x2f, 0xff, 0xe3, 0x87}, a2[6] = {0xa5, 0xd8, 0xaa, 0x95, 0x8e, 0x3c};
  const char *pw = "mekmitasdigoat";
  Y700Sae s;
  CHECK(y700SaePweHnp(s, a1, a2, (const uint8_t *)pw, std::strlen(pw)));
  U256 rand, mask;
  fromBytes(rand, hex("992465fd3daa3c60aa6565b7f62a2a7f2e12dd12f198faf4fbed89d7ff1ace94").data());
  fromBytes(mask, hex("9507a90f777a044d6a0830b91ea3d5dd70bece44e1acffb86983b5e1bf9fb322").data());
  CHECK(y700SaeCommitFrom(s, rand, mask));
  uint8_t c[200];
  const uint32_t n = y700SaeWriteCommit(s, c, sizeof c);
  CHECK(n == 98 && eq(c, "13002e2c0f0db52440ad146d967114ce005ce1eab0aa2c2e5c2871b774f6c2575c65d5ad9e00829707aa36ba8b859738fc961d08243505f47c035376d7ac4bc8d7b95083bf43827d0fc31ed778dd3671fd21a46d1091d64b6f9a1e1272621325dbe1"));
  auto peer = hex("1300591b96f3397fb945100848e7b550543b6720d88337ee93fc49fd6df7e08b5223e71b9bb048d3873f20556953a96c91536fd8ee6ca9b4a68a148b056a909be03e83ae208f60f8ef5537858074db06687032399862999b511e0a1552a5fea317c2");
  CHECK(peer.size() == 98);
  CHECK(y700SaeParseCommit(s, peer.data(), 98) == kY700SaeOk);
  CHECK(eq(s.kck, "1e733f6d9bd53256287304338831b09a39406d121017073a5c30db36f36cb81a"));
  CHECK(eq(s.pmk, "4e4dfab1a2dd8ac1a91790f953faaa452ae5c6873ab75b63605ba663f8a7fe59"));
  CHECK(eq(s.pmkid, "8747a600eea3f9f22475df58ca1e5498"));
  // hash to element: PT of "byteme" / the password / the identifier "psk4internet", the PWE of two other addresses
  Pt pt;
  CHECK(y700SaePt((const uint8_t *)"byteme", 6, (const uint8_t *)pw, std::strlen(pw), (const uint8_t *)"psk4internet", 12, pt));
  const uint8_t b1[6] = {0x00, 0x09, 0x5b, 0x66, 0xec, 0x1e}, b2[6] = {0x00, 0x0b, 0x6b, 0xd9, 0x02, 0x46};
  Y700Sae h;
  CHECK(y700SaePweH2e(h, pt, b1, b2));
  uint8_t pwe[64];
  CHECK(ptToBytes(h.pwe, pwe) && eq(pwe, "c93049b9e64000f848201649e999f2b5c22dea69b5632c9df4d633b8aa1f6c1e"
                                         "73634e94b53d82e7383a8d258199d9dc1a5ee8269d060382ccbf33e614ff59a0"));
}

static bool runSae(const char *pwA, const char *pwB, bool h2e, bool reflect = false)
{
  const uint8_t sta[6] = {2, 1, 2, 3, 4, 5}, ap[6] = {0x10, 9, 8, 7, 6, 5};
  Y700Sae a, b;
  if (h2e) {
    Pt pa, pb;
    y700SaePt((const uint8_t *)"net", 3, (const uint8_t *)pwA, std::strlen(pwA), nullptr, 0, pa);
    y700SaePt((const uint8_t *)"net", 3, (const uint8_t *)pwB, std::strlen(pwB), nullptr, 0, pb);
    CHECK(y700SaePweH2e(a, pa, sta, ap) && y700SaePweH2e(b, pb, ap, sta));
  } else {
    CHECK(y700SaePweHnp(a, sta, ap, (const uint8_t *)pwA, std::strlen(pwA)) && y700SaePweHnp(b, ap, sta, (const uint8_t *)pwB, std::strlen(pwB)));
  }
  CHECK(y700SaeCommit(a, testRng) && y700SaeCommit(b, testRng));
  uint8_t ca[200], cb[200], fa[40], fb[40];
  const uint32_t na = y700SaeWriteCommit(a, ca, sizeof ca), nb = y700SaeWriteCommit(b, cb, sizeof cb);
  if (reflect) return y700SaeParseCommit(a, ca, na) == kY700SaeReflection;
  CHECK(y700SaeParseCommit(a, cb, nb) == kY700SaeOk && y700SaeParseCommit(b, ca, na) == kY700SaeOk);
  const uint32_t ka = y700SaeWriteConfirm(a, fa, sizeof fa), kb = y700SaeWriteConfirm(b, fb, sizeof fb);
  const bool okA = y700SaeCheckConfirm(a, fb, kb), okB = y700SaeCheckConfirm(b, fa, ka);
  CHECK(okA == okB);
  if (okA) CHECK(std::memcmp(a.pmk, b.pmk, 32) == 0 && std::memcmp(a.pmkid, b.pmkid, 16) == 0);
  return okA;
}

static void saePairs()
{
  CHECK(runSae("correct horse", "correct horse", false));
  CHECK(!runSae("correct horse", "correct horsf", false));
  CHECK(runSae("correct horse", "correct horse", true));
  CHECK(!runSae("correct horse", "wrong", true));
  CHECK(runSae("x1234567", "x1234567", false, true));
  // checks of the peer's commit
  Y700Sae s;
  const uint8_t m1[6] = {2, 0, 0, 0, 0, 1}, m2[6] = {2, 0, 0, 0, 0, 2};
  CHECK(y700SaePweHnp(s, m1, m2, (const uint8_t *)"password", 8) && y700SaeCommit(s, testRng));
  uint8_t c[98];
  y700SaeWriteCommit(s, c, sizeof c);
  uint8_t bad[98];
  std::memcpy(bad, c, 98); bad[0] = 20; CHECK(y700SaeParseCommit(s, bad, 98) == kY700SaeBadGroup);
  std::memcpy(bad, c, 98); std::memset(bad + 2, 0xff, 32); CHECK(y700SaeParseCommit(s, bad, 98) == kY700SaeBadScalar);
  std::memcpy(bad, c, 98); std::memset(bad + 2, 0, 31); bad[33] = 1; CHECK(y700SaeParseCommit(s, bad, 98) == kY700SaeBadScalar);
  std::memcpy(bad, c, 98); bad[97] ^= 1; CHECK(y700SaeParseCommit(s, bad, 98) == kY700SaeBadElement);
  CHECK(y700SaeParseCommit(s, c, 97) == kY700SaeShort);
  // an anti-clogging token goes right after the group (hunting and pecking)
  const uint8_t ask[] = {19, 0, 0xaa, 0xbb, 0xcc};
  CHECK(y700SaeTakeToken(s, ask, sizeof ask) && s.tokenLen == 3);
  uint8_t w[200];
  CHECK(y700SaeWriteCommit(s, w, sizeof w) == 101 && w[2] == 0xaa && w[4] == 0xcc && std::memcmp(w + 5, c + 2, 96) == 0);
}

// ------------------------------------------------------------------------------------- a model authenticator (12.7.6), separately
struct Ap {
  uint8_t pmk[32], aa[6], spa[6], anonce[32], snonce[32], ptk[48], gtk[16], igtk[16];
  uint8_t rsn[64]; uint32_t rsnLen;
  uint64_t replay = 1;
  uint32_t ver;
};
static void apPtk(Ap &a)
{
  uint8_t ctx[76];
  const bool aaLow = std::memcmp(a.aa, a.spa, 6) < 0, anLow = std::memcmp(a.anonce, a.snonce, 32) < 0;
  std::memcpy(ctx, aaLow ? a.aa : a.spa, 6); std::memcpy(ctx + 6, aaLow ? a.spa : a.aa, 6);
  std::memcpy(ctx + 12, anLow ? a.anonce : a.snonce, 32); std::memcpy(ctx + 44, anLow ? a.snonce : a.anonce, 32);
  kdfSha256(a.pmk, 32, "Pairwise key expansion", ctx, 76, a.ptk, 384);
}
static std::vector<uint8_t> apFrame(Ap &a, uint32_t info, const uint8_t *nonce, const std::vector<uint8_t> &data, bool mic, uint64_t rsc = 0)
{
  std::vector<uint8_t> f(99 + data.size(), 0);
  f[0] = 2; f[1] = 3; f[2] = uint8_t((f.size() - 4) >> 8); f[3] = uint8_t(f.size() - 4); f[4] = 2;
  f[5] = uint8_t(info >> 8); f[6] = uint8_t(info); f[8] = 16;
  for (int i = 0; i < 8; ++i) f[9 + i] = uint8_t(a.replay >> (56 - 8 * i));
  if (nonce) std::memcpy(f.data() + 17, nonce, 32);
  for (int i = 0; i < 8; ++i) f[65 + i] = uint8_t(rsc >> (8 * i));
  f[97] = uint8_t(data.size() >> 8); f[98] = uint8_t(data.size());
  std::memcpy(f.data() + 99, data.data(), data.size());
  if (mic) aesCmac(a.ptk, f.data(), f.size(), f.data() + 81);
  return f;
}
static bool apMicOk(const Ap &a, std::vector<uint8_t> f)
{
  uint8_t got[16], want[16];
  std::memcpy(got, f.data() + 81, 16); std::memset(f.data() + 81, 0, 16);
  aesCmac(a.ptk, f.data(), f.size(), want);
  return std::memcmp(got, want, 16) == 0;
}
static std::vector<uint8_t> apKeyData(Ap &a, bool withRsn, const uint8_t *rsn, uint32_t rsnLen)
{
  std::vector<uint8_t> p;
  if (withRsn) {
    p.insert(p.end(), rsn, rsn + rsnLen);
    const uint8_t x[] = {244, 1, 0x20};   // the access point's RSNXE (hash to element): the beacon's is not known to the station
    p.insert(p.end(), x, x + 3);
  }
  const uint8_t gh[] = {0xdd, 22, 0x00, 0x0f, 0xac, 1, 2, 0}; p.insert(p.end(), gh, gh + 8); p.insert(p.end(), a.gtk, a.gtk + 16);
  const uint8_t ih[] = {0xdd, 28, 0x00, 0x0f, 0xac, 9, 4, 0, 0, 0, 0, 0, 0, 0}; p.insert(p.end(), ih, ih + 14); p.insert(p.end(), a.igtk, a.igtk + 16);
  p.push_back(0xdd); while (p.size() % 8) p.push_back(0);
  std::vector<uint8_t> w(p.size() + 8);
  aesWrap(a.ptk + 16, p.data(), p.size(), w.data());
  return w;
}

static void handshake(uint8_t akm, bool badRsn)
{
  Ap a;
  for (int i = 0; i < 32; ++i) a.pmk[i] = uint8_t(i * 7 + akm), a.anonce[i] = uint8_t(0x40 + i);
  const uint8_t aa[6] = {0x50, 1, 2, 3, 4, 5}, spa[6] = {0x02, 9, 9, 9, 9, 9};
  std::memcpy(a.aa, aa, 6); std::memcpy(a.spa, spa, 6);
  for (int i = 0; i < 16; ++i) a.gtk[i] = uint8_t(0xa0 + i), a.igtk[i] = uint8_t(0xc0 + i);
  const uint8_t apRsn[] = {48, 24, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 4, 2, 0, 0, 0x0f, 0xac, 2, 0, 0x0f, 0xac, akm, 0x80, 0};
  const uint8_t ownRsn[] = {48, 20, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, akm, 0x80, 0};
  a.ver = akm == 6 ? 3 : 0;
  Y700Hs h;
  y700HsBegin(h, akm, a.pmk, aa, spa, apRsn, sizeof apRsn, ownRsn, sizeof ownRsn, nullptr, 0, nullptr, 0);
  // message 1
  auto m1 = apFrame(a, a.ver | 0x88, a.anonce, {}, false);
  Y700HsOut o = y700HsOnEapol(h, m1.data(), uint32_t(m1.size()), testRng);
  CHECK(o.event == kY700HsMsg1 && o.txLen == 99 + sizeof ownRsn);
  std::vector<uint8_t> m2(o.tx, o.tx + o.txLen);
  std::memcpy(a.snonce, m2.data() + 17, 32);
  {   // a repeated message 1 (our message 2 lost) is answered with the same SNonce
    a.replay = 2;
    auto m1b = apFrame(a, a.ver | 0x88, a.anonce, {}, false);
    Y700HsOut o2 = y700HsOnEapol(h, m1b.data(), uint32_t(m1b.size()), testRng);
    CHECK(o2.event == kY700HsMsg1 && std::memcmp(o2.tx + 17, a.snonce, 32) == 0);
    a.replay = 1;
  }
  apPtk(a);
  CHECK(apMicOk(a, m2) && (uint32_t(m2[5] << 8 | m2[6]) == (a.ver | 0x108)) && std::memcmp(m2.data() + 99, ownRsn, sizeof ownRsn) == 0);
  CHECK(m2[7] == 0 && m2[8] == 0 && m2[16] == 1);
  // message 3 with a wrong MIC is counted, not fatal
  a.replay = 3;
  uint8_t rsnBad[sizeof apRsn]; std::memcpy(rsnBad, apRsn, sizeof apRsn); rsnBad[24] = 0xc0;
  auto kd = apKeyData(a, true, badRsn ? rsnBad : apRsn, sizeof apRsn);
  auto m3 = apFrame(a, a.ver | 0x13c8, a.anonce, kd, true, 0x0000050403020100ull);
  auto m3bad = m3; m3bad[90] ^= 1;
  o = y700HsOnEapol(h, m3bad.data(), uint32_t(m3bad.size()), testRng);
  CHECK(o.event == kY700HsMic && !o.leave && !o.txLen);
  o = y700HsOnEapol(h, m3.data(), uint32_t(m3.size()), testRng);
  if (badRsn) { CHECK(o.event == kY700HsRsnDiffers && o.leave == 17 && !o.pairwise && !o.txLen); return; }
  CHECK(o.event == kY700HsMsg3 && o.pairwise && o.group && o.authorize && !o.leave);
  CHECK(std::memcmp(o.tk, a.ptk + 32, 16) == 0 && o.gtkLen == 16 && o.gtkIndex == 2 && std::memcmp(o.gtk, a.gtk, 16) == 0 && o.rsc == 0x050403020100ull);
  std::vector<uint8_t> m4(o.tx, o.tx + o.txLen);
  CHECK(m4.size() == 99 && apMicOk(a, m4) && (uint32_t(m4[5] << 8 | m4[6]) == (a.ver | 0x308)) && m4[16] == 3);
  // the same message 3 again (a replay) is ignored; a repeat with a newer counter (message 4 lost) gets message 4 again, no keys
  o = y700HsOnEapol(h, m3.data(), uint32_t(m3.size()), testRng);
  CHECK(o.event == kY700HsReplay && !o.pairwise);
  a.replay = 4;
  auto m3b = apFrame(a, a.ver | 0x13c8, a.anonce, kd, true, 0x0000050403020100ull);
  o = y700HsOnEapol(h, m3b.data(), uint32_t(m3b.size()), testRng);
  CHECK(o.event == kY700HsMsg3Again && !o.pairwise && !o.group && !o.authorize && o.txLen == 99);
  // our message 4 never left: the next message 3 is taken in full again (keys and all)
  y700HsUnsent(h, true);
  a.replay = 5;
  auto m3c = apFrame(a, a.ver | 0x13c8, a.anonce, kd, true, 0x0000050403020100ull);
  o = y700HsOnEapol(h, m3c.data(), uint32_t(m3c.size()), testRng);
  CHECK(o.event == kY700HsMsg3 && o.pairwise && o.group && o.authorize);
  // a group message 1 with the installed key again: answered, not installed again
  a.replay = 6;
  auto g0 = apFrame(a, a.ver | 0x1380, nullptr, apKeyData(a, false, nullptr, 0), true, 6);
  o = y700HsOnEapol(h, g0.data(), uint32_t(g0.size()), testRng);
  CHECK(o.event == kY700HsGroupAgain && !o.group && o.txLen == 99);
  // a group rekey
  a.replay = 7;
  for (int i = 0; i < 16; ++i) a.gtk[i] = uint8_t(0x10 + i);
  auto g1 = apFrame(a, a.ver | 0x1380, nullptr, apKeyData(a, false, nullptr, 0), true, 7);
  o = y700HsOnEapol(h, g1.data(), uint32_t(g1.size()), testRng);
  CHECK(o.event == kY700HsGroup && o.group && !o.pairwise && o.gtkIndex == 2 && std::memcmp(o.gtk, a.gtk, 16) == 0 && o.rsc == 7);
  std::vector<uint8_t> g2(o.tx, o.tx + o.txLen);
  CHECK(apMicOk(a, g2) && (uint32_t(g2[5] << 8 | g2[6]) == (a.ver | 0x300)) && g2[16] == 7);
  // the wrong descriptor version (WPA2's HMAC-SHA1) is not ours
  auto v2 = apFrame(a, 2 | 0x88, a.anonce, {}, false);
  CHECK(y700HsOnEapol(h, v2.data(), uint32_t(v2.size()), testRng).event == kY700HsVersion);
}

static void keyDataChecks()
{
  Y700Hs h;
  Y700HsOut o;
  const uint8_t cut[] = {0xdd, 22, 0x00, 0x0f, 0xac, 1, 1, 0, 1, 2, 3};   // a GTK KDE cut short
  CHECK(hsdetail::keyData(h, cut, sizeof cut, false, o) == 3);
  uint8_t big[38] = {0xdd, 36, 0x00, 0x0f, 0xac, 1, 1, 0};                  // a 32-byte GTK: not CCMP-128's
  CHECK(hsdetail::keyData(h, big, sizeof big, false, o) == 3);
  uint8_t ok[24] = {0xdd, 22, 0x00, 0x0f, 0xac, 1, 1, 0};
  CHECK(hsdetail::keyData(h, ok, sizeof ok, false, o) == 0 && o.gtkIndex == 1 && o.gtkLen == 16);
}

int main()
{
  keyDataChecks();
  primitives();
  annexJ10();
  saePairs();
  handshake(8, false);
  handshake(6, false);
  handshake(8, true);
  if (gFail) { std::printf("wifi_sae_host: %d failure(s)\n", gFail); return 1; }
  std::printf("wifi_sae_host: crypto vectors, SAE (802.11-2020 J.10 hunting and pecking and hash to element, pairs, checks), the four-way "
              "handshake of AKM 6 and 8 against a model authenticator: all passed\n");
  return 0;
}
