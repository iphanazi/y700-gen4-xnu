// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task C1): the facts Y700CpuPerf is built for, and its pure decisions (level choice, TSENS decode, thermal guard), host-tested by
// tests/scmi_test.cpp. No kernel headers.
//
// Addresses: the tablet's live device tree (inputs/y700-live.dtb, checked again at packaging by tools/cpuperf/livecheck.py, which writes
// /chosen/y700-cpuperf; the driver compares it with these):
//   /firmware/scmi (arm,scmi): shmem <&scp-sram-section@0 &scp-sram-section@200>, mboxes <&cpucp 0 &cpucp 2> ("tx", "rx")
//   /soc@0/sram@17b4e000 (mmio-sram, ranges 0 -> 0x17b4e000 + 0x400): scp-sram-section@0 (arm,scmi-shmem) reg <0 0x200>   -> tx channel
//   /soc@0/mailbox@16430000 (qcom,sm8750-cpucp-mbox): reg <0x16430000 0x8000> (rx), <0x17830000 0x8000> (tx)
//     tx channel 0's doorbell: tx + 0x100 + 8 * 0 + 4 = 0x17830104 (UniXNU-native@2438556:docs/drivers/thermal.md section 2;
//     reference A 403128f:drivers/soc/thermal/ErhaiThermalBoard.h kMboxTx/kDoorbell; Sm8750Thermal.cpp rings it with the value 1)
//   /firmware/scmi/protocol@13: the perf domains; /cpus/cpu@0..500 power-domains "perf" = <&protocol@13 0>, cpu@10000/10100 = <.. 1>
//   /soc@0/thermal-sensor@c228000 (qcom,sm8750-tsens, 15 sensors): cpu-0-*-* zones = sensors 1-12, cpuss-0-* = 13, 14 (cluster 0)
//   /soc@0/thermal-sensor@c229000 (qcom,sm8750-tsens, 7 sensors):  cpu-1-*-* zones = sensors 1-4,  cpuss-1-* = 5, 6   (cluster 1)
// The same numbers as reference A's erhai (OnePlus Pad 2 Pro) and UniXNU-native's piano (Xiaomi Pad 8 Pro), both SM8750.
#ifndef Y700_CPU_PERF_HW_H
#define Y700_CPU_PERF_HW_H
#include <stdint.h>

namespace y700perf {

constexpr uint64_t kShmemTx = 0x17b4e000;       // 0x200 bytes: the tx channel; the rx channel (+0x200) is never mapped
constexpr uint64_t kMboxTx = 0x17830000;        // one 4 KiB page of the 0x8000 is mapped; one register of it is written
constexpr uint32_t kDoorbell = 0x104;           // tx channel 0's doorbell (APSS_CPUCP_TX_MBOX_CMD(0) + 4)
constexpr uint32_t kDoorbellValue = 1;          // any value rings it (Linux qcom-cpucp-mbox writes the message; references write 1)
constexpr uint64_t kTsens[2] = {0xc228000, 0xc229000};   // TM windows, 0x1000 each, mapped read-only
constexpr uint32_t kTsensMask[2] = {0x7ffe, 0x7e};        // sensors 1-14 (cluster 0), 1-6 (cluster 1)

// /chosen/y700-cpuperf: tools/cpuperf/livecheck.py writes it, tablet only.
struct Place { uint64_t shmem, doorbell, tsens0, tsens1, masks, flags; };
constexpr uint64_t kMasks = uint64_t(kTsensMask[1]) << 32 | kTsensMask[0];

// The owner-approved ceilings of this build (docs/cpu-dvfs.md section 3): the boost never asks for more, whatever the arguments or the
// firmware's table say. Both are below each cluster's sustained level (3532.8 / 4089.6 MHz on SM8750 as K90 and piano reported).
constexpr uint32_t kCeilingKhz[2] = {3000000, 3500000};

// Thermal guard (port of UniXNU-native@2438556:package/PianoThermal boost back-off, 88/90 C there; earlier here because this polls every
// 100 ms instead of 10 ms): the hottest CPU sensor of both clusters at or above kStepDeci steps every boosted domain one level down per poll,
// never up again in this boot; at kEndDeci the boost is over at once (every domain back to the level ABL left); no valid reading for
// kBlindPolls polls ends it too. The boost starts only below kStartDeci. y700-cpu-perf-hot=C may lower kEndDeci (step = end - 5 C).
constexpr int32_t kEndDeci = 900, kStepBelowEnd = 50, kStartBelowEnd = 100, kMinEndDeci = 600;
// Step back up (2026-12-14, after desk7v: one start-up spike left the desktop at the boot level for good): one level per kUpHoldMs while
// both clusters read and every CPU sensor stays below end - kUpBelowEnd (75 C), counted from the last level change; never above the boost
// level. The end temperature (90 C), blindness and the time limit still end the boost for the rest of the boot.
constexpr int32_t kUpBelowEnd = 150;
constexpr uint64_t kUpHoldMs = 2000;
constexpr unsigned kPollMs = 100, kBlindPolls = 10;

// ------------------------------------------------------------------------------------------------------------- TSENS (read only)
// TM_Sn_STATUS = TM + 0xa0 + 4n: LAST_TEMP [11:0] signed deci-degrees C, VALID bit 21 (reference A 403128f:Sm8750Thermal.cpp poll(),
// after Linux tsens_read_temp): up to three reads while VALID is clear. Stricter than both: only a VALID reading counts (Linux's fallback,
// two equal reads without VALID, would take a dead sensor's zeros for 0 C); a sensor without one is skipped this poll.
constexpr uint32_t kTmStatus = 0xa0, kValid = 1u << 21;
inline bool tsensDecode(const uint32_t reads[3], unsigned count, int32_t &deci)
{
  uint32_t raw = 0;
  bool got = false;
  for (unsigned r = 0; r < count && r < 3 && !got; ++r)
    if (reads[r] & kValid) { raw = reads[r]; got = true; }
  if (!got) return false;
  int32_t t = int32_t(raw & 0xfff);
  if (t & 0x800) t -= 4096;
  if (t < -400 || t > 1500) return false;        // implausible: a stale or dead sensor (-40..150 C)
  deci = t;
  return true;
}

// ------------------------------------------------------------------------------------------------------------- the guard
// both: both clusters gave a VALID reading this poll; any: at least one did, and hottestDeci is the hottest of those. The end temperature
// first (any reading counts), then blindness (kBlindPolls polls in a row without both), then the time limit (whether or not the poll
// could read), then the step (any reading counts).
enum class Act : uint8_t { none, step, endHot, endBlind, endTime };
struct Guard {
  int32_t endDeci = kEndDeci;
  unsigned blind = 0;
  Act update(bool both, bool any, int32_t hottestDeci, bool timeUp)
  {
    if (any && hottestDeci >= endDeci) return Act::endHot;
    if (!both) { if (++blind >= kBlindPolls) return Act::endBlind; }
    else blind = 0;
    if (timeUp) return Act::endTime;
    if (any && hottestDeci >= endDeci - kStepBelowEnd) return Act::step;
    return Act::none;
  }
  bool mayStart(int32_t hottestDeci) const { return hottestDeci < endDeci - kStartBelowEnd; }
  // Call every poll while boosting; true when one level up is due. lastChangeMs: the last level change (up or down) of any domain.
  bool calm = false;
  uint64_t calmSinceMs = 0;
  bool raiseDue(bool both, int32_t hottestDeci, uint64_t ms, uint64_t lastChangeMs)
  {
    if (!both || hottestDeci >= endDeci - kUpBelowEnd) { calm = false; return false; }
    if (!calm) { calm = true; calmSinceMs = ms; }
    const uint64_t from = calmSinceMs > lastChangeMs ? calmSinceMs : lastChangeMs;
    return ms >= from + kUpHoldMs;
  }
};

// The boost level of a domain: the fastest level at or under min(asked, ceiling, sustained). -1 when there is none above the boot level
// (then that domain is left alone).
struct LevelInfo { uint32_t khz; };
inline int boostIndex(const LevelInfo *levels, unsigned count, unsigned sustained, int bootIndex, uint32_t askedKhz, uint32_t ceilingKhz)
{
  const uint32_t cap = askedKhz < ceilingKhz ? askedKhz : ceilingKhz;
  int found = -1;
  for (unsigned i = 0; i < count && i <= sustained; ++i)
    if (levels[i].khz <= cap) found = int(i);
  return found > bootIndex ? found : -1;
}

}  // namespace y700perf

#endif
