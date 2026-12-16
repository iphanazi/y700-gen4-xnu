// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task C1): the CPU temperature, read only. Loads TM_Sn_STATUS of the sensors in mask from a TSENS TM window that
// Y700CpuPerfIo.cpp mapped read-only, and decodes them (Y700CpuPerfHw.h tsensDecode, reference A 403128f:Sm8750Thermal.cpp poll()).
// compile.py checks this object: every store goes to its own stack, and it calls nothing.
#include "Y700CpuPerfHw.h"
#include "Y700CpuPerfIo.h"

TsensScan perfTsensScan (const volatile uint32_t *tm, uint32_t mask)
{
  TsensScan s = {-2048, 0, 0};
  if (!tm) return s;
  for (unsigned n = 0; n < 16; ++n) {
    if (!(mask & (1u << n))) continue;
    uint32_t reads[3] = {};
    unsigned count = 0;
    for (; count < 3; ++count) {
      reads[count] = tm[(y700perf::kTmStatus + 4 * n) / 4];
      if (reads[count] & y700perf::kValid) { ++count; break; }
    }
    int32_t deci;
    if (!y700perf::tsensDecode (reads, count, deci)) continue;
    ++s.valid;
    if (deci > s.hottestDeci) { s.hottestDeci = int16_t (deci); s.sensor = uint8_t (n); }
  }
  return s;
}
