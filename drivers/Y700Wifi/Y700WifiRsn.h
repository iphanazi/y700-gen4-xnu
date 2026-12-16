// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700-WF (WF11, docs/status/wf11.md): what level 7's join machine (reference A's WifiSta.h, patched by core.patch) carries for a WPA3
// join: the profile's AKM permission (piano_wifi_profile.reserved, set by the Apple80211 front end from airportd's ASSOCIATE), its
// credential, and per candidate the AKM chosen, our RSN element and the SAE exchange. WifiSta.h includes this header before its Sta and
// Y700WifiRsnSta.h (the hooks' bodies) after it. A profile without the permission bits (reserved 0: every WPA2 join, the profile file)
// takes none of this: WifiSta.h's own WPA2-PSK path, byte for byte.
#pragma once
#include <stdint.h>
#include "Y700WifiMfp.h"
#include "Y700WifiSae.h"

namespace pianowifi {

// piano_wifi_profile.reserved (WifiProfile.h: "nothing else of the profile is looked at"): the AKMs airportd's ASSOCIATE allows beyond
// WPA2-PSK. The front end (drivers/Y700WifiNet net.patch, WifiApple80211.h) writes the same two values.
constexpr uint8_t kY700ProfileAkm6 = 1u << 0;   // PSK-SHA256 (airportd's SHA256_PSK 0x400, or WPA3_SAE 0x1000)
constexpr uint8_t kY700ProfileSae = 1u << 1;    // SAE (WPA3_SAE 0x1000 / FT_SAE 0x2000)
constexpr uint8_t kY700ProfileAkmMask = kY700ProfileAkm6 | kY700ProfileSae;

// What the hooks report through Sta::report (PianoWifi.cpp's staReport prints them): a = the event, b = its detail.
constexpr uint32_t kStaRepY700 = 0x7100;
enum Y700StaEvent : uint32_t {
  kY700EvAkm = 1,          // b: the AKM chosen | pmf << 8 | mfpr << 9 | groupMgmt << 16
  kY700EvSaeCommit,        // b: 0 hunting and pecking, 1 hash to element | token bytes << 8   (our commit sent)
  kY700EvSaePeerCommit,    // b: the problem (Y700WifiSae.h kY700Sae*), 0 accepted
  kY700EvSaeConfirm,       // b: our send-confirm (our confirm sent)
  kY700EvSaeDone,          // b: 1 the access point's confirm verified, 0 it did not (a wrong password)
  kY700EvSaeStatus,        // b: an authentication answer's status | transaction << 16 (a refusal, a token request)
  kY700EvSaeH2e,           // b: the status that made us try hash to element
  kY700EvSaePwe,           // b: 1 the password element derived, 0 it could not be (no password)
  kY700EvComeback,         // b: the wait before the association request goes out again, ms (0: none is left) | the time asked for << 16 (WF12)
  kY700EvDeauth,           // b: 1 the teardown's deauthentication is protected, 0 it is not (no pairwise key, or no PMF) (WF12)
};

struct Y700StaRsn {
  // the profile's part (profileToSta; kept across staBegin)
  uint8_t allow = 0;
  uint8_t pw[64] = {};
  uint8_t pwLen = 0;
  Y700Rng rng = nullptr;
  // the candidate's part (securityFits)
  bool own = false, pmf = false, mfpr = false, sae = false, h2e = false, h2eTried = false;
  uint8_t ownRsn[32] = {}, ownRsnLen = 0, ownRsnxe[4] = {}, ownRsnxeLen = 0;
  uint32_t saeStep = 0;     // 0 nothing sent, 1 our commit out, 2 our confirm out, 3 done
  Y700Sae sae_;
  bool pmkReady = false;
  uint8_t pmk[32] = {};
  // WF12: the association comeback (status 30), over the whole join; the protected management frames' packet numbers
  uint32_t comebacks = 0, comebackMs = 0;
  uint64_t joinAt = 0;                 // when the join took its profile
  bool keyed = false;                  // the candidate's pairwise key is in the firmware (PianoWifi.cpp): with pmf, ours are protected
  uint64_t mgmtTxPn = 0, mgmtRxPn = 0;
};

// WF12: y700-wifi-phy=4 (Y700WifiLevel.h): HT at 20 MHz, whatever the network offers.
constexpr uint32_t kY700PhyHt20 = 4;
struct ScanEntry;
inline void y700Ht20Network(ScanEntry &net);
inline void y700Ht20Request(uint8_t *frame, uint32_t length);

struct Sta;
inline void y700StaCandidate(Sta &s);
inline bool y700SecurityFits(Sta &s);
inline bool y700PostSae(Sta &s);
inline uint32_t y700AssocRsn(Sta &s, uint8_t *frame, uint32_t capacity, uint32_t length);
inline bool y700SaeRx(Sta &s, const uint8_t *frame, uint32_t length, uint64_t nowMs);
inline bool y700Comeback(Sta &s, const uint8_t *frame, uint32_t length, uint16_t status, uint64_t nowMs);
inline uint32_t y700Protect(Sta &s, uint8_t *frame, uint32_t length, uint32_t capacity);

}  // namespace pianowifi
