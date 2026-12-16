// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700-WF (WF11, docs/status/wf11.md): the bodies of the WPA3 hooks WifiSta.h calls (Y700WifiRsn.h declares them), included at the end
// of WifiSta.h. Per candidate: the AKM (SAE before PSK-SHA256 before WPA2-PSK, as far as the profile allows and the access point offers),
// management frame protection as the access point asks, our RSN element; for SAE the authentication step's commit and confirm (Open
// System's single frame otherwise, unchanged). Only frames and the station's own WMI commands (WifiSta.h's postFrame); no register.
#pragma once
#include "Y700WifiRsn.h"

namespace pianowifi {

namespace y700rsn {
constexpr uint16_t kCapMfpc = 1u << 7, kCapMfpr = 1u << 6;
constexpr uint8_t kBipCmac128 = 6;
// The access point's group management cipher (its RSN element after the capabilities and the PMKID list), 0 when it names none.
inline uint8_t groupMgmt(const ScanEntry &n)
{
  const uint8_t *e = n.rsnElement;
  const uint32_t len = n.rsnElementLength;
  if (len < 2 || e[0] != 48) return 0;
  uint32_t at = 2 + 2 + 4;   // id, length, version, group
  for (int list = 0; list < 2; ++list) {
    if (at + 2 > len) return 0;
    const uint32_t count = uint32_t(e[at] | e[at + 1] << 8);
    at += 2 + 4 * count;
  }
  at += 2;   // capabilities
  if (at + 2 > len) return 0;
  at += 2 + 16u * uint32_t(e[at] | e[at + 1] << 8);   // PMKIDs
  if (at + 4 > len || e[at] != 0x00 || e[at + 1] != 0x0f || e[at + 2] != 0xac) return 0;
  return e[at + 3];
}
inline bool passphrase(const Y700StaRsn &r)
{
  if (r.pwLen < 8 || r.pwLen > 63) return false;
  for (uint32_t i = 0; i < r.pwLen; ++i)
    if (r.pw[i] < 0x20 || r.pw[i] > 0x7e) return false;
  return true;
}
inline void buildRsn(Y700StaRsn &r, uint8_t group, uint8_t akm, uint8_t mgmt)
{
  uint8_t *e = r.ownRsn;
  uint32_t at = 0;
  e[at++] = 48;
  e[at++] = 0;
  e[at++] = 1, e[at++] = 0;
  auto suite = [&](uint8_t t) { e[at++] = 0x00, e[at++] = 0x0f, e[at++] = 0xac, e[at++] = t; };
  suite(group);
  e[at++] = 1, e[at++] = 0;
  suite(kRsnCipherCcmp);
  e[at++] = 1, e[at++] = 0;
  suite(akm);
  const uint16_t caps = uint16_t((r.pmf ? kCapMfpc : 0) | (r.mfpr ? kCapMfpr : 0));
  e[at++] = uint8_t(caps), e[at++] = uint8_t(caps >> 8);
  if (r.pmf && mgmt && mgmt != kBipCmac128) {   // a group management cipher other than the default must be named (with no PMKID)
    e[at++] = 0, e[at++] = 0;
    suite(mgmt);
  }
  e[1] = uint8_t(at - 2);
  r.ownRsnLen = uint8_t(at);
}
inline void report(Sta &s, uint32_t event, uint32_t detail)
{
  if (s.report) s.report(s.ctx, kStaRepY700, event, detail);
}
}  // namespace y700rsn

// Every candidate starts without our RSN element and without SAE (WifiSta.h's securityFits calls this first).
inline void y700StaCandidate(Sta &s)
{
  Y700StaRsn &r = s.y700;
  r.own = r.pmf = r.mfpr = r.sae = r.h2e = r.h2eTried = r.pmkReady = false;
  r.ownRsnLen = r.ownRsnxeLen = 0;
  r.saeStep = 0;
  y700SaeWipe(r.sae_);
  y700c::wipe(r.pmk, sizeof r.pmk);
  r.keyed = false;   // WF12: no key, no protected management frame
  r.mgmtTxPn = r.mgmtRxPn = 0;
}

// The AKM of this candidate for a profile with the permission bits (WPA2-PSK's own path otherwise): SAE when allowed, offered, with a
// passphrase (8-63 printable characters) and a CCMP group; else PSK-SHA256 when allowed and offered with a CCMP group; else WPA2-PSK as
// WifiSta.h takes it (the supplicant's, no PMF, refused when the access point requires PMF). PMF (802.11w) as the access point offers it
// (MFPC) or requires it (MFPR) for AKM 6 and 8.
inline bool y700SecurityFits(Sta &s)
{
  Y700StaRsn &r = s.y700;
  const ScanEntry &n = s.choice.net;
  const ScanSecurity &sec = n.security;
  if (!sec.rsn || sec.truncated || !(sec.pairwise & (1u << kRsnCipherCcmp))) return false;
  const bool groupCcmp = sec.groupCipher == kRsnCipherCcmp;
  uint8_t akm = 0;
  // Codex WF11 P1: SAE only with the access point's PMF (WPA3-Personal requires it; then ours is required too)
  if ((r.allow & kY700ProfileSae) && (sec.akm & (1u << kRsnAkmSae)) && groupCcmp && (sec.rsnCaps & y700rsn::kCapMfpc) &&
      y700rsn::passphrase(r) && r.rng) akm = kRsnAkmSae;
  else if ((r.allow & kY700ProfileAkm6) && (sec.akm & (1u << kRsnAkmPskSha256)) && groupCcmp) akm = kRsnAkmPskSha256;
  else if ((sec.akm & (1u << kRsnAkmPsk)) && !(sec.rsnCaps & kRsnCapMfpRequired) &&
           (groupCcmp || sec.groupCipher == kRsnCipherTkip)) akm = kRsnAkmPsk;
  if (!akm) return false;
  s.rsn = true;
  s.groupCipher = sec.groupCipher;
  s.pairwise = kRsnCipherCcmp;
  s.akm = akm;
  if (akm == kRsnAkmPsk) {
    y700rsn::report(s, kY700EvAkm, akm);
    return true;   // WifiSta.h's RSN element and the supplicant's handshake, as for any WPA2 join
  }
  r.own = true;
  r.pmf = (sec.rsnCaps & y700rsn::kCapMfpc) != 0;
  r.mfpr = r.pmf && ((sec.rsnCaps & y700rsn::kCapMfpr) != 0 || akm == kRsnAkmSae);
  r.sae = akm == kRsnAkmSae;
  const uint8_t mgmt = r.pmf ? y700rsn::groupMgmt(n) : 0;
  y700rsn::buildRsn(r, sec.groupCipher, akm, mgmt);
  y700rsn::report(s, kY700EvAkm, uint32_t(akm) | (r.pmf ? 1u << 8 : 0u) | (r.mfpr ? 1u << 9 : 0u) | uint32_t(mgmt) << 16);
  return true;
}

// Our RSN element in place of WifiDot11.h's (its 22 bytes: AKM 6/8 need the capabilities, maybe a management cipher), then our RSNXE
// (hash to element). Returns the frame's new length, 0 when it does not fit.
inline uint32_t y700AssocRsn(Sta &s, uint8_t *f, uint32_t capacity, uint32_t length)
{
  const Y700StaRsn &r = s.y700;
  uint32_t at = kDot11HeaderBytes + 4;
  while (at + 2 <= length && f[at] != 48) at += 2u + f[at + 1];
  if (at + 2 > length || f[at + 1] != 20) return 0;
  const uint32_t old = 22, add = r.ownRsnLen + r.ownRsnxeLen;
  if (length - old + add > capacity) return 0;
  const uint32_t tail = at + old;
  if (add > old)
    for (uint32_t i = length; i-- > tail;) f[i + add - old] = f[i];
  else
    for (uint32_t i = tail; i < length; ++i) f[i + add - old] = f[i];
  y700c::copy(f + at, r.ownRsn, r.ownRsnLen);
  y700c::copy(f + at + r.ownRsnLen, r.ownRsnxe, r.ownRsnxeLen);
  return length - old + add;
}

namespace y700rsn {
// The password element (hunting and pecking first; hash to element when the access point refused that), our commit.
inline bool saeReady(Sta &s)
{
  Y700StaRsn &r = s.y700;
  if (r.sae_.committed) return true;
  const uint8_t *own = s.env.ownMac, *peer = s.bssid;
  bool ok;
  if (r.h2e) {
    y700c::Pt pt;
    ok = y700SaePt(s.ssid, s.ssidLength, r.pw, r.pwLen, nullptr, 0, pt) && y700SaePweH2e(r.sae_, pt, own, peer);
    r.ownRsnxe[0] = 244, r.ownRsnxe[1] = 1, r.ownRsnxe[2] = 1u << 5;   // RSNXE: SAE hash to element (field length 0 in bits 0-3)
    r.ownRsnxeLen = 3;
  } else {
    ok = y700SaePweHnp(r.sae_, own, peer, r.pw, r.pwLen);
  }
  report(s, kY700EvSaePwe, ok ? 1 : 0);
  return ok && y700SaeCommit(r.sae_, r.rng);
}
}  // namespace y700rsn

// The authentication step's frame for SAE: our commit (transaction 1) until the access point's commit came, then our confirm (2).
inline bool y700PostSae(Sta &s)
{
  using namespace dot11detail;
  Y700StaRsn &r = s.y700;
  const StaDma &d = s.env.frame[kStaFrameAuth];
  if (!d.va || d.bytes < kDot11HeaderBytes + 6 + 200 || !s.env.ownMac) return false;
  const bool confirm = r.saeStep == 2;
  if (!confirm && !y700rsn::saeReady(s)) return false;
  uint8_t *f = d.va;
  header(f, kDot11Auth, s.bssid, s.env.ownMac, s.bssid, ++s.seq);
  uint8_t *b = f + kDot11HeaderBytes;
  put16(b, kY700SaeAlg);
  put16(b + 2, confirm ? 2 : 1);
  put16(b + 4, confirm ? 0 : r.h2e ? kY700StatusSaeH2e : 0);
  const uint32_t room = d.bytes - kDot11HeaderBytes - 6;
  const uint32_t n = confirm ? y700SaeWriteConfirm(r.sae_, b + 6, room) : y700SaeWriteCommit(r.sae_, b + 6, room);
  if (!n) return false;
  if (!confirm) r.saeStep = 1;
  y700rsn::report(s, confirm ? kY700EvSaeConfirm : kY700EvSaeCommit,
                  confirm ? r.sae_.sendConfirm : (r.h2e ? 1u : 0u) | uint32_t(r.sae_.tokenLen) << 8);
  return stadetail::postFrame(s, kStaFrameAuth, kDot11HeaderBytes + 6 + n, kDot11Auth);
}

// An authentication frame of the access point to us while SAE runs (WifiSta.h's staOnEvent gives it here first). True: it was ours.
inline bool y700SaeRx(Sta &s, const uint8_t *f, uint32_t length, uint64_t nowMs)
{
  using namespace stadetail;
  Y700StaRsn &r = s.y700;
  if (length < kDot11HeaderBytes + 6) return true;
  const uint8_t *b = f + kDot11HeaderBytes;
  const uint32_t alg = uint32_t(b[0] | b[1] << 8), seq = uint32_t(b[2] | b[3] << 8), status = uint32_t(b[4] | b[5] << 8);
  const uint8_t *body = b + 6;
  const uint32_t bodyLength = length - kDot11HeaderBytes - 6;
  ++s.mgmtOurs;
  if (s.step != kStaAuth || r.saeStep == 0 || r.saeStep == 3) return true;
  if (alg != kY700SaeAlg) {   // e.g. "algorithm not supported"
    y700rsn::report(s, kY700EvSaeStatus, status | seq << 16);
    failCandidate(s, kStaErrAuthRefused, nowMs);
    return true;
  }
  if (seq == 1) {
    if (status == kY700StatusSaeToken) {
      y700rsn::report(s, kY700EvSaeStatus, status | seq << 16);
      if (r.saeStep == 1 && y700SaeTakeToken(r.sae_, body, bodyLength)) s.frameOut = false;   // the commit again, with the token
      return true;
    }
    const uint32_t want = r.h2e ? kY700StatusSaeH2e : 0;
    if (status != want) {
      y700rsn::report(s, kY700EvSaeStatus, status | seq << 16);
      if (r.saeStep == 1 && !r.h2eTried) {   // hunting and pecking refused (an H2E-only network?): once more with hash to element
        r.h2eTried = true;
        r.h2e = !r.h2e;
        y700SaeWipe(r.sae_);
        r.ownRsnxeLen = 0;
        r.saeStep = 0;
        s.tries = 0;
        s.frameOut = false;
        y700rsn::report(s, kY700EvSaeH2e, status);
        return true;
      }
      failCandidate(s, kStaErrAuthRefused, nowMs);
      return true;
    }
    if (r.saeStep != 1) {   // the access point sent its commit again: our confirm again
      if (r.saeStep == 2) s.frameOut = false;
      return true;
    }
    const int problem = y700SaeParseCommit(r.sae_, body, bodyLength);
    y700rsn::report(s, kY700EvSaePeerCommit, uint32_t(problem));
    if (problem == kY700SaeReflection) return true;   // silently dropped (12.4.8.6.4)
    if (problem) {
      failCandidate(s, kStaErrAuthRefused, nowMs);
      return true;
    }
    r.saeStep = 2;
    s.tries = 0;
    s.frameOut = false;   // staRun sends our confirm at once
    return true;
  }
  if (seq == 2) {
    if (r.saeStep != 2) return true;
    if (status != 0) {
      y700rsn::report(s, kY700EvSaeStatus, status | seq << 16);
      failCandidate(s, kStaErrAuthRefused, nowMs);
      return true;
    }
    const bool ok = y700SaeCheckConfirm(r.sae_, body, bodyLength);
    y700rsn::report(s, kY700EvSaeDone, ok ? 1 : 0);
    if (!ok) {
      failCandidate(s, kStaErrAuthRefused, nowMs);
      return true;
    }
    y700c::copy(r.pmk, r.sae_.pmk, 32);
    r.pmkReady = true;
    y700SaeWipe(r.sae_);
    r.saeStep = 3;
    s.authAnswered = true;
    s.authStatus = 0;
    s.authMs = uint32_t(nowMs - s.sentAt);
    say(s, kStaRepAuthAnswer, 0, s.authMs);
    s.tries = 0;
    s.frameOut = false;
    enter(s, kStaAssoc, nowMs, s.options.frameWaitMs * 2);
    return true;
  }
  return true;
}

// WF12: an association answer of the access point's with status 30: the same request again after the time it names (Linux: mac80211), the
// authentication kept. True: the answer is dealt with (the request waits in WifiSta.h's pace); false: the candidate failed as before.
inline bool y700Comeback(Sta &s, const uint8_t *f, uint32_t length, uint16_t status, uint64_t nowMs)
{
  Y700StaRsn &r = s.y700;
  if (status != kY700StatusComeback || !r.own || !r.pmf || s.step != kStaAssoc) return false;   // only ours with PMF: WPA2 as before
  const uint32_t asked = y700ComebackMs(f, length), wait = y700ComebackWait(asked, r.comebacks, r.comebackMs, nowMs - r.joinAt);
  y700rsn::report(s, kY700EvComeback, wait | (asked > 0xffff ? 0xffffu : asked) << 16);
  if (!wait) return false;
  ++r.comebacks;
  r.comebackMs += wait;
  s.assocAnswered = false;   // not an outcome yet (staAppleAssociateResult)
  s.assocStatus = 0;
  s.tries = 0;
  s.frameOut = false;
  s.pace = nowMs + wait;
  return true;
}

// WF12 (y700-wifi-phy=4): the candidate's copy of the network without its 40 MHz (the capability, its short guard interval, the secondary
// channel), and our association request without ours, so that neither side uses more than 20 MHz.
inline void y700Ht20Network(ScanEntry &net)
{
  net.htCap[0] = uint8_t(net.htCap[0] & ~(kDot11HtCap40 | kDot11HtCapSgi40));
  net.htOp[1] = uint8_t(net.htOp[1] & ~7u);
}
inline void y700Ht20Request(uint8_t *f, uint32_t length)
{
  for (uint32_t at = kDot11HeaderBytes + 4; at + 2 <= length && at + 2 + f[at + 1] <= length; at += 2u + f[at + 1])
    if (f[at] == 45 && f[at + 1] == 26) f[at + 2] = uint8_t(f[at + 2] & ~(kDot11HtCap40 | kDot11HtCapSgi40));
}

// WF12: a robust management frame of ours (the teardown's deauthentication, the block-ack answers) protected once the pairwise key is in
// the firmware and PMF was negotiated; as it is otherwise (every WPA2 join). Returns its length, 0 when it does not fit.
inline uint32_t y700Protect(Sta &s, uint8_t *f, uint32_t length, uint32_t capacity)
{
  Y700StaRsn &r = s.y700;
  if (!r.own || !r.pmf || !r.keyed) return length;
  return y700MfpSeal(f, length, capacity, r.mgmtTxPn);
}

}  // namespace pianowifi
