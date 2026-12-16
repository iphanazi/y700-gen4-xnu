// SPDX-License-Identifier: BSD-2-Clause-Patent
// tests/wifi_assoc_host.cpp (task WF11): the Apple80211 ASSOCIATE parser of the patched WifiApple80211.h (drivers/Y700WifiNet net.patch)
// on 656-byte records as Darwin 27's Apple80211Associate2 lays them out: m2j's WPA2 join (cipher 6 PMK) and the same join with card
// capability 75 (passphrase + the PMK at 0x1dc) give the same profile byte for byte; m2j's refused WPA3 request (h0c 0x400, cipher 6) is
// a PSK-SHA256 profile; WPA3_SAE / FT_SAE keep the passphrase and set the SAE bit; unknown or inconsistent ones stay refused; the card
// capabilities carry bits 52 and 75 besides reference A's.
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include "WifiApple80211.h"

using namespace pianowifi::a80211;
static int gFail;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++gFail; } } while (0)

static int cin(void *, uint64_t from, void *to, uint32_t n) { std::memcpy(to, reinterpret_cast<const void *>(from), n); return 0; }
static int cout(void *, const void *from, uint64_t to, uint32_t n) { std::memcpy(reinterpret_cast<void *>(to), from, n); return 0; }

static void put32(uint8_t *r, uint32_t at, uint32_t v) { for (int i = 0; i < 4; ++i) r[at + i] = uint8_t(v >> (8 * i)); }
static const uint8_t kPmk[32] = {0x9a, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 0xff};

struct Rec {
  uint8_t b[656] = {};
};
static Rec record(uint32_t upper, uint32_t cipher, const void *key, uint32_t keyLen, bool fallback)
{
  Rec r;
  put32(r.b, 0, 1);
  put32(r.b, 4, 2);
  put32(r.b, 8, 1);
  put32(r.b, 0x0c, upper);
  put32(r.b, 0x10, 4);
  std::memcpy(r.b + 0x14, "tnet", 4);
  put32(r.b, 0x40, keyLen);
  put32(r.b, 0x44, cipher);
  if (keyLen) std::memcpy(r.b + 0x4c, key, keyLen);
  if (fallback) put32(r.b, 0x1d8, 32), std::memcpy(r.b + 0x1dc, kPmk, 32);
  return r;
}
static Answer parse(Rec &r, uint32_t length = 656)
{
  Req rq = {};
  rq.type = kAssociate;
  rq.length = length;
  rq.data = reinterpret_cast<uint64_t>(r.b);
  UserIo io = {nullptr, cin, cout};
  Answer a;
  (void)detail::parseAssociate(rq, io, a);
  return a;
}

int main()
{
  // m2j's WPA2 join: cipher 6 (the PMK), h0c 8
  Rec m2j = record(0x8, 6, kPmk, 32, false);
  Answer a = parse(m2j);
  CHECK(a.associationProfile && a.associationProfileData.psk_len == 64 && a.associationProfileData.reserved == 0 &&
        a.associationProfileData.security == PianoWifiSecWpa2Psk);
  const piano_wifi_profile wpa2 = a.associationProfileData;
  // the same join with card capability 75: the passphrase (cipher 10) and the PMK beside it: the profile is m2j's byte for byte
  Rec cap75 = record(0x8, 10, "password1", 9, true);
  a = parse(cap75);
  CHECK(a.associationProfile && std::memcmp(&a.associationProfileData, &wpa2, sizeof wpa2) == 0);
  // the passphrase alone (no PMK beside it): the passphrase, as a profile file has it
  Rec pass = record(0x8, 10, "password1", 9, false);
  a = parse(pass);
  CHECK(a.associationProfile && a.associationProfileData.psk_len == 9 && !std::memcmp(a.associationProfileData.psk, "password1", 9) &&
        a.associationProfileData.reserved == 0);
  // m2j's refused WPA3 request: SHA256_PSK (0x400), cipher 6: now a profile with the PSK-SHA256 bit, the PMK as 64 hex digits
  Rec sha = record(0x400, 6, kPmk, 32, false);
  a = parse(sha);
  CHECK(a.associationProfile && a.associationProblem == kAssociateProblemNone && a.associationProfileData.reserved == 1 &&
        a.associationProfileData.psk_len == 64 && std::memcmp(a.associationProfileData.psk, wpa2.psk, 64) == 0);
  Rec sha10 = record(0x400, 10, "password1", 9, true);   // with capability 75: the PMK beside the passphrase
  a = parse(sha10);
  CHECK(a.associationProfile && a.associationProfileData.reserved == 1 && a.associationProfileData.psk_len == 64);
  // WPA3_SAE (0x1000) and FT_SAE (0x2000): the passphrase itself (SAE needs it), both bits
  for (uint32_t up : {0x1000u, 0x2000u}) {
    Rec sae = record(up, 10, "correct horse", 13, true);
    a = parse(sae);
    CHECK(a.associationProfile && a.associationProfileData.reserved == 3 && a.associationProfileData.psk_len == 13 &&
          !std::memcmp(a.associationProfileData.psk, "correct horse", 13));
  }
  Rec saePmk = record(0x1000, 6, kPmk, 32, false);   // a PMK only: kept (PSK-SHA256 or WPA2 can use it; SAE cannot)
  a = parse(saePmk);
  CHECK(a.associationProfile && a.associationProfileData.reserved == 3 && a.associationProfileData.psk_len == 64);
  // still refused: SHA256_8021X (0x800), two bits at once, an open request with an upper type, a short passphrase
  for (uint32_t up : {0x800u, 0x1400u, 0x4000u}) {
    Rec bad = record(up, 10, "password1", 9, true);
    a = parse(bad);
    CHECK(!a.associationProfile && a.associationProblem == kAssociateProblemAuth);
  }
  Rec open = record(0x1000, 0, nullptr, 0, false);
  a = parse(open);
  CHECK(!a.associationProfile && a.associationProblem == kAssociateProblemAuth);
  Rec shortPw = record(0x1000, 10, "short", 5, true);
  a = parse(shortPw);
  CHECK(!a.associationProfile && a.associationProblem == kAssociateProblemCipher);
  Rec open0 = record(0, 0, nullptr, 0, false);
  a = parse(open0);
  CHECK(a.associationProfile && a.associationProfileData.security == PianoWifiSecOpen && a.associationProfileData.reserved == 0);
  // the card capabilities: reference A's bits and 52, 75
  uint8_t caps[kCapBytes] = {};
  for (uint8_t b : kCapBits) caps[b / 8] |= uint8_t(1u << (b % 8));
  CHECK((caps[6] & 0x10) && (caps[9] & 0x08) && (caps[0] & 0x02) && (caps[1] & 0x60) && sizeof kCapBits == 12);
  if (gFail) { std::printf("wifi_assoc_host: %d failure(s)\n", gFail); return 1; }
  std::printf("wifi_assoc_host: WPA2 (m2j's PMK and capability 75's passphrase + PMK: the same profile), SHA256_PSK, WPA3_SAE, FT_SAE, the "
              "refusals, capability bits 52 and 75\n");
  return 0;
}
