// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task K4): the probe's interface (Y700UfsProbe.cpp). The verdict is 16 bytes, returned in registers, so the probe stores nothing outside
// its own stack.
#ifndef Y700_UFS_PROBE_H
#define Y700_UFS_PROBE_H
#include <stdint.h>
#include "Y700UfsHw.h"

enum : uint32_t {
  kVerdictPowered = 1, kVerdictClocks = 2, kVerdictHcRead = 4, kVerdictHcEnabled = 8, kVerdictTakeover = 16, kVerdictSmmuIdentity = 32,
  // All of these: the read mode (y700-ufs=2) may take the request list over without an SMMU, PMIC or clock write.
  kVerdictReadable = kVerdictPowered | kVerdictClocks | kVerdictHcRead | kVerdictHcEnabled | kVerdictTakeover | kVerdictSmmuIdentity,
};
struct Y700UfsVerdict {
  uint32_t bits, reserved;
  const char *stop;      // why the read mode may not run (a static string), nullptr when it may
};
static_assert (sizeof (Y700UfsVerdict) == 16, "returned in x0/x1");

Y700UfsVerdict y700ufsProbe (const Y700UfsPlace *place);
#endif
