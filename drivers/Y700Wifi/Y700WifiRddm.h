// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700WifiRddm.h (task WF5, docs/wifi-plan.md section 13): the crash dump's segments, 12 of 512 KiB in place of reference A's 9.
//
// Why. desk-wifi-join-m1c's dumps (build host tablet-logs, 2026-12-14) name files up to +0x5237c4 (the PHYA, PHYB and AUX M3 regions
// and their *_DBG_DUMP files at +0x47d7c4..+0x5237c4); reference A's 9 segments (WifiHw.h kRddmBytes, 0x420000) held +0x47d7c4.
//
// How, without moving anything else (Codex WF5 round 1): the DMA arena is a bump allocator, and reference A plans the dump at level
// 4, before the copy engine, the data path's rings and their buffers. Three more segments planned the same way would push every later
// allocation 1.5 MiB up, and with it every ring address a register is told. So reference A's 9 segments and its vector table are
// planned exactly as before (rddmPlan over 0x420000: the same addresses), and the 3 more segments are the arena's top 1.5 MiB, which
// the arena then no longer gives (its `bytes` ends below them). Everything after is where it was; the BHIe registers are written as
// before but for the table's length (144 -> 192 bytes). Host memory only: the segments are zeroed and the table filled, as rddmPlan does.
#pragma once
#include <stdint.h>
#include "WifiRddm.h"

namespace pianowifi {

constexpr uint32_t kY700DumpSegments = 12;   // 12 x 512 KiB: the m1c layout ends at +0x5237c4
constexpr uint32_t kY700RddmBaseBytes = 0x420000, kY700RddmBaseSegments = 9;   // reference A's (WifiHw.h kRddmBytes), planned as it does
static_assert(kY700RddmBaseSegments == (kY700RddmBaseBytes + kRddmSegBytes - 1) / kRddmSegBytes, "reference A's 9 segments");
static_assert(kY700DumpSegments <= kRddmMaxSegments && kY700DumpSegments * 16 <= kRddmTableBytes, "the vector table holds them");
static_assert(uint64_t(kY700DumpSegments) * kRddmSegBytes >= 0x5237c4u, "the m1c dump layout fits");
constexpr uint32_t kY700RddmTopBytes = (kY700DumpSegments - kY700RddmBaseSegments) * kRddmSegBytes;

// `fullBytes`: the arena's size as the window was made (a pass's reset rewinds `used` only, so the caller keeps it). On success the
// arena ends kY700RddmTopBytes lower and `r` has 12 segments; false: the arena's use and counts as before the call and its size the
// whole window's (Codex WF5 round 2: a failed plan must not eat into reference A's fallback), `r` empty, so the caller can plan
// reference A's dump alone.
inline bool y700RddmPlan(Rddm &r, Arena &arena, uint32_t fullBytes)
{
  using namespace rddmdetail;
  const Arena before = arena;
  auto fail = [&]() {
    arena = before;
    arena.bytes = fullBytes;
    renew(r);
    return false;
  };
  if (!arena.va || fullBytes < kY700RddmTopBytes || (arena.bus + fullBytes) % kRddmSegBytes || arena.used > fullBytes - kY700RddmTopBytes)
    return fail();
  arena.bytes = fullBytes - kY700RddmTopBytes;
  if (!rddmPlan(r, arena, kY700RddmBaseBytes) || r.segments != kY700RddmBaseSegments) return fail();
  for (uint32_t i = 0; i < kY700DumpSegments - kY700RddmBaseSegments; ++i) {
    const uint32_t at = arena.bytes + i * kRddmSegBytes;
    uint8_t *p = arena.va + at;
    for (uint32_t k = 0; k < kRddmSegBytes; k += 8) *reinterpret_cast<uint64_t *>(p + k) = 0;   // as arenaAlloc: zeroed
    r.seg[kY700RddmBaseSegments + i] = p;
    r.segBus[kY700RddmBaseSegments + i] = arena.bus + at;
    put64(r.table + 16 * (kY700RddmBaseSegments + i), arena.bus + at);
    put64(r.table + 16 * (kY700RddmBaseSegments + i) + 8, kRddmSegBytes);
  }
  r.segments = kY700DumpSegments;
  r.tableBytes = kY700DumpSegments * 16;
  return true;
}

}  // namespace pianowifi
