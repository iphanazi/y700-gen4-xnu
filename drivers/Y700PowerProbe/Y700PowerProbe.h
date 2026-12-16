// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task P1): the two halves of the power probe, called by Y700PowerProbe.cpp after its guards.
#ifndef Y700_POWER_PROBE_H
#define Y700_POWER_PROBE_H
#include <stdint.h>
// Y700PowerProbeRead.cpp: loads only, through read-only mappings. The answer is packed (Y700PowerProbeLogic.h, Reads).
uint64_t y700powerReads ();
// Y700PowerProbeSpmi.cpp: the charger PMIC through the SPMI observer, once and then every 5 s for `watch` seconds.
struct PmicResult { uint64_t key; uint32_t state, commands; };   // 16 bytes: returned in registers
PmicResult y700powerPmic (uint32_t watch);
#endif
