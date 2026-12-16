// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task C1): Y700CpuPerf's only contact with the hardware (Y700CpuPerfIo.cpp maps and stores; Y700CpuPerfTsens.cpp only loads).
#ifndef Y700_CPU_PERF_IO_H
#define Y700_CPU_PERF_IO_H
#include <stdint.h>

// The windows. TSENS read-only; the SCMI tx channel and one page of the CPUCP tx mailbox read-write. False when a mapping failed.
bool perfMapTsens ();
bool perfMapChannel ();
const volatile uint32_t *perfTsensBase (unsigned cluster);   // nullptr when not mapped

// The tx channel and the doorbell, for y700scmi::Io. perfShmWrite stores only at the channel's own header offsets and the first two payload
// words (anything else is refused, counted and never stored); perfRing stores kDoorbellValue at kMboxTx + kDoorbell and nowhere else.
uint32_t perfShmRead (void *, uint32_t offset);
void perfShmWrite (void *, uint32_t offset, uint32_t value);
void perfRing (void *);
uint32_t perfShmRefusals ();

// One TSENS controller: the hottest valid sensor of mask (Y700CpuPerfTsens.cpp). Returned in registers: no store but to its own stack.
struct TsensScan { int16_t hottestDeci; uint8_t sensor, valid; };
TsensScan perfTsensScan (const volatile uint32_t *tm, uint32_t mask);
#endif
