// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700-WF (WF12, docs/status/wf12.md): protected management frames (802.11w) of a station whose pairwise key is in the firmware, and the
// association comeback time. Pure: no register, no allocation, no log; the owner (PianoWifi.cpp, WifiSta.h) gives the bytes.
//
// The frame as Linux's ath12k and mac80211 have it (IEEE 802.11-2020 12.5.3 for CCMP): the firmware encrypts and decrypts a robust
// management frame with the peer's pairwise key, but the 8-byte CCMP header is the host's in both directions.
//   out: the Protected bit, a CCMP header after the MAC header (packet number, key 0), and 8 bytes of room for the MIC at the end
//        (ath12k_install_key: GENERATE_IV_MGMT for CCMP; ath12k_mac_mgmt_tx_wmi: skb_put of the MIC length);
//   in:  the body decrypted, the Protected bit set, the CCMP header still between the MAC header and the body, the MIC after it
//        (ath12k_mgmt_rx_event strips nothing from a robust frame: mac80211 checks the packet number and takes both off).
// rc1 (2026-12-15) had neither: under SAE every block-ack request was read eight bytes off and never answered, and the teardown's
// deauthentication went out in the clear, so the access point ignored it.
#pragma once
#include <stdint.h>

namespace pianowifi {

constexpr uint32_t kY700MfpHeader = 8, kY700MfpMic = 8, kY700MfpAt = 24;   // the CCMP header, the MIC, the MAC header before them
constexpr uint8_t kY700FcProtected = 0x40;                                 // frame control, second byte

// A robust management frame's subtype: disassociation 0xa0, deauthentication 0xc0, action 0xd0 (which actions are robust is the
// sender's: only the protected ones come here).
constexpr bool y700MfpSubtype(uint8_t fc0) { return (fc0 & 0xfcu) == 0xa0 || (fc0 & 0xfcu) == 0xc0 || (fc0 & 0xfcu) == 0xd0; }

enum Y700MfpRx : uint32_t {
  kY700MfpNot = 0,      // not a protected robust frame to one station: untouched
  kY700MfpOpened,       // the CCMP header taken out, the Protected bit cleared: its first `plain` bytes are the frame unprotected
  kY700MfpMalformed,    // no whole CCMP header of the pairwise key, or no room for the MIC: to be dropped, untouched
  kY700MfpReplay,       // its packet number is not above the last one: to be dropped
};

// A received management frame, in place; `plain` is its length without the CCMP header and the MIC. `lastPn` is the owner's, 0 at a new
// pairwise key.
inline uint32_t y700MfpOpen(uint8_t *f, uint32_t length, uint64_t &lastPn, uint32_t &plain)
{
  if (!f || length < kY700MfpAt + 2 || !y700MfpSubtype(f[0]) || !(f[1] & kY700FcProtected) || (f[4] & 1)) return kY700MfpNot;
  const uint8_t *h = f + kY700MfpAt;
  // the CCMP header: PN0 PN1 reserved(0) ExtIV|key(0 for the pairwise key) PN2..PN5
  if (length < kY700MfpAt + kY700MfpHeader + 2 + kY700MfpMic || h[2] != 0 || h[3] != 0x20) return kY700MfpMalformed;
  const uint64_t pn = uint64_t(h[0]) | uint64_t(h[1]) << 8 | uint64_t(h[4]) << 16 | uint64_t(h[5]) << 24 | uint64_t(h[6]) << 32 |
                      uint64_t(h[7]) << 40;
  if (pn <= lastPn) return kY700MfpReplay;
  lastPn = pn;
  plain = length - kY700MfpHeader - kY700MfpMic;
  for (uint32_t i = kY700MfpAt; i < plain; ++i) f[i] = f[i + kY700MfpHeader];
  f[1] = uint8_t(f[1] & ~kY700FcProtected);
  return kY700MfpOpened;
}

// A frame of ours made protected, in place: `pn` is the owner's counter (0 at a new pairwise key), taken up by one. Returns the length
// with the header and the MIC's room, 0 when the frame does not fit or is none of the three subtypes (then nothing was changed).
inline uint32_t y700MfpSeal(uint8_t *f, uint32_t length, uint32_t capacity, uint64_t &pn)
{
  const uint32_t whole = length + kY700MfpHeader + kY700MfpMic;
  if (!f || length < kY700MfpAt + 2 || whole > capacity || !y700MfpSubtype(f[0]) || (f[1] & kY700FcProtected) || (f[4] & 1)) return 0;
  for (uint32_t i = length; i-- > kY700MfpAt;) f[i + kY700MfpHeader] = f[i];
  ++pn;
  uint8_t *h = f + kY700MfpAt;
  h[0] = uint8_t(pn), h[1] = uint8_t(pn >> 8), h[2] = 0, h[3] = 0x20;
  for (unsigned i = 0; i < 4; ++i) h[4 + i] = uint8_t(pn >> (16 + 8 * i));
  for (uint32_t i = whole - kY700MfpMic; i < whole; ++i) f[i] = 0;
  f[1] = uint8_t(f[1] | kY700FcProtected);
  return whole;
}

// An association answer with status 30 (refused temporarily, 802.11w): the access point still holds our last association and asks it
// whether it is alive (SA Query); the Timeout Interval element (56, type 3) says when to come back. Linux waits that long and sends the
// same association request again, up to three times (mac80211 ieee80211_rx_mgmt_assoc_resp). The time in ms, 0 when the frame says none.
constexpr uint16_t kY700StatusComeback = 30;
constexpr uint32_t kY700ComebackTries = 3;        // answers with status 30 waited out per join
constexpr uint32_t kY700ComebackTotalMs = 3500;   // and all waits of a join together
constexpr uint32_t kY700ComebackEndMs = 4500;     // no wait ends later than this after the join began, whatever else took time: rc1's second
                                                  // candidate took 2.8 s to its open port, and ASSOCIATE waits 8 s (PianoWifi80211.h)
constexpr uint32_t kY700ComebackGuessMs = 1000;   // the access point named no time
constexpr uint32_t kY700ComebackSlackMs = 30;     // its clock and ours
inline uint32_t y700ComebackMs(const uint8_t *f, uint32_t length)
{
  for (uint32_t at = kY700MfpAt + 6; f && at + 2 <= length && at + 2 + f[at + 1] <= length; at += 2u + f[at + 1]) {
    if (f[at] != 56 || f[at + 1] != 5 || f[at + 2] != 3) continue;
    const uint32_t tu = uint32_t(f[at + 3]) | uint32_t(f[at + 4]) << 8 | uint32_t(f[at + 5]) << 16 | uint32_t(f[at + 6]) << 24;
    return tu > 60000 ? 60000u * 1024 / 1000 : tu * 1024 / 1000;
  }
  return 0;
}

// The wait before the next association request, 0 when the join should go on to its next candidate instead: the tries or the time of the
// join are used up, or the access point asks for more than is left. `sinceMs`: how long the join has run.
inline uint32_t y700ComebackWait(uint32_t askedMs, uint32_t triesDone, uint32_t waitedMs, uint64_t sinceMs)
{
  const uint32_t ms = (askedMs ? askedMs : kY700ComebackGuessMs) + kY700ComebackSlackMs;
  return triesDone >= kY700ComebackTries || waitedMs + ms > kY700ComebackTotalMs || sinceMs + ms > kY700ComebackEndMs ? 0 : ms;
}

}  // namespace pianowifi
