/* SPDX-License-Identifier: BSD-2-Clause-Patent */
// Y700-WF (WF6, docs/wifi-plan.md section 14): the shadow registers as Linux ath12k sets them up on this tablet and firmware (the L1
// kprobe capture of its working WPA2 join, 2026-12-14: 36 entries before the rings are made). The QMI WLAN configuration (TLV 0x17,
// shadow_reg_v3) lists the registers below in this order; entry i is then BAR0 + 0x8fc + 4 i, a register in the always-on part of
// the chip, and the host writes a ring's head (a ring it produces into) or tail (a ring it consumes) there instead of through the
// window. A ring's set-up still writes its head and tail directly (as Linux's hal_srng_{src,dst}_hw_init do); only the updates
// after it go through the shadow. Without this list (m1-m1e) the WBM idle link ring's head read 0 after we had written 0xfffe.
// Included by the patched WifiWlfw.h, WifiCe.h and WifiDp.h (PianoWifi.cpp's translation unit) and by the host tests.
#pragma once
#include <stdint.h>
namespace pianowifi {
constexpr uint32_t kY700ShadowBase = 0x8fc, kY700ShadowCount = 36;
constexpr uint32_t kY700Shadow[kY700ShadowCount] = {
  0xa3b04c, 0xa3b054, 0xa3b05c, 0xa3b064, 0xa3b06c, 0xa3b074, 0xa3b07c, 0xa3b084,   // 0-7: REO destination rings 0-7, tails
  0xa3b08c,                                                                         // 8: REO exception ring, tail
  0xa3b028,                                                                         // 9: REO reinjection ring, head
  0xa3b020,                                                                         // 10: REO command ring, head
  0xa3b0ac,                                                                         // 11: REO status ring, tail
  0xa46000, 0xa46008, 0xa46010, 0xa46018, 0xa46020,                                 // 12-16: TCL data rings 0-4, heads
  0xa46028,                                                                         // 17: TCL command ring, head
  0xa4604c,                                                                         // 18: TCL status ring, tail
  0xa370b8,                                                                         // 19: WBM idle link ring, head
  0xa37010,                                                                         // 20: SW2WBM release ring, head
  0xa370cc, 0xa370d4, 0xa370dc, 0xa370e4, 0xa370ec, 0xa370f4, 0xa370fc, 0xa37104,   // 21-28: WBM2SW release rings 0-7, tails
  0x1b80400,                                                                        // 29: copy engine 0 source ring, head
  0x1b83400, 0x1b8340c,                                                             // 30-31: CE 1 destination head, status tail
  0x1b85400, 0x1b8540c,                                                             // 32-33: CE 2 destination head, status tail
  0x1b86400,                                                                        // 34: CE 3 source ring, head
  0x1b88400,                                                                        // 35: CE 4 source ring, head
};
// The firmware accepted the configuration with the list (set at level 5's end, cleared at its start): updates go through it.
inline bool y700ShadowLive = false;
// Which shadow register stands for a register, or -1.
constexpr int y700ShadowIndex(uint32_t reg)
{
  for (uint32_t i = 0; i < kY700ShadowCount; ++i)
    if (kY700Shadow[i] == reg) return int(i);
  return -1;
}
constexpr uint32_t y700ShadowAt(int index) { return kY700ShadowBase + 4u * uint32_t(index); }
inline unsigned y700ShadowList(uint32_t *out, unsigned capacity)
{
  unsigned n = 0;
  for (; n < kY700ShadowCount && n < capacity; ++n) out[n] = kY700Shadow[n];
  return n;
}
static_assert(y700ShadowIndex(0xa370b8) == 19 && y700ShadowAt(19) == 0x948, "the idle link ring's head is Linux's shadow[19], 0x948");
static_assert(y700ShadowIndex(0xa46000) == 12 && y700ShadowAt(12) == 0x92c, "TCL data ring 0's head is Linux's shadow[12], 0x92c");
static_assert(y700ShadowAt(kY700ShadowCount - 1) == 0x988, "the last shadow register is 0x988");
}  // namespace pianowifi
