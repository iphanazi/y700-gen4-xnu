// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700-WF (WF11, docs/status/wf11.md): WPA3-Personal for the kernel, two portable machines over Y700WifiCrypto.h.
//   1. SAE with group 19 (IEEE 802.11-2020 12.4): the password element by hunting and pecking (12.4.4.2.2) or by hash to element
//      (12.4.4.2.3, the access point's RSNXE asks for it), the commit (scalar, element; an anti-clogging token when asked), the peer's
//      commit checked and processed (K, keyseed, KCK and PMK, PMKID), the confirm sent and the peer's checked.
//   2. The four-way and the group key handshakes for AKM 6 (PSK-SHA256) and AKM 8 (SAE) (12.7.6, 12.7.7): the KDF-SHA256 PTK, the
//      AES-128-CMAC MIC, the key data unwrapped with the KEK, the RSN element (and RSNXE) of message 3 against the beacon's, the GTK
//      KDE; the IGTK KDE is recognised and not used (the BIP of group management frames is not checked: docs/status/wf11.md).
//      AKM 2 (WPA2-PSK) stays with the user-space supplicant, exactly as before.
// Written for this repository from the standard (checked against its Annex J.10 vectors in tests/wifi_sae_host.cpp); nothing is taken
// from another implementation. No allocation, no kernel import; the owner gives the random bytes (read_random in the kext).
// Nothing here logs: the owner logs step names, status codes and lengths, never a key, a nonce, a password or an address.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include "Y700WifiCrypto.h"

namespace pianowifi {

using Y700Rng = void (*)(uint8_t *out, size_t n);

constexpr uint16_t kY700SaeGroup = 19;
constexpr uint16_t kY700SaeAlg = 3;
constexpr uint16_t kY700StatusSaeToken = 76, kY700StatusSaeH2e = 126, kY700StatusSaeGroup = 77;

struct Y700Sae {
  bool h2e = false;
  bool pweReady = false, committed = false, peerCommitted = false, done = false;
  y700c::Pt pwe;
  y700c::U256 rand, scalar, peerScalar;
  uint8_t scalarB[32] = {}, elementB[64] = {}, peerScalarB[32] = {}, peerElementB[64] = {};
  uint8_t kck[32] = {}, pmk[32] = {}, pmkid[16] = {};
  uint8_t token[96] = {};
  uint16_t tokenLen = 0, sendConfirm = 0;
};

inline void y700SaeWipe(Y700Sae &s) { y700c::wipe(&s, sizeof s); s = Y700Sae{}; }

namespace saedetail {
using namespace y700c;
inline void macOrder(const uint8_t *a, const uint8_t *b, uint8_t out[12])
{
  int c = 0;
  for (unsigned i = 0; i < 6 && !c; ++i) c = a[i] < b[i] ? -1 : a[i] > b[i] ? 1 : 0;
  const uint8_t *hi = c >= 0 ? a : b, *lo = c >= 0 ? b : a;
  copy(out, hi, 6);
  copy(out + 6, lo, 6);
}
inline U256 nMinus1()
{
  U256 r;
  subTo(r, kN, U256{{1, 0, 0, 0}});
  return r;
}
// Simplified SWU (12.4.4.2.3) for P-256, z = -10; u plain, the point in Montgomery form.
inline Pt sswu(const U256 &u)
{
  const U256 um = toMont(u);
  const U256 zm = subMod(U256{}, toMont(U256{{10, 0, 0, 0}}), kP);
  const U256 am = subMod(U256{}, toMont(U256{{3, 0, 0, 0}}), kP);
  const U256 u2 = montMul(um, um);
  const U256 zu2 = montMul(zm, u2);
  const U256 m = addMod(montMul(zu2, zu2), zu2, kP);   // z^2 u^4 + z u^2
  U256 x1;
  if (isZero(m)) {
    x1 = montMul(kBm, fInv(montMul(zm, am)));                                  // b / (z a)
  } else {
    const U256 negBOverA = montMul(subMod(U256{}, kBm, kP), fInv(am));          // -b / a
    x1 = montMul(negBOverA, addMod(kOne, fInv(m), kP));                         // (-b/a) (1 + 1/m)
  }
  const U256 gx1 = curveRhs(x1);
  const U256 x2 = montMul(zu2, x1);
  const U256 gx2 = curveRhs(x2);
  const bool l = fLegendre(gx1) == 1;
  const U256 v = l ? gx1 : gx2, x = l ? x1 : x2;
  U256 y;
  fSqrt(v, y);
  const bool lsbU = u.v[0] & 1, lsbY = fromMont(y).v[0] & 1;
  if (lsbU != lsbY) y = subMod(U256{}, y, kP);
  return ptFromAffine(x, y);
}
}  // namespace saedetail

// Hunting and pecking (12.4.4.2.2): at least 40 rounds; base = password (no identifier). own/peer: the two station addresses.
inline bool y700SaePweHnp(Y700Sae &s, const uint8_t *own, const uint8_t *peer, const uint8_t *pw, size_t pwLen)
{
  using namespace y700c;
  uint8_t macs[12];
  saedetail::macOrder(own, peer, macs);
  uint8_t pBytes[32];
  toBytes(kP, pBytes);
  bool found = false;
  U256 savedX;
  uint8_t savedLsb = 0;
  for (uint32_t counter = 1; counter <= 40 || (!found && counter <= 200); ++counter) {
    const uint8_t c = uint8_t(counter);
    uint8_t seed[32], value[32];
    Hmac h;
    hmacInit(h, true, macs, 12);
    hmacUpdate(h, pw, pwLen);
    hmacUpdate(h, &c, 1);
    hmacFinal(h, seed);
    kdfSha256(seed, 32, "SAE Hunting and Pecking", pBytes, 32, value, 256);
    U256 x;
    fromBytes(x, value);
    if (!geq(x, kP)) {
      const U256 xm = toMont(x);
      if (fLegendre(curveRhs(xm)) == 1 && !found) {
        found = true;
        savedX = xm;
        savedLsb = seed[31] & 1;
      }
    }
    wipe(seed, sizeof seed);
    wipe(value, sizeof value);
  }
  if (!found) return false;
  U256 y;
  if (!fSqrt(curveRhs(savedX), y)) return false;
  if ((fromMont(y).v[0] & 1) != savedLsb) y = subMod(U256{}, y, kP);
  s.pwe = ptFromAffine(savedX, y);
  s.h2e = false;
  s.pweReady = true;
  return true;
}

// Hash to element (12.4.4.2.3): PT of the network's name and the password (and an identifier, none from the menu), then the PWE of
// the two addresses: val = H(0, max || min) mod (r - 1) + 1, PWE = val * PT.
inline bool y700SaePt(const uint8_t *ssid, size_t ssidLen, const uint8_t *pw, size_t pwLen, const uint8_t *id, size_t idLen, y700c::Pt &pt)
{
  using namespace y700c;
  uint8_t seed[32];
  Hmac h;
  hmacInit(h, true, ssid, ssidLen);
  hmacUpdate(h, pw, pwLen);
  if (id && idLen) hmacUpdate(h, id, idLen);
  hmacFinal(h, seed);
  uint8_t v1[48], v2[48];
  hkdfExpand(seed, reinterpret_cast<const uint8_t *>("SAE Hash to Element u1 P1"), 25, v1, 48);
  hkdfExpand(seed, reinterpret_cast<const uint8_t *>("SAE Hash to Element u2 P2"), 25, v2, 48);
  const Pt p1 = saedetail::sswu(reduce384(v1)), p2 = saedetail::sswu(reduce384(v2));
  pt = ptAdd(p1, p2);
  wipe(seed, sizeof seed), wipe(v1, sizeof v1), wipe(v2, sizeof v2);
  return !ptInfinity(pt);
}
inline bool y700SaePweH2e(Y700Sae &s, const y700c::Pt &pt, const uint8_t *own, const uint8_t *peer)
{
  using namespace y700c;
  uint8_t macs[12], zeros[32] = {}, valB[32];
  saedetail::macOrder(own, peer, macs);
  hmacSha256(zeros, 32, macs, 12, valB);
  U256 val;
  fromBytes(val, valB);
  const U256 nm1 = saedetail::nMinus1();
  if (geq(val, nm1)) subTo(val, val, nm1);   // val < 2^256 < 2 (r - 1): one subtraction at most
  addTo(val, val, U256{{1, 0, 0, 0}});
  s.pwe = ptMul(val, pt);
  s.h2e = true;
  s.pweReady = !ptInfinity(s.pwe);
  wipe(valB, sizeof valB);
  return s.pweReady;
}

// The commit's secrets from rand and mask (both in (1, r)): scalar = (rand + mask) mod r, element = -(mask * PWE). False when the
// scalar is 0 or 1 (choose again) or the element is the point at infinity.
inline bool y700SaeCommitFrom(Y700Sae &s, const y700c::U256 &rand, const y700c::U256 &mask)
{
  using namespace y700c;
  if (!s.pweReady) return false;
  const U256 scalar = addMod(rand, mask, kN);
  if (isZero(scalar) || same(scalar, U256{{1, 0, 0, 0}})) return false;
  const Pt element = ptNeg(ptMul(mask, s.pwe));
  if (!ptToBytes(element, s.elementB)) return false;
  s.rand = rand;
  s.scalar = scalar;
  toBytes(scalar, s.scalarB);
  s.committed = true;
  return true;
}
inline bool y700RandomScalar(y700c::U256 &out, Y700Rng rng)
{
  using namespace y700c;
  for (int tries = 0; tries < 64; ++tries) {
    uint8_t b[32];
    rng(b, 32);
    fromBytes(out, b);
    wipe(b, sizeof b);
    if (!geq(out, kN) && !isZero(out) && !same(out, U256{{1, 0, 0, 0}})) return true;
  }
  return false;
}
inline bool y700SaeCommit(Y700Sae &s, Y700Rng rng)
{
  for (int tries = 0; tries < 16; ++tries) {
    y700c::U256 rand, mask;
    if (!y700RandomScalar(rand, rng) || !y700RandomScalar(mask, rng)) return false;
    const bool ok = y700SaeCommitFrom(s, rand, mask);
    y700c::wipe(&mask, sizeof mask);
    y700c::wipe(&rand, sizeof rand);
    if (ok) return true;
  }
  return false;
}

// The commit's fields after the authentication header (algorithm, transaction 1, status 0 or 126): the group, the anti-clogging token
// (hunting and pecking: right after the group), the scalar, the element (H2E: the token in its container element, 255/93, after them).
inline uint32_t y700SaeWriteCommit(const Y700Sae &s, uint8_t *out, uint32_t capacity)
{
  const uint32_t need = 2 + 32 + 64 + s.tokenLen + (s.h2e && s.tokenLen ? 3u : 0u);
  if (!s.committed || capacity < need) return 0;
  uint32_t at = 0;
  out[at++] = uint8_t(kY700SaeGroup), out[at++] = uint8_t(kY700SaeGroup >> 8);
  if (s.tokenLen && !s.h2e) y700c::copy(out + at, s.token, s.tokenLen), at += s.tokenLen;
  y700c::copy(out + at, s.scalarB, 32), at += 32;
  y700c::copy(out + at, s.elementB, 64), at += 64;
  if (s.tokenLen && s.h2e) {
    out[at++] = 255, out[at++] = uint8_t(s.tokenLen + 1), out[at++] = 93;
    y700c::copy(out + at, s.token, s.tokenLen), at += s.tokenLen;
  }
  return at;
}

// The access point's anti-clogging request (status 76): the fields after the status, the group then the token (H2E: in its container).
inline bool y700SaeTakeToken(Y700Sae &s, const uint8_t *body, uint32_t length)
{
  if (length < 3 || uint32_t(body[0] | body[1] << 8) != kY700SaeGroup) return false;
  const uint8_t *t = body + 2;
  uint32_t n = length - 2;
  if (s.h2e) {
    if (n < 3 || t[0] != 255 || t[2] != 93 || uint32_t(t[1]) + 2 > n || t[1] < 2) return false;
    n = t[1] - 1u;
    t += 3;
  }
  if (!n || n > sizeof s.token) return false;
  y700c::copy(s.token, t, n);
  s.tokenLen = uint16_t(n);
  return true;
}

enum : int { kY700SaeOk = 0, kY700SaeBadGroup = 1, kY700SaeBadScalar = 2, kY700SaeBadElement = 3, kY700SaeReflection = 4, kY700SaeBadK = 5,
             kY700SaeNotReady = 6, kY700SaeShort = 7 };
inline const char *y700SaeProblem(int p)
{
  switch (p) {
  case kY700SaeOk: return "none";
  case kY700SaeBadGroup: return "a group other than 19";
  case kY700SaeBadScalar: return "its scalar is out of range";
  case kY700SaeBadElement: return "its element is not a point of the curve";
  case kY700SaeReflection: return "our own commit reflected";
  case kY700SaeBadK: return "the shared secret is the point at infinity";
  case kY700SaeNotReady: return "no commit of ours yet";
  default: return "too short";
  }
}

// The peer's commit (the fields after the status: group, scalar, element; anything after them, an H2E element of rejected groups or a
// token container, is not ours to read), checked and processed: KCK, PMK and PMKID.
inline int y700SaeParseCommit(Y700Sae &s, const uint8_t *body, uint32_t length)
{
  using namespace y700c;
  if (!s.committed) return kY700SaeNotReady;
  if (length < 2 + 32 + 64) return kY700SaeShort;
  if (uint32_t(body[0] | body[1] << 8) != kY700SaeGroup) return kY700SaeBadGroup;
  U256 ps;
  fromBytes(ps, body + 2);
  if (geq(ps, kN) || isZero(ps) || same(ps, U256{{1, 0, 0, 0}})) return kY700SaeBadScalar;
  Pt pe;
  if (!ptFromBytes(body + 34, pe)) return kY700SaeBadElement;
  if (same(ps, s.scalar) && ctEqual(body + 34, s.elementB, 64)) return kY700SaeReflection;
  // K = rand * (peer-scalar * PWE + PEER-ELEMENT), k = its x
  const Pt kp = ptMul(s.rand, ptAdd(ptMul(ps, s.pwe), pe));
  uint8_t kxy[64];
  if (!ptToBytes(kp, kxy)) return kY700SaeBadK;
  uint8_t zeros[32] = {}, keyseed[32], value[32], kckPmk[64];
  hmacSha256(zeros, 32, kxy, 32, keyseed);
  toBytes(addMod(s.scalar, ps, kN), value);
  kdfSha256(keyseed, 32, "SAE KCK and PMK", value, 32, kckPmk, 512);
  copy(s.kck, kckPmk, 32);
  copy(s.pmk, kckPmk + 32, 32);
  copy(s.pmkid, value, 16);
  s.peerScalar = ps;
  copy(s.peerScalarB, body + 2, 32);
  copy(s.peerElementB, body + 34, 64);
  s.peerCommitted = true;
  wipe(kxy, sizeof kxy), wipe(keyseed, sizeof keyseed), wipe(kckPmk, sizeof kckPmk);
  wipe(&s.rand, sizeof s.rand);
  return kY700SaeOk;
}

inline void y700SaeConfirmOf(const Y700Sae &s, uint16_t sc, bool ours, uint8_t out[32])
{
  using namespace y700c;
  const uint8_t scb[2] = {uint8_t(sc), uint8_t(sc >> 8)};
  Hmac h;
  hmacInit(h, true, s.kck, 32);
  hmacUpdate(h, scb, 2);
  hmacUpdate(h, ours ? s.scalarB : s.peerScalarB, 32);
  hmacUpdate(h, ours ? s.elementB : s.peerElementB, 64);
  hmacUpdate(h, ours ? s.peerScalarB : s.scalarB, 32);
  hmacUpdate(h, ours ? s.peerElementB : s.elementB, 64);
  hmacFinal(h, out);
}
// Our confirm (after the authentication header with transaction 2, status 0): send-confirm, then the confirm. 34 bytes.
inline uint32_t y700SaeWriteConfirm(Y700Sae &s, uint8_t *out, uint32_t capacity)
{
  if (!s.peerCommitted || capacity < 34) return 0;
  if (s.sendConfirm < 0xffff) ++s.sendConfirm;
  out[0] = uint8_t(s.sendConfirm), out[1] = uint8_t(s.sendConfirm >> 8);
  y700SaeConfirmOf(s, s.sendConfirm, true, out + 2);
  return 34;
}
// The peer's confirm: true when it proves the same PMK (the exchange is done).
inline bool y700SaeCheckConfirm(Y700Sae &s, const uint8_t *body, uint32_t length)
{
  if (!s.peerCommitted || length < 34) return false;
  uint8_t want[32];
  y700SaeConfirmOf(s, uint16_t(body[0] | body[1] << 8), false, want);
  const bool ok = y700c::ctEqual(want, body + 2, 32);
  y700c::wipe(want, sizeof want);
  if (ok) s.done = true;
  return ok;
}

// ============================================================================================ the four-way handshake (AKM 6, 8)
enum : uint32_t { kY700KiVersion = 7, kY700KiPairwise = 1u << 3, kY700KiInstall = 1u << 6, kY700KiAck = 1u << 7, kY700KiMic = 1u << 8,
                  kY700KiSecure = 1u << 9, kY700KiEncrypted = 1u << 12 };
enum : uint32_t { kY700KDesc = 4, kY700KInfo = 5, kY700KLen = 7, kY700KReplay = 9, kY700KNonce = 17, kY700KIv = 49, kY700KRsc = 65,
                  kY700KMic = 81, kY700KDataLen = 97, kY700KData = 99 };

struct Y700Hs {
  bool active = false;
  uint8_t akm = 0, eapolVersion = 2;
  uint8_t pmk[32] = {};
  uint8_t aa[6] = {}, spa[6] = {};
  uint8_t apRsn[64] = {}, ownRsn[64] = {}, apRsnxe[16] = {}, ownRsnxe[16] = {};
  uint8_t apRsnLen = 0, ownRsnLen = 0, apRsnxeLen = 0, ownRsnxeLen = 0;
  uint8_t anonce[32] = {}, snonce[32] = {}, ptk[48] = {};   // KCK, KEK, TK (CCMP-128)
  uint8_t replay[8] = {};
  bool replaySeen = false;
  uint32_t state = 0;    // 0 waiting for message 1, 1 message 2 sent, 2 keys done (group rekeys only)
  uint32_t badMic = 0;
  bool snonceFresh = false;           // Codex WF11 P1: a repeated message 1 keeps the SNonce of the message 2 it repeats
  uint8_t gtkIndex = 0, gtk[16] = {};  // the group key installed last (a repeated group message is answered, not installed again)
};

// What one EAPOL frame asks of the owner, in this order: send `tx` (an EAPOL PDU), then the pairwise key, then the group key, then
// open the port; or leave with `leave` as the reason.
struct Y700HsOut {
  uint32_t event = 0;   // Y700HsEvent, for the log
  uint8_t tx[160] = {};
  uint32_t txLen = 0;
  bool pairwise = false, group = false, authorize = false;
  uint8_t tk[16] = {};
  uint8_t gtk[32] = {}, gtkLen = 0, gtkIndex = 0;
  uint64_t rsc = 0;
  uint16_t leave = 0;
};
enum Y700HsEvent : uint32_t {
  kY700HsIgnored = 0, kY700HsMsg1, kY700HsMsg3, kY700HsGroup, kY700HsNotKey, kY700HsVersion, kY700HsReplay, kY700HsOrder, kY700HsMic,
  kY700HsUnwrap, kY700HsRsnDiffers, kY700HsNoGtk, kY700HsAnonce, kY700HsUnexpected, kY700HsMsg3Again, kY700HsGroupAgain,
};
inline const char *y700HsEventName(uint32_t e)
{
  switch (e) {
  case kY700HsMsg1: return "message 1 answered with message 2";
  case kY700HsMsg3: return "message 3 checked (MIC, RSN element, group key): message 4, the keys, the port";
  case kY700HsGroup: return "a group key message 1 checked: its message 2 and the new group key";
  case kY700HsNotKey: return "not an RSN key frame: ignored";
  case kY700HsVersion: return "a key descriptor version other than the AKM's: ignored";
  case kY700HsReplay: return "an old replay counter: ignored";
  case kY700HsOrder: return "out of order: ignored";
  case kY700HsMic: return "the MIC does not match (a wrong password?)";
  case kY700HsUnwrap: return "its key data does not unwrap: leaving";
  case kY700HsRsnDiffers: return "its RSN element (or RSNXE) differs from the beacon's: leaving";
  case kY700HsNoGtk: return "no usable group key (or malformed key data): leaving";
  case kY700HsAnonce: return "message 3's ANonce is not message 1's: ignored";
  case kY700HsUnexpected: return "a key frame this side does not expect: ignored";
  case kY700HsMsg3Again: return "message 3 again (our message 4 lost?): message 4 again, the keys not installed twice";
  case kY700HsGroupAgain: return "a group key message 1 again with the installed key: answered, not installed again";
  default: return "ignored";
  }
}

inline void y700HsReset(Y700Hs &h) { y700c::wipe(&h, sizeof h); h = Y700Hs{}; }
// Codex WF11 P1: our message 4 did not leave (the queue refused or dropped it): its keys are not installed, the access point's next
// message 3 is taken in full again (its new replay counter).
inline void y700HsUnsent(Y700Hs &h, bool message4)
{
  if (message4 && h.state == 2) h.state = 1, h.snonceFresh = true;
  h.gtkIndex = 0;
  y700c::wipe(h.gtk, sizeof h.gtk);
}

namespace hsdetail {
using namespace y700c;
inline uint32_t be16(const uint8_t *p) { return uint32_t(p[0]) << 8 | p[1]; }
inline uint32_t keyVersion(uint8_t akm) { return akm == 6 ? 3u : 0u; }   // 6: AES-128-CMAC (version 3); 8: AKM-defined (0)
inline void derivePtk(Y700Hs &h)
{
  uint8_t ctx[76];
  saedetail::macOrder(h.aa, h.spa, ctx);   // max, min: swap them into min, max
  uint8_t t[6];
  copy(t, ctx, 6), copy(ctx, ctx + 6, 6), copy(ctx + 6, t, 6);
  int c = 0;
  for (unsigned i = 0; i < 32 && !c; ++i) c = h.anonce[i] < h.snonce[i] ? -1 : h.anonce[i] > h.snonce[i] ? 1 : 0;
  copy(ctx + 12, c <= 0 ? h.anonce : h.snonce, 32);
  copy(ctx + 44, c <= 0 ? h.snonce : h.anonce, 32);
  kdfSha256(h.pmk, 32, "Pairwise key expansion", ctx, sizeof ctx, h.ptk, 384);
  wipe(ctx, sizeof ctx);
}
inline uint32_t build(Y700Hs &h, uint8_t *f, uint32_t capacity, uint32_t info, const uint8_t *nonce, const uint8_t *data, uint32_t dataLen)
{
  const uint32_t len = kY700KData + dataLen;
  if (capacity < len) return 0;
  for (uint32_t i = 0; i < len; ++i) f[i] = 0;
  f[0] = h.eapolVersion, f[1] = 3;
  f[2] = uint8_t((len - 4) >> 8), f[3] = uint8_t(len - 4);
  f[kY700KDesc] = 2;
  f[kY700KInfo] = uint8_t(info >> 8), f[kY700KInfo + 1] = uint8_t(info);
  copy(f + kY700KReplay, h.replay, 8);
  if (nonce) copy(f + kY700KNonce, nonce, 32);
  f[kY700KDataLen] = uint8_t(dataLen >> 8), f[kY700KDataLen + 1] = uint8_t(dataLen);
  if (dataLen) copy(f + kY700KData, data, dataLen);
  uint8_t mic[16];
  aesCmac(h.ptk, f, len, mic);
  copy(f + kY700KMic, mic, 16);
  return len;
}
inline bool micOk(const Y700Hs &h, const uint8_t *f, uint32_t len)
{
  uint8_t mic[16];
  aesCmac(h.ptk, f, len, mic, kY700KMic, 16);
  return ctEqual(mic, f + kY700KMic, 16);
}
// The decrypted key data: the RSN element (when `rsn`, it and the RSNXE must equal the beacon's), the GTK KDE. 0 ok, 1 no GTK, 2 differs.
inline int keyData(const Y700Hs &h, const uint8_t *d, uint32_t n, bool rsn, Y700HsOut &o)
{
  bool rsnSeen = false, rsnxeSeen = false;
  for (uint32_t at = 0; at + 2 <= n;) {
    const uint8_t id = d[at], len = d[at + 1];
    if (id == 0xdd && len == 0) break;   // padding
    if (at + 2 + len > n) return 3;      // Codex WF11 P1: a KDE cut short: malformed
    const uint8_t *b = d + at + 2;
    if (rsn && id == 48 && !rsnSeen) {
      rsnSeen = true;
      if (uint32_t(len) + 2 != h.apRsnLen || !ctEqual(d + at, h.apRsn, h.apRsnLen)) return 2;
    } else if (rsn && id == 244 && !rsnxeSeen) {
      // the beacon's RSNXE when known (the scan list does not keep it: Codex WF11 P0, then message 3's is taken as it is)
      rsnxeSeen = true;
      if (h.apRsnxeLen && (uint32_t(len) + 2 != h.apRsnxeLen || !ctEqual(d + at, h.apRsnxe, h.apRsnxeLen))) return 2;
    } else if (id == 0xdd && len >= 6 && b[0] == 0x00 && b[1] == 0x0f && b[2] == 0xac && b[3] == 1) {
      const uint32_t gl = len - 6u;
      if (gl != 16) return 3;   // Codex WF11 P1: the group cipher of AKM 6/8 is CCMP-128 (a 16-byte GTK)
      {
        o.gtkIndex = b[4] & 3;
        o.gtkLen = uint8_t(gl);
        copy(o.gtk, b + 6, gl);
      }
    }
    at += 2u + len;
  }
  if (rsn && (!rsnSeen || (h.apRsnxeLen && !rsnxeSeen))) return 2;
  return o.gtkLen == 16 && o.gtkIndex ? 0 : 1;
}
inline uint64_t le64(const uint8_t *p)
{
  uint64_t v = 0;
  for (int i = 7; i >= 0; --i) v = v << 8 | p[i];
  return v;
}
}  // namespace hsdetail

// The association's facts for the handshake: the PMK (SAE's, or the PSK for AKM 6), both addresses, both RSN elements (and RSNXEs, H2E).
inline void y700HsBegin(Y700Hs &h, uint8_t akm, const uint8_t pmk[32], const uint8_t *aa, const uint8_t *spa, const uint8_t *apRsn,
                        uint32_t apRsnLen, const uint8_t *ownRsn, uint32_t ownRsnLen, const uint8_t *apRsnxe, uint32_t apRsnxeLen,
                        const uint8_t *ownRsnxe, uint32_t ownRsnxeLen)
{
  y700HsReset(h);
  h.akm = akm;
  y700c::copy(h.pmk, pmk, 32);
  y700c::copy(h.aa, aa, 6);
  y700c::copy(h.spa, spa, 6);
  h.apRsnLen = uint8_t(apRsnLen <= sizeof h.apRsn ? apRsnLen : 0);
  y700c::copy(h.apRsn, apRsn, h.apRsnLen);
  h.ownRsnLen = uint8_t(ownRsnLen <= sizeof h.ownRsn ? ownRsnLen : 0);
  y700c::copy(h.ownRsn, ownRsn, h.ownRsnLen);
  h.apRsnxeLen = uint8_t(apRsnxeLen <= sizeof h.apRsnxe ? apRsnxeLen : 0);
  if (h.apRsnxeLen) y700c::copy(h.apRsnxe, apRsnxe, h.apRsnxeLen);
  h.ownRsnxeLen = uint8_t(ownRsnxeLen <= sizeof h.ownRsnxe ? ownRsnxeLen : 0);
  if (h.ownRsnxeLen) y700c::copy(h.ownRsnxe, ownRsnxe, h.ownRsnxeLen);
  h.active = true;
}

// One EAPOL PDU of the access point (from its 802.1X header on).
inline Y700HsOut y700HsOnEapol(Y700Hs &h, const uint8_t *f, uint32_t len, Y700Rng rng)
{
  using namespace hsdetail;
  Y700HsOut o;
  if (!h.active || len < kY700KData || f[1] != 3 || f[kY700KDesc] != 2) return (o.event = kY700HsNotKey), o;
  const uint32_t info = be16(f + kY700KInfo), dataLen = be16(f + kY700KDataLen);
  if (kY700KData + dataLen > len || be16(f + 2) + 4 > len) return (o.event = kY700HsNotKey), o;
  if ((info & kY700KiVersion) != keyVersion(h.akm)) return (o.event = kY700HsVersion), o;
  int cmp = 0;
  for (unsigned i = 0; i < 8 && !cmp; ++i) cmp = f[kY700KReplay + i] < h.replay[i] ? -1 : f[kY700KReplay + i] > h.replay[i] ? 1 : 0;
  if (h.replaySeen && cmp <= 0 && (info & kY700KiMic)) return (o.event = kY700HsReplay), o;
  const uint32_t ver = keyVersion(h.akm);
  if ((info & kY700KiPairwise) && (info & kY700KiAck) && !(info & kY700KiMic)) {   // message 1
    if (h.replaySeen && cmp < 0) return (o.event = kY700HsReplay), o;
    h.eapolVersion = (f[0] == 1 || f[0] == 2 || f[0] == 3) ? f[0] : 2;
    copy(h.anonce, f + kY700KNonce, 32);
    copy(h.replay, f + kY700KReplay, 8);
    h.replaySeen = true;
    if (h.state != 1 || !h.snonceFresh) rng(h.snonce, 32);   // a repeated message 1 (message 2 lost): the same SNonce again
    h.snonceFresh = true;
    derivePtk(h);
    uint8_t data[80];
    uint32_t dl = 0;
    copy(data, h.ownRsn, h.ownRsnLen), dl += h.ownRsnLen;
    if (h.ownRsnxeLen) copy(data + dl, h.ownRsnxe, h.ownRsnxeLen), dl += h.ownRsnxeLen;
    o.txLen = build(h, o.tx, sizeof o.tx, ver | kY700KiPairwise | kY700KiMic, h.snonce, data, dl);
    h.state = 1;
    o.event = kY700HsMsg1;
    return o;
  }
  if ((info & kY700KiPairwise) && (info & kY700KiAck) && (info & kY700KiMic) && (info & kY700KiInstall)) {   // message 3
    if (h.state == 2 && ctEqual(f + kY700KNonce, h.anonce, 32) && micOk(h, f, len)) {   // Codex WF11 P1: message 4 was lost: again,
      copy(h.replay, f + kY700KReplay, 8);                                              // without the keys a second time
      o.txLen = build(h, o.tx, sizeof o.tx, ver | kY700KiPairwise | kY700KiMic | kY700KiSecure, nullptr, nullptr, 0);
      o.event = kY700HsMsg3Again;
      return o;
    }
    if (h.state != 1) return (o.event = kY700HsOrder), o;
    if (!ctEqual(f + kY700KNonce, h.anonce, 32)) return (o.event = kY700HsAnonce), o;
    if (!micOk(h, f, len)) {
      o.event = kY700HsMic;
      if (++h.badMic >= 3) o.leave = 14;   // MIC failure
      return o;
    }
    copy(h.replay, f + kY700KReplay, 8);
    uint8_t plain[256];
    if (!(info & kY700KiEncrypted) || dataLen < 24 || dataLen % 8 || dataLen - 8 > sizeof plain ||
        !aesUnwrap(h.ptk + 16, f + kY700KData, dataLen, plain))
      return (o.event = kY700HsUnwrap), (o.leave = 1), o;
    const int kd = keyData(h, plain, dataLen - 8, true, o);
    wipe(plain, sizeof plain);
    if (kd == 2) return (o.event = kY700HsRsnDiffers), (o.leave = 17), wipe(o.gtk, sizeof o.gtk), o;
    if (kd != 0) return (o.event = kY700HsNoGtk), (o.leave = 1), wipe(o.gtk, sizeof o.gtk), o;
    o.txLen = build(h, o.tx, sizeof o.tx, ver | kY700KiPairwise | kY700KiMic | kY700KiSecure, nullptr, nullptr, 0);
    o.pairwise = true;
    copy(o.tk, h.ptk + 32, 16);
    o.group = true;
    o.rsc = le64(f + kY700KRsc) & 0xffffffffffffull;
    o.authorize = true;
    h.state = 2;
    h.snonceFresh = false;
    h.gtkIndex = o.gtkIndex;
    copy(h.gtk, o.gtk, 16);
    o.event = kY700HsMsg3;
    return o;
  }
  if (!(info & kY700KiPairwise) && (info & kY700KiAck) && (info & kY700KiMic)) {   // group message 1
    if (h.state != 2) return (o.event = kY700HsOrder), o;
    if (!micOk(h, f, len)) return (o.event = kY700HsMic), o;
    uint8_t plain[256];
    if (dataLen < 24 || dataLen % 8 || dataLen - 8 > sizeof plain || !aesUnwrap(h.ptk + 16, f + kY700KData, dataLen, plain))
      return (o.event = kY700HsUnwrap), o;
    copy(h.replay, f + kY700KReplay, 8);
    const int kd = keyData(h, plain, dataLen - 8, false, o);
    wipe(plain, sizeof plain);
    if (kd != 0) return (o.event = kY700HsNoGtk), wipe(o.gtk, sizeof o.gtk), o;
    o.txLen = build(h, o.tx, sizeof o.tx, ver | kY700KiMic | kY700KiSecure, nullptr, nullptr, 0);
    if (o.gtkIndex == h.gtkIndex && ctEqual(o.gtk, h.gtk, 16)) {   // Codex WF11 P1: the same key again: answered, not installed again
      wipe(o.gtk, sizeof o.gtk);
      o.gtkLen = 0;
      o.event = kY700HsGroupAgain;
      return o;
    }
    o.group = true;
    h.gtkIndex = o.gtkIndex;
    copy(h.gtk, o.gtk, 16);
    o.rsc = le64(f + kY700KRsc) & 0xffffffffffffull;
    o.event = kY700HsGroup;
    return o;
  }
  o.event = kY700HsUnexpected;
  return o;
}

}  // namespace pianowifi
