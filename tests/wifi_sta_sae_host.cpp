// SPDX-License-Identifier: BSD-2-Clause-Patent
// tests/wifi_sta_sae_host.cpp (task WF11, ASan/UBSan): the WPA3 hooks of the patched WifiSta.h (Y700WifiRsnSta.h) on reference A's join
// machine: the AKM chosen per access point (SAE, PSK-SHA256, WPA2-PSK; PMF), our RSN element in the association request, the SAE
// authentication step against an access point modelled with Y700WifiSae.h (commit, confirm, an anti-clogging token, a refused hunting
// and pecking answered with hash to element, a wrong password), and a WPA2 profile (no permission bits) taking reference A's path
// byte for byte (the association request against reference A's own builder).
#include <cstdio>
#include <cstring>
#include <vector>
#include "WifiSta.h"

using namespace pianowifi;

static int gFail;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++gFail; } } while (0)

static uint32_t gSeed = 99;
static void rng(uint8_t *o, size_t n) { for (size_t i = 0; i < n; ++i) { gSeed = gSeed * 1664525u + 1013904223u; o[i] = uint8_t(gSeed >> 24); } }

static const uint8_t kOwn[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55}, kAp[6] = {0x60, 0x01, 0x02, 0x03, 0x04, 0x05};
static uint8_t gFrames[kAssocFrameBuffers][kAssocFrameBytes];
static uint8_t gReoq[16 * 512 + 512];

struct Rig {
  ScanListWith<4> list;
  Sta s;
  std::vector<uint32_t> events;
};
static void reporter(void *ctx, uint32_t what, uint32_t a, uint32_t b)
{
  if (what == kStaRepY700) static_cast<Rig *>(ctx)->events.push_back(a << 24 | (b & 0xffffff));
  if (what == kStaRepScanPlan) static_cast<Rig *>(ctx)->events.push_back(0xff000000u | (b & 0xff));   // the scan's kind
  if (what == kStaRepChosen) static_cast<Rig *>(ctx)->events.push_back(0xfe000000u | a);
}


// a network entry: the name, the RSN element as the beacon carries it
static void entry(Rig &r, const std::vector<uint8_t> &rsn, uint32_t freq = 5180)
{
  ScanEntry &e = r.list.entries[0];
  e = ScanEntry{};
  std::memcpy(e.bssid, kAp, 6);
  std::memcpy(e.ssidRaw, "net", 3);
  std::memcpy(e.ssid, "net", 3);
  e.ssidLength = 3;
  e.freq = freq;
  e.channel = 36;
  e.rssi = -40;
  e.capability = 0x11;
  e.rateCount = 3;
  e.rates[0] = 0x8c, e.rates[1] = 0x98, e.rates[2] = 0xb0;
  std::memcpy(e.rsnElement, rsn.data(), rsn.size());
  e.rsnElementLength = uint8_t(rsn.size());
  wmiParseRsn(e.security, rsn.data() + 2, uint32_t(rsn.size() - 2));
  r.list.count = 1;
}
static void begin(Rig &r, uint8_t allow, const char *pw)
{
  StaEnv env;
  env.ownMac = kOwn;
  env.scan = &r.list;
  for (unsigned i = 0; i < kAssocFrameBuffers; ++i) env.frame[i] = StaDma{gFrames[i], 0x10000000ull + i * 0x1000, kAssocFrameBytes};
  env.reoq = StaDma{gReoq, 0x20000000ull, sizeof gReoq};
  r.s.report = reporter;
  r.s.ctx = &r;
  staBegin(r.s, StaOptions{}, env, 0);
  CHECK(staSetProfile(r.s, reinterpret_cast<const uint8_t *>("net"), 3, 1, nullptr));
  r.s.y700.allow = allow;
  r.s.y700.rng = rng;
  r.s.y700.pwLen = uint8_t(std::strlen(pw));
  std::memcpy(r.s.y700.pw, pw, r.s.y700.pwLen);
  r.s.choice = stadetail::choose(r.s);
  for (unsigned i = 0; i < 6; ++i) r.s.bssid[i] = r.s.choice.net.bssid[i];
}
static std::vector<uint8_t> rsnOf(std::vector<uint8_t> akms, uint16_t caps, uint8_t group = 4)
{
  std::vector<uint8_t> e = {48, 0, 1, 0, 0, 0x0f, 0xac, group, 1, 0, 0, 0x0f, 0xac, 4, uint8_t(akms.size()), 0};
  for (uint8_t a : akms) e.insert(e.end(), {0, 0x0f, 0xac, a});
  e.push_back(uint8_t(caps)), e.push_back(uint8_t(caps >> 8));
  e[1] = uint8_t(e.size() - 2);
  return e;
}
static std::vector<uint8_t> findIe(const uint8_t *f, uint32_t n, uint8_t id)
{
  for (uint32_t at = kDot11HeaderBytes + 4; at + 2 <= n; at += 2u + f[at + 1])
    if (f[at] == id) return std::vector<uint8_t>(f + at, f + at + 2 + f[at + 1]);
  return {};
}
// the frame postFrame put into the authentication buffer (its length from the outbox's command)
static uint32_t lastLength(const Rig &r)
{
  uint32_t size = 0;
  const uint8_t *cmd = wmiFind(r.s.out + kWmiCmdHeaderBytes, r.s.outLength - kWmiCmdHeaderBytes, kWmiTagMgmtTxSendCmd, &size);
  return cmd ? wmiGet(cmd, 5) : 0;
}
static std::vector<uint8_t> apAuth(uint16_t seq, uint16_t status, const uint8_t *body, uint32_t n)
{
  std::vector<uint8_t> f(kDot11HeaderBytes + 6 + n, 0);
  f[0] = kDot11Auth;
  std::memcpy(f.data() + 4, kOwn, 6), std::memcpy(f.data() + 10, kAp, 6), std::memcpy(f.data() + 16, kAp, 6);
  f[24] = 3, f[26] = uint8_t(seq), f[28] = uint8_t(status), f[29] = uint8_t(status >> 8);
  if (n) std::memcpy(f.data() + 30, body, n);
  return f;
}

// One SAE run: `apPw` the access point's password; `token` asks for a token first; `h2eOnly` refuses hunting and pecking.
static bool saeRun(const char *staPw, const char *apPw, bool token, bool h2eOnly, uint8_t pmkOut[32])
{
  Rig r;
  entry(r, rsnOf({2, 8}, 0x80));
  begin(r, kY700ProfileAkm6 | kY700ProfileSae, staPw);
  CHECK(stadetail::securityFits(r.s) && r.s.akm == kRsnAkmSae && r.s.y700.sae && r.s.y700.pmf && r.s.y700.mfpr);   // SAE: PMF required
  stadetail::enter(r.s, kStaAuth, 0, 500);
  CHECK(stadetail::postAuth(r.s));
  std::vector<uint8_t> f(gFrames[kStaFrameAuth], gFrames[kStaFrameAuth] + lastLength(r));
  staSent(r.s, 1);
  CHECK(f.size() == 24 + 6 + 98 && f[24] == 3 && f[26] == 1 && f[28] == 0);
  Y700Sae ap;
  if (token) {
    const uint8_t ask[] = {19, 0, 7, 7, 7, 7};
    CHECK(y700SaeRx(r.s, apAuth(1, 76, ask, sizeof ask).data(), 24 + 6 + 6, 2) && !r.s.frameOut);
    CHECK(stadetail::postAuth(r.s));
    f.assign(gFrames[kStaFrameAuth], gFrames[kStaFrameAuth] + lastLength(r));
    staSent(r.s, 3);
    CHECK(f.size() == 24 + 6 + 98 + 4 && f[32] == 7 && f[35] == 7);
    f.erase(f.begin() + 32, f.begin() + 36);   // the access point reads the commit without its token
  }
  if (h2eOnly) {
    CHECK(y700SaeRx(r.s, apAuth(1, 1, nullptr, 0).data(), 30, 4) && r.s.y700.h2e && r.s.step == kStaAuth);
    CHECK(stadetail::postAuth(r.s));
    f.assign(gFrames[kStaFrameAuth], gFrames[kStaFrameAuth] + lastLength(r));
    staSent(r.s, 5);
    CHECK(f.size() == 24 + 6 + 98 && f[28] == 126 && r.s.y700.ownRsnxeLen == 3);
    y700c::Pt pt;
    CHECK(y700SaePt(reinterpret_cast<const uint8_t *>("net"), 3, reinterpret_cast<const uint8_t *>(apPw), std::strlen(apPw), nullptr, 0, pt));
    CHECK(y700SaePweH2e(ap, pt, kAp, kOwn));
  } else {
    CHECK(y700SaePweHnp(ap, kAp, kOwn, reinterpret_cast<const uint8_t *>(apPw), std::strlen(apPw)));
  }
  CHECK(y700SaeCommit(ap, rng));
  CHECK(y700SaeParseCommit(ap, f.data() + 30, uint32_t(f.size() - 30)) == kY700SaeOk);
  uint8_t c[120];
  const uint32_t cn = y700SaeWriteCommit(ap, c, sizeof c);
  auto apCommit = apAuth(1, h2eOnly ? 126 : 0, c, cn);
  CHECK(y700SaeRx(r.s, apCommit.data(), uint32_t(apCommit.size()), 10) && r.s.y700.saeStep == 2 && !r.s.frameOut);
  CHECK(stadetail::postAuth(r.s));
  f.assign(gFrames[kStaFrameAuth], gFrames[kStaFrameAuth] + lastLength(r));
  staSent(r.s, 11);
  CHECK(f.size() == 24 + 6 + 34 && f[26] == 2 && f[28] == 0);
  const bool apOk = y700SaeCheckConfirm(ap, f.data() + 30, 34);
  uint8_t k[40];
  const uint32_t kn = y700SaeWriteConfirm(ap, k, sizeof k);
  auto apConfirm = apAuth(2, 0, k, kn);
  CHECK(y700SaeRx(r.s, apConfirm.data(), uint32_t(apConfirm.size()), 12));
  const bool staOk = r.s.step == kStaAssoc && r.s.y700.pmkReady && r.s.authAnswered;
  CHECK(apOk == staOk);
  if (staOk) {
    CHECK(std::memcmp(r.s.y700.pmk, ap.pmk, 32) == 0);
    std::memcpy(pmkOut, r.s.y700.pmk, 32);
    // the association request carries our RSN element: AKM 8, MFPC (and the RSNXE after it with hash to element)
    CHECK(stadetail::postAssoc(r.s));
    const uint32_t n = lastLength(r);
    auto rsn = findIe(gFrames[kStaFrameAssoc], n, 48);
    const std::vector<uint8_t> want = {48, 20, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 8, 0xc0, 0};
    CHECK(rsn == want);
    auto x = findIe(gFrames[kStaFrameAssoc], n, 244);
    CHECK(h2eOnly ? (x == std::vector<uint8_t>{244, 1, 0x20}) : x.empty());
  } else {
    CHECK(r.s.step != kStaAssoc);
  }
  return staOk;
}

static void choices()
{
  {   // WPA2 profile (no bits): reference A's path, its RSN element, no PMF, even when the network offers SAE
    Rig r;
    entry(r, rsnOf({2, 8}, 0x80));
    begin(r, 0, "password1");
    CHECK(stadetail::securityFits(r.s) && r.s.akm == kRsnAkmPsk && !r.s.y700.own && !r.s.y700.pmf && !r.s.y700.sae);
    CHECK(stadetail::postAssoc(r.s));
    const uint32_t n = lastLength(r);
    std::vector<uint8_t> got(gFrames[kStaFrameAssoc], gFrames[kStaFrameAssoc] + n);
    AssocRequest q;   // reference A's own builder, the same inputs
    q.own = kOwn, q.bssid = kAp, q.ssid = r.s.ssid, q.ssidLength = 3, q.band5 = true, q.seq = r.s.seq, q.net = &r.s.choice.net;
    q.rsn = true, q.groupCipher = 4, q.pairwise = 4, q.akm = 2, q.maxPowerDbm = int8_t(r.s.choice.powerDbm);
    q.firstChannel = 36, q.channelCount = 4;
    uint8_t ref[1024];
    const uint32_t rn = dot11BuildAssocRequest(ref, sizeof ref, q);
    CHECK(rn == n && std::memcmp(ref, got.data(), n) == 0);
    PeerAssoc dummy;
    CHECK(!r.s.y700.pmf);
    (void)dummy;
  }
  {   // SAE allowed, the network WPA2 only: WPA2-PSK through the supplicant
    Rig r;
    entry(r, rsnOf({2}, 0));
    begin(r, kY700ProfileAkm6 | kY700ProfileSae, "password1");
    CHECK(stadetail::securityFits(r.s) && r.s.akm == 2 && !r.s.y700.own);
  }
  {   // PSK-SHA256 allowed (airportd's SHA256_PSK), a 64-hex PMK, a network of 2, 6 and 8 with PMF required: AKM 6, MFPC and MFPR
    Rig r;
    entry(r, rsnOf({2, 6, 8}, 0xc0));
    begin(r, kY700ProfileAkm6, "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff");
    CHECK(stadetail::securityFits(r.s) && r.s.akm == 6 && r.s.y700.own && r.s.y700.pmf && r.s.y700.mfpr && !r.s.y700.sae);
    CHECK(r.s.y700.ownRsn[19] == 6 && r.s.y700.ownRsn[20] == 0xc0 && r.s.y700.ownRsnLen == 22);
  }
  {   // SAE allowed but only a 64-hex key: no SAE; a network of 8 only: refused
    Rig r;
    entry(r, rsnOf({8}, 0xc0));
    begin(r, kY700ProfileAkm6 | kY700ProfileSae, "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff");
    CHECK(!stadetail::securityFits(r.s));
  }
  {   // SAE offered without the access point's PMF (MFPC 0): not SAE (WPA3 needs PMF); PSK-SHA256 or WPA2 instead
    Rig r;
    entry(r, rsnOf({2, 8}, 0));
    begin(r, kY700ProfileAkm6 | kY700ProfileSae, "password1");
    CHECK(stadetail::securityFits(r.s) && r.s.akm == 2 && !r.s.y700.sae);
  }
  {   // WPA2 with PMF required (AKM 2 only): refused as before
    Rig r;
    entry(r, rsnOf({2}, 0xc0));
    begin(r, kY700ProfileAkm6 | kY700ProfileSae, "password1");
    CHECK(!stadetail::securityFits(r.s));
  }
  {   // a group management cipher other than BIP-CMAC-128 (BIP-GMAC-256, 12) is named in our element after an empty PMKID list
    Rig r;
    auto e = rsnOf({8}, 0x80);
    e.insert(e.end(), {0, 0, 0, 0x0f, 0xac, 12});
    e[1] = uint8_t(e.size() - 2);
    entry(r, e);
    begin(r, kY700ProfileSae, "password1");
    CHECK(stadetail::securityFits(r.s) && r.s.akm == 8 && r.s.y700.ownRsnLen == 28 && r.s.y700.ownRsn[1] == 26 &&
          r.s.y700.ownRsn[22] == 0 && r.s.y700.ownRsn[23] == 0 && r.s.y700.ownRsn[27] == 12);
  }
  {   // the next candidate (an AKM 2 one) leaves nothing of an SAE candidate behind
    Rig r;
    entry(r, rsnOf({8}, 0x80));
    begin(r, kY700ProfileSae, "password1");
    CHECK(stadetail::securityFits(r.s) && r.s.y700.sae);
    entry(r, rsnOf({2}, 0));
    r.s.choice = stadetail::choose(r.s);
    CHECK(stadetail::securityFits(r.s) && !r.s.y700.sae && !r.s.y700.own && !r.s.y700.pmf);
  }
  {   // staBegin keeps the profile's credential with the profile, as it keeps the name
    Rig r;
    entry(r, rsnOf({8}, 0x80));
    begin(r, kY700ProfileSae, "password1");
    StaEnv env = r.s.env;
    staBegin(r.s, StaOptions{}, env, 5);
    CHECK(r.s.profileSet && r.s.y700.allow == kY700ProfileSae && r.s.y700.pwLen == 9 && !std::memcmp(r.s.y700.pw, "password1", 9));
  }
}

// A network that hides its name (reference A's level 7, unchanged by WF11): the list has it nameless; level 7 probes for the name on the
// 5 GHz channels it may transmit on, then on 2.4 GHz; a probe answer names the entry and it is chosen.
static void hidden()
{
  Rig r;
  entry(r, rsnOf({2, 8}, 0x80));
  ScanEntry &e = r.list.entries[0];
  e.ssidLength = 0, e.hidden = true;
  std::memset(e.ssidRaw, 0, sizeof e.ssidRaw), std::memset(e.ssid, 0, sizeof e.ssid);
  begin(r, kY700ProfileSae, "password1");
  CHECK(!r.s.choice.found && r.s.step == kStaProfileWait);
  uint64_t t = 10;
  auto turns = [&](int n) { for (int i = 0; i < n; ++i, t += 30) { staRun(r.s, t); if (r.s.outLength) staSent(r.s, t); } };
  turns(2);
  CHECK(r.s.step == kStaRescan && r.s.hiddenSeen == 1);
  r.s.scanDone = true;
  turns(2);
  CHECK(r.s.step == kStaRescan);
  // the access point's probe answer (it names the network) on 5 GHz
  std::vector<uint8_t> pr(kDot11HeaderBytes + 12, 0);
  pr[0] = 0x50;
  std::memcpy(pr.data() + 10, kAp, 6), std::memcpy(pr.data() + 16, kAp, 6);
  pr[kDot11HeaderBytes + 8] = 100, pr[kDot11HeaderBytes + 10] = 0x11;
  const uint8_t ies[] = {0, 3, 'n', 'e', 't', 3, 1, 36};
  pr.insert(pr.end(), ies, ies + sizeof ies);
  const auto rsn = rsnOf({2, 8}, 0x80);
  pr.insert(pr.end(), rsn.begin(), rsn.end());
  WmiMgmtRx rx;
  rx.freq = 5180, rx.channel = 36, rx.signalDbm = rx.rssi = -40, rx.frame = pr.data(), rx.bytes = uint32_t(pr.size());
  CHECK(scanAdd(r.list, rx) && !r.list.entries[0].hidden && r.list.count == 1);
  r.s.scanDone = true;
  turns(2);
  std::vector<uint32_t> kinds;
  bool chosen = false;
  for (uint32_t ev : r.events) {
    if ((ev >> 24) == 0xff) kinds.push_back(ev & 0xff);
    if ((ev >> 24) == 0xfe) chosen = true;
  }
  CHECK(kinds.size() == 2 && kinds[0] == 1 && kinds[1] == 2);   // directed 5 GHz, then directed 2.4 GHz
  CHECK(chosen && r.s.choice.found && r.s.akm == kRsnAkmSae);
}

int main()
{
  uint8_t pmk[32];
  CHECK(saeRun("correct horse battery", "correct horse battery", false, false, pmk));
  CHECK(saeRun("correct horse battery", "correct horse battery", true, false, pmk));
  CHECK(saeRun("correct horse battery", "correct horse battery", false, true, pmk));
  CHECK(!saeRun("correct horse battery", "correct horse batterz", false, false, pmk));
  choices();
  hidden();
  if (gFail) { std::printf("wifi_sta_sae_host: %d failure(s)\n", gFail); return 1; }
  std::printf("wifi_sta_sae_host: the AKM per access point (SAE, PSK-SHA256, WPA2-PSK; PMF), our RSN element, SAE through the join "
              "machine (a token, hash to element after a refusal, a wrong password), WPA2's association request reference A's byte for byte, a hidden network probed for (5 GHz, then 2.4 GHz) and chosen\n");
  return 0;
}
