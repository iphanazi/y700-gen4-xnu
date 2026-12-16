// SPDX-License-Identifier: BSD-2-Clause-Patent
// tests/wifi_wf12_host.cpp (task WF12, ASan/UBSan, docs/status/wf12.md): what rc1 showed, against the patched headers.
//   1. the frames of an A-MSDU are delivered, each out of its own buffer; a frame over several buffers still is not;
//   2. protected management frames (Y700WifiMfp.h): rc1's unanswered block-ack request read once its CCMP header is out, the packet
//      numbers, ours sealed as Linux hands them to the firmware;
//   3. the join machine (WifiSta.h): status 30 waited out and the same request sent again, its limits, WPA2 as before; the teardown's
//      deauthentication protected once the pairwise key is in;
//   4. DHCP and ARP counted (Y700WifiDhcpSeen.h); 5. y700-wifi-phy=4: HT at 20 MHz on an access point that offers HE80.
#include <cstdio>
#include <cstring>
#include <vector>
#include "WifiBa.h"
#include "WifiDp.h"
#include "WifiSta.h"
#include "Y700WifiDhcpSeen.h"

using namespace pianowifi;
using Bytes = std::vector<uint8_t>;

static int gFail;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++gFail; } } while (0)

static const uint8_t kOwn[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55}, kAp[6] = {0x60, 0x01, 0x02, 0x03, 0x04, 0x05}, kAp2[6] = {0x60, 1, 2, 3, 4, 6};
static void put32(uint8_t *at, uint32_t v) { for (unsigned i = 0; i < 4; ++i) at[i] = uint8_t(v >> (8 * i)); }

// ---------------------------------------------------------------- 1. A-MSDU
static void amsdu()
{
  static Dp dp;
  alignas(128) static uint8_t buffer[kRxBufferBytes];
  Bytes frame(1514, 0x5a);
  std::memcpy(frame.data(), kOwn, 6), std::memcpy(frame.data() + 6, kAp, 6);
  frame[12] = 8, frame[13] = 0;
  std::vector<Bytes> got;
  auto deliver = [&](uint32_t, const uint8_t *f, uint32_t n) { got.emplace_back(f, f + n); };
  auto one = [&](bool first, bool last, bool continuation) {
    std::memset(buffer, 0, sizeof buffer);
    put32(buffer + kRxDescInfo14, kRxDescMsduDone);
    const uint32_t info5 = 2u << kRxDescL3PadShift | (first ? kRxDescFirstMsdu : 0) | (last ? kRxDescLastMsdu : 0);
    buffer[kRxDescInfo5] = uint8_t(info5), buffer[kRxDescInfo5 + 1] = uint8_t(info5 >> 8);
    put32(buffer + kRxDescInfo10, uint32_t(frame.size()));
    put32(buffer + kRxDescInfo11, kRxDecapEthernet << kRxDescDecapShift);
    std::memcpy(buffer + kRxDescBytes + 2, frame.data(), frame.size());
    return dpdetail::deliverBuffer(dp, buffer, first, last, continuation, deliver);
  };
  CHECK(one(true, true, false) && dp.st.y700Amsdu == 0);                                   // a frame alone in its MPDU, as before
  CHECK(one(true, false, false) && one(false, false, false) && one(false, true, false));   // the first, a middle one, the last
  CHECK(got.size() == 4 && got[1] == frame && got[2] == frame && got[3] == frame);
  CHECK(dp.st.y700Amsdu == 3 && dp.st.y700AmsduBytes == 3 * 1514 && dp.st.rxFrames == 4 && dp.st.rxMulti == 0);
  CHECK(!one(true, false, true) && !one(true, true, true) && dp.st.rxMulti == 2 && got.size() == 4);   // over several buffers: no
}

// ---------------------------------------------------------------- 2. protected management frames
static Bytes mgmt(uint8_t subtype, const Bytes &body, const uint8_t *to = kOwn, const uint8_t *from = kAp)
{
  Bytes f(24, 0);
  f[0] = subtype;
  std::memcpy(&f[4], to, 6), std::memcpy(&f[10], from, 6), std::memcpy(&f[16], from, 6);
  f.insert(f.end(), body.begin(), body.end());
  return f;
}
static uint32_t open(Bytes &f, uint64_t &pn)   // as y700MfpEvent: the frame then is its first `plain` bytes
{
  uint32_t plain = 0;
  const uint32_t how = y700MfpOpen(f.data(), uint32_t(f.size()), pn, plain);
  if (how == kY700MfpOpened) f.resize(plain);
  return how;
}
static Bytes sealed(Bytes f, uint64_t pn)   // as the firmware hands it up: decrypted, the CCMP header and the MIC still there
{
  const uint8_t h[8] = {uint8_t(pn), uint8_t(pn >> 8), 0, 0x20, uint8_t(pn >> 16), uint8_t(pn >> 24), uint8_t(pn >> 32), uint8_t(pn >> 40)};
  f[1] |= 0x40;
  f.insert(f.begin() + 24, h, h + 8);
  f.insert(f.end(), 8, 0xee);
  return f;
}
static const Bytes kAddba = {3, 0, 0x21, 0x03, 0x10, 0, 0, 0x10, 0};   // dialog 33, TID 0, window 64, immediate, A-MSDU, SSN 1

static void protectedFrames()
{
  BaRequest r;
  BaDelbaInfo d;
  Bytes f = sealed(mgmt(0xd0, kAddba), 0x0102030405ull);
  CHECK(baParse(f.data(), uint32_t(f.size()), kOwn, kAp, r, d) == kBaNone);   // rc1: read as no block-ack frame, so never answered
  // rc1's one "block-ack request": the old count looked at the byte where the packet number is: the third frame of a key
  Bytes third = sealed(mgmt(0xd0, kAddba), 3);
  CHECK(third[24] == kBaCategory && third[25] == kBaAddbaRequest);
  uint64_t pn = 0;
  CHECK(open(f, pn) == kY700MfpOpened && pn == 0x0102030405ull && !(f[1] & 0x40));
  CHECK(f == mgmt(0xd0, kAddba));   // exactly the frame, without the CCMP parts
  CHECK(baParse(f.data(), uint32_t(f.size()), kOwn, kAp, r, d) == kBaAddbaRequest && r.dialog == 33 && r.tid == 0 && r.window == 64 && r.amsdu &&
        r.immediate && r.ssn == 1);
  // an older or the same packet number is dropped, the frame untouched; a newer one taken
  for (uint64_t n : {0x0102030405ull, 1ull}) {
    Bytes again = sealed(mgmt(0xd0, kAddba), n), was = again;
    CHECK(open(again, pn) == kY700MfpReplay && again == was && pn == 0x0102030405ull);
  }
  Bytes del = sealed(mgmt(0xd0, {3, 2, 0, 0x08, 39, 0}), 0x0102030406ull);
  CHECK(open(del, pn) == kY700MfpOpened && baParse(del.data(), uint32_t(del.size()), kOwn, kAp, r, d) == kBaDelba &&
        d.initiator && d.reason == 39);
  // the reason of a protected deauthentication
  Bytes bye = sealed(mgmt(0xc0, {7, 0}), 0x0102030407ull);
  CHECK(open(bye, pn) == kY700MfpOpened);
  const Dot11Answer a = dot11Classify(bye.data(), uint32_t(bye.size()), kOwn, kAp);
  CHECK(a.kind == kDot11AnsDeauth && a.reason == 7 && a.toUs);
  // Codex WF12: without a whole CCMP header of the pairwise key and the MIC a protected frame is dropped, not read as it is
  Bytes off = mgmt(0xd0, kAddba), key1 = sealed(mgmt(0xd0, kAddba), 0x200000000ull), shortOne = sealed(mgmt(0xd0, {}), 0x200000000ull);
  off[1] |= 0x40, key1[27] = 0x60;
  for (Bytes *x : {&off, &key1, &shortOne}) {
    const Bytes was = *x;
    CHECK(open(*x, pn) == kY700MfpMalformed && *x == was);
  }
  Bytes tiny = sealed(mgmt(0xd0, {3, 0}), 0x200000000ull);   // a category and an action alone: the MIC is no dialog token
  CHECK(open(tiny, pn) == kY700MfpOpened && tiny.size() == 26 && baParse(tiny.data(), uint32_t(tiny.size()), kOwn, kAp, r, d) == kBaNone);
  // frames that are not ours to open stay as they are
  Bytes plain = mgmt(0xd0, kAddba), beacon = sealed(mgmt(0x80, kAddba), 9);
  const uint8_t all[6] = {255, 255, 255, 255, 255, 255};
  Bytes group = sealed(mgmt(0xc0, {7, 0}, all), 9);
  for (Bytes *x : {&plain, &beacon, &group}) {
    const Bytes was = *x;
    CHECK(open(*x, pn) == kY700MfpNot && *x == was);
  }
  for (uint32_t n = 0; n < 40; ++n) {   // cut short at any length: nothing outside it is read (ASan)
    Bytes cut = sealed(mgmt(0xd0, kAddba), 0x1000000000ull + n);
    cut.resize(n);
    uint64_t q = 0;
    CHECK(open(cut, q) != kY700MfpOpened);
  }
  // ours: the Protected bit, the header with the next number, the body, eight zero bytes for the MIC (Linux: GENERATE_IV_MGMT, skb_put)
  BaRequest q;
  q.dialog = 33, q.immediate = true, q.window = 64;
  BaAnswer ans = baDecide(q, kBaModeAccept, true);
  uint8_t out[kBaFrameSlot];
  const uint32_t n = baBuildResponse(out, sizeof out, kOwn, kAp, 5, q, ans);
  const Bytes before(out, out + n);
  uint64_t tx = 0x1ffff;
  const uint32_t m = y700MfpSeal(out, n, sizeof out, tx);
  CHECK(m == n + 16 && tx == 0x20000 && out[1] == 0x40);
  const uint8_t head[8] = {0, 0, 0, 0x20, 2, 0, 0, 0}, zero[8] = {};
  CHECK(!std::memcmp(out + 24, head, 8) && !std::memcmp(out + 32, before.data() + 24, n - 24) && !std::memcmp(out + m - 8, zero, 8));
  CHECK(!y700MfpSeal(out, m, sizeof out, tx) && tx == 0x20000);                          // not twice
  Bytes small = before;
  CHECK(!y700MfpSeal(small.data(), n, n + 15, tx) && small == before && tx == 0x20000);   // no room: nothing changed, no number used
  uint64_t back = 0;   // what we send opens as what came in does
  uint32_t plainLength = 0;
  CHECK(y700MfpOpen(out, m, back, plainLength) == kY700MfpOpened && back == 0x20000 && plainLength == n && !std::memcmp(out, before.data(), n));
}

// ---------------------------------------------------------------- 3. the join machine
static uint8_t gFrames[kAssocFrameBuffers][kAssocFrameBytes], gReoq[16 * 512 + 512];
struct Rig {
  ScanListWith<4> list;
  Sta s;
  std::vector<uint32_t> comebacks;   // waits reported
  int deauth = -1;
  uint64_t now = 1000;
};
static void reporter(void *ctx, uint32_t what, uint32_t a, uint32_t b)
{
  Rig &r = *static_cast<Rig *>(ctx);
  if (what == kStaRepY700 && a == kY700EvComeback) r.comebacks.push_back(b & 0xffff);
  if (what == kStaRepY700 && a == kY700EvDeauth) r.deauth = int(b);
}
static Bytes event(const Bytes &frame)   // the firmware's management frame event
{
  Bytes b(64 + 4 * 20 + frame.size() + 16, 0);
  WmiWriter w{b.data(), uint32_t(b.size()), 0, false};
  uint8_t *h = wmiStruct(w, kWmiTagMgmtRxHeader, 17);
  wmiPut(h, 0, 36), wmiPut(h, 1, 50), wmiPut(h, 4, uint32_t(frame.size())), wmiPut(h, 16, 5180);
  std::memcpy(wmiTlv(w, kWmiTagArrayByte, uint32_t(frame.size())), frame.data(), frame.size());
  b.resize(w.length);
  return b;
}
static void network(Rig &r, uint32_t at, const uint8_t *bssid, uint32_t freq, bool sae)
{
  ScanEntry &e = r.list.entries[at];
  e = ScanEntry{};
  std::memcpy(e.bssid, bssid, 6), std::memcpy(e.ssidRaw, "net", 3), std::memcpy(e.ssid, "net", 3);
  e.ssidLength = 3, e.freq = freq, e.channel = freq > 4900 ? 36 : 1, e.rssi = -40, e.capability = 0x11, e.rateCount = 1, e.rates[0] = 0x8c;
  const Bytes rsn = {48, 20, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, uint8_t(sae ? 8 : 2), uint8_t(sae ? 0x80 : 0), 0};
  std::memcpy(e.rsnElement, rsn.data(), rsn.size());
  e.rsnElementLength = uint8_t(rsn.size());
  wmiParseRsn(e.security, rsn.data() + 2, uint32_t(rsn.size() - 2));
  r.list.count = at + 1;
}
static uint32_t gSeed = 7;
static void rng(uint8_t *o, size_t n) { for (size_t i = 0; i < n; ++i) { gSeed = gSeed * 1664525u + 1013904223u; o[i] = uint8_t(gSeed >> 24); } }
// The machine at its association request, as after a done SAE (sae) or Open System (WPA2) authentication with the first access point.
static void atAssoc(Rig &r, bool sae)
{
  StaEnv env;
  env.ownMac = kOwn, env.scan = &r.list;
  for (unsigned i = 0; i < kAssocFrameBuffers; ++i) env.frame[i] = StaDma{gFrames[i], 0x10000000ull + i * 0x1000, kAssocFrameBytes};
  env.reoq = StaDma{gReoq, 0x20000000ull, sizeof gReoq};
  r.s.report = reporter, r.s.ctx = &r;
  StaOptions o;
  o.flags |= kStaFlagNextAp;
  staBegin(r.s, o, env, r.now);
  CHECK(staSetProfile(r.s, reinterpret_cast<const uint8_t *>("net"), 3, 1, nullptr));
  r.s.y700.allow = sae ? kY700ProfileSae : 0, r.s.y700.rng = rng, r.s.y700.pwLen = 9;
  std::memcpy(r.s.y700.pw, "password1", 9);
  uint32_t total = 0, radar = 0, hidden = 0;
  r.s.candCount = stadetail::chooseAll(r.s, r.s.cand, kStaCandidatesMax, total, radar, hidden);
  r.s.candAt = 0;
  CHECK(r.s.candCount == r.list.count && stadetail::takeCandidate(r.s));
  CHECK(!std::memcmp(r.s.bssid, kAp, 6) && r.s.y700.pmf == sae);
  r.s.peerCreated = r.s.vdevStartSent = r.s.vdevStarted = r.s.authAnswered = true;
  r.s.y700.joinAt = r.now;
  stadetail::enter(r.s, kStaAssoc, r.now, r.s.options.frameWaitMs * 2);
}
// Turns until the outbox holds a frame command or `ms` passed; returns the time it took, or ~0.
static uint64_t untilFrame(Rig &r, uint64_t ms, uint8_t subtype)
{
  for (uint64_t from = r.now; r.now <= from + ms; r.now += 5) {
    (void)staRun(r.s, r.now);
    if (!r.s.outLength) continue;
    uint32_t size = 0;
    const bool frame = wmiFind(r.s.out + kWmiCmdHeaderBytes, r.s.outLength - kWmiCmdHeaderBytes, kWmiTagMgmtTxSendCmd, &size) != nullptr;
    staSent(r.s, r.now);
    const unsigned which = subtype == kDot11Deauth ? kStaFrameDeauth : kStaFrameAssoc;
    if (frame && (gFrames[which][0] & 0xfc) == subtype) return r.now - from;
  }
  return ~0ull;
}
static Bytes assocAnswer(uint16_t status, int comebackTu)
{
  Bytes body = {0x11, 0, uint8_t(status), uint8_t(status >> 8), 1, 0xc0, 1, 1, 0x8c};
  if (comebackTu >= 0) {
    const Bytes tie = {56, 5, 3, uint8_t(comebackTu), uint8_t(comebackTu >> 8), 0, 0};
    body.insert(body.end(), tie.begin(), tie.end());
  }
  return event(mgmt(0x10, body));
}
static bool answer(Rig &r, uint16_t status, int tu = -1)
{
  const Bytes e = assocAnswer(status, tu);
  return staOnEvent(r.s, kWmiEvtMgmtRx, e.data(), uint32_t(e.size()), r.now);
}

static void comeback()
{
  {   // rc1's join 2: status 30 with a comeback time, then taken: the same access point, after that time, no new authentication
    Rig r;
    network(r, 0, kAp, 5180, true), network(r, 1, kAp2, 2412, true);
    atAssoc(r, true);
    CHECK(untilFrame(r, 100, 0) < 100);
    const Bytes first(gFrames[kStaFrameAssoc] + 24, gFrames[kStaFrameAssoc] + 100);
    CHECK(answer(r, 30, 1000));   // 1000 TU = 1024 ms
    CHECK(r.s.step == kStaAssoc && r.s.candAt == 0 && staAppleAssociateResult(r.s) == 0);   // still going on for ASSOCIATE's wait
    const uint64_t took = untilFrame(r, 5000, 0);
    CHECK(took >= 1024 + kY700ComebackSlackMs && took <= 1024 + kY700ComebackSlackMs + 10);
    CHECK(first == Bytes(gFrames[kStaFrameAssoc] + 24, gFrames[kStaFrameAssoc] + 100));   // the same request
    CHECK(answer(r, 0) && r.s.step == kStaPeerAssoc && r.s.aid == 1);
    CHECK(r.comebacks.size() == 1 && r.comebacks[0] == 1024 + kY700ComebackSlackMs);
  }
  {   // an access point that never lets us back: at most three waits and 3.5 s together, then the next candidate
    for (int tu : {10, 1000, 1500, 5000, -1}) {
      Rig r;
      network(r, 0, kAp, 5180, true), network(r, 1, kAp2, 2412, true);
      atAssoc(r, true);
      uint32_t sent = 0;
      const uint64_t from = r.now;
      while (r.s.step == kStaAssoc && untilFrame(r, 5000, 0) != ~0ull) {
        ++sent;
        CHECK(answer(r, 30, tu));
      }
      const uint64_t waited = r.now - from;
      const uint32_t want = tu == 10 ? 4 : tu == 1000 || tu == -1 ? 4 : tu == 1500 ? 3 : 1;
      CHECK(sent == want && waited <= kY700ComebackTotalMs + 200 && r.s.step == kStaTeardown && r.s.nextCandidate);
      CHECK(r.comebacks.back() == 0 && r.s.candResult[0] == kStaErrAssocRefused);
    }
  }
  {   // Codex WF12: a join that has already taken long (slow answers, scans) does not wait past its deadline
    Rig r;
    network(r, 0, kAp, 5180, true), network(r, 1, kAp2, 2412, true);
    atAssoc(r, true);
    r.s.y700.joinAt = r.now - 3600;
    CHECK(untilFrame(r, 100, 0) < 100 && answer(r, 30, 1000) && r.s.step == kStaTeardown && r.comebacks.back() == 0);
  }
  {   // WPA2 and the other refusals: as before, the next candidate at once
    Rig r;
    network(r, 0, kAp, 5180, false), network(r, 1, kAp2, 2412, false);
    atAssoc(r, false);
    CHECK(untilFrame(r, 100, 0) < 100 && answer(r, 30, 1000) && r.s.step == kStaTeardown && r.s.nextCandidate && r.comebacks.empty());
    Rig q;
    network(q, 0, kAp, 5180, true), network(q, 1, kAp2, 2412, true);
    atAssoc(q, true);
    CHECK(untilFrame(q, 100, 0) < 100 && answer(q, 17, 1000) && q.s.step == kStaTeardown && q.comebacks.empty());
  }
  CHECK(y700ComebackMs(nullptr, 0) == 0);
  const Bytes other = mgmt(0x10, {0x11, 0, 30, 0, 1, 0xc0, 56, 5, 1, 232, 3, 0, 0, 56, 5, 3, 1});   // another kind, then one cut short
  CHECK(y700ComebackMs(other.data(), uint32_t(other.size())) == 0);
}

static void teardown()
{
  for (int kind = 0; kind < 3; ++kind) {   // SAE with its key in the firmware; SAE before it; WPA2
    Rig r;
    network(r, 0, kAp, 5180, kind < 2);
    atAssoc(r, kind < 2);
    r.s.vdevUp = true;
    r.s.y700.keyed = kind == 0;
    stadetail::enter(r.s, kStaAssociated, r.now, 100000);
    staStop(r.s, r.now);
    CHECK(untilFrame(r, 500, kDot11Deauth) != ~0ull && r.s.deauthSent);
    const uint8_t *f = gFrames[kStaFrameDeauth];
    if (kind == 0) {
      const uint8_t h[8] = {1, 0, 0, 0x20, 0, 0, 0, 0};
      CHECK(f[1] == 0x40 && !std::memcmp(f + 24, h, 8) && f[32] == kDot11ReasonLeaving && f[33] == 0 && r.deauth == 1);
    } else {
      CHECK(f[1] == 0 && f[24] == kDot11ReasonLeaving && r.deauth == (kind == 1 ? 0 : -1));   // WPA2: not a word more in the log
    }
    CHECK(r.s.lastFrameCheck == kStaFrameCheckAll);
  }
}

// ---------------------------------------------------------------- 4. DHCP
static Bytes dhcp(uint8_t type, bool ours, const uint8_t *chaddr)
{
  Bytes f(14 + 20 + 8 + 240, 0);
  std::memcpy(&f[0], ours ? kAp : kOwn, 6);
  f[12] = 8, f[14] = 0x45, f[23] = 17;
  f[34 + 1] = ours ? 68 : 67, f[34 + 3] = ours ? 67 : 68;
  std::memcpy(&f[42 + 28], chaddr, 6);
  const uint8_t magic[4] = {99, 130, 83, 99};
  std::memcpy(&f[42 + 236], magic, 4);
  f.insert(f.end(), {0, 61, 2, 1, 1, 53, 1, type, 255, 0, 0});
  return f;
}
static void dhcpSeen()
{
  Y700DhcpSeen s;
  auto note = [&](bool sent, const Bytes &f, uint32_t ms) { y700DhcpNote(s, sent, f.data(), uint32_t(f.size()), kOwn, ms); };
  note(true, dhcp(1, true, kOwn), 400), note(true, dhcp(1, true, kOwn), 1400), note(false, dhcp(2, false, kOwn), 1500);
  note(true, dhcp(3, true, kOwn), 1510), note(false, dhcp(5, false, kOwn), 1600);
  CHECK(s.out[1] == 2 && s.in[2] == 1 && s.out[3] == 1 && s.in[5] == 1 && s.firstOutMs == 400 && s.ackMs == 1600 && s.uniIn == 2);
  note(false, dhcp(5, false, kAp2), 1700);   // another station's answer
  CHECK(s.in[5] == 1);
  Bytes arp(42, 0);
  std::memcpy(&arp[0], kOwn, 6);
  arp[12] = 8, arp[13] = 6, arp[21] = 2;
  note(false, arp, 1800);
  arp[21] = 1, note(true, arp, 1800);
  CHECK(s.arpIn == 1 && s.arpOut == 1);
  const Bytes whole = dhcp(2, false, kOwn);
  for (size_t n = 0; n <= whole.size(); ++n) note(false, Bytes(whole.begin(), whole.begin() + long(n)), 1);   // cut short anywhere (ASan)
}

// ---------------------------------------------------------------- 5. HT20
static void ht20()
{
  ScanEntry e;
  e.freq = 5180, e.channel = 36, e.wmm = e.ht = e.htCapSeen = e.htOpSeen = true;
  e.htCap[0] = 0xef, e.htCap[1] = 0x01, e.htCap[3] = e.htCap[4] = 0xff;   // rc1's access point: HT caps 0x1ef
  e.htOp[0] = 36, e.htOp[1] = 0x05;                                        // 40 MHz, the secondary above
  PhyChoice wide = phyChoose(e, kPhyHt, 2, true, 5180);
  CHECK(wide.kind == kPhyHt && wide.bw40 && wide.phyMode == kWmiModeHt40);
  y700Ht20Network(e);
  PhyChoice c = phyChoose(e, kPhyHt, 2, true, 5180);
  CHECK(c.kind == kPhyHt && !c.bw40 && c.phyMode == kWmiModeHt20 && !(c.peerFlags & kWmiPeerFlag40) && !(c.htCaps & kDot11HtCap40) && c.nss == 2);
  Rig r;
  network(r, 0, kAp, 5180, true);
  r.list.entries[0].wmm = r.list.entries[0].ht = r.list.entries[0].htCapSeen = r.list.entries[0].htOpSeen = true;
  std::memcpy(r.list.entries[0].htCap, "\xef\x01\x03\xff\xff", 5);
  r.list.entries[0].htOp[0] = 36, r.list.entries[0].htOp[1] = 5;
  atAssoc(r, true);
  r.s.options.phy = kPhyHt, r.s.options.y700Ht20 = true;
  CHECK(stadetail::postVdevStart(r.s) && r.s.phy.kind == kPhyHt && !r.s.phy.bw40);
  staSent(r.s, r.now);
  CHECK(stadetail::postAssoc(r.s));
  bool seen = false;
  const uint8_t *f = gFrames[kStaFrameAssoc];
  for (uint32_t at = 28; at + 2 < 300 && !(f[at] == 0 && at > 28); at += 2u + f[at + 1])
    if (f[at] == 45) { seen = true; CHECK(!(f[at + 2] & (kDot11HtCap40 | kDot11HtCapSgi40)) && (f[at + 2] & kDot11HtCapSgi20)); }
  CHECK(seen);
}

int main()
{
  amsdu();
  protectedFrames();
  comeback();
  teardown();
  dhcpSeen();
  ht20();
  if (gFail) { std::printf("wifi_wf12_host: %d failure(s)\n", gFail); return 1; }
  std::printf("wifi_wf12_host: an A-MSDU's frames delivered (a frame over several buffers not); protected management frames opened and sealed "
              "(rc1's block-ack request read, replays dropped); status 30 waited out (bounded, WPA2 as before); the deauthentication protected "
              "once keyed; DHCP and ARP counted; HT at 20 MHz\n");
  return 0;
}
