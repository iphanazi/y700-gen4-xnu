// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700-WF (WF12, docs/status/wf12.md): how far DHCP and ARP got on this association, counted from the Ethernet frames that pass the data
// path in both directions. rc1's 5 GHz association ended after 9.8 s and the log could not say whether an address had been asked for and
// never answered. Counts only: no address, no name, no option but the message type (53). Pure; the owner holds the counters.
#pragma once
#include <stdint.h>

namespace pianowifi {

struct Y700DhcpSeen {
  uint32_t out[9] = {}, in[9] = {};   // by DHCP message type: 1 discover, 2 offer, 3 request, 5 ack, 6 nak (0: no type found)
  uint32_t arpOut = 0, arpIn = 0;     // ARP requests we sent, ARP replies that came to us
  uint32_t uniIn = 0;                 // frames to our own address
  uint32_t firstOutMs = 0, ackMs = 0; // after the association: our first DHCP message, the first ack (0: none)
};

// `own`: our address; a DHCP answer counts only when it is for us (its client hardware address), others' broadcasts do not.
inline void y700DhcpNote(Y700DhcpSeen &s, bool sent, const uint8_t *f, uint32_t n, const uint8_t *own, uint32_t ms)
{
  if (!f || !own || n < 14) return;
  if (!sent && !(f[0] & 1)) ++s.uniIn;
  const uint32_t type = uint32_t(f[12]) << 8 | f[13];
  if (type == 0x0806 && n >= 22) {
    const uint32_t op = uint32_t(f[20]) << 8 | f[21];
    if (sent && op == 1) ++s.arpOut;
    if (!sent && op == 2 && !(f[0] & 1)) ++s.arpIn;
    return;
  }
  if (type != 0x0800 || n < 14 + 20 || (f[14] >> 4) != 4 || f[23] != 17 || ((f[20] & 0x1f) | f[21])) return;   // whole IPv4 UDP only
  const uint32_t udp = 14 + 4u * (f[14] & 0xfu);
  if (udp < 34 || udp + 8 + 240 > n) return;
  const uint32_t from = uint32_t(f[udp]) << 8 | f[udp + 1], to = uint32_t(f[udp + 2]) << 8 | f[udp + 3];
  if (!(sent ? from == 68 && to == 67 : from == 67 && to == 68)) return;
  const uint8_t *o = f + udp + 8 + 236;
  if (o[0] != 99 || o[1] != 130 || o[2] != 83 || o[3] != 99) return;
  for (unsigned i = 0; i < 6; ++i)
    if (f[udp + 8 + 28 + i] != own[i]) return;
  uint32_t kind = 0;
  for (uint32_t at = udp + 8 + 240; at < n && f[at] != 255;) {
    if (f[at] == 0) { ++at; continue; }
    if (at + 2 > n || at + 2 + f[at + 1] > n) break;
    if (f[at] == 53 && f[at + 1] == 1) { kind = f[at + 2] <= 8 ? f[at + 2] : 0; break; }
    at += 2u + f[at + 1];
  }
  ++(sent ? s.out : s.in)[kind];
  if (sent && !s.firstOutMs) s.firstOutMs = ms ? ms : 1;
  if (!sent && kind == 5 && !s.ackMs) s.ackMs = ms ? ms : 1;
}

}  // namespace pianowifi
