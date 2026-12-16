// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task C1): the windows of Y700CpuPerf and its only two device stores (compile.py counts them). The mapping follows reference A
// 403128f:drivers/soc/thermal/Sm8750Thermal.cpp Region::open (IODeviceMemory::withRange, kIOMapAnywhere | kIOMapInhibitCache) and
// UniXNU-native@2438556:package/PianoThermal/PianoThermal.cpp ring() (barrier, store 1 at the doorbell, barrier).
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOMemoryDescriptor.h>
#include "Y700CpuPerfHw.h"
#include "Y700CpuPerfIo.h"
#include "Y700Scmi.h"

namespace {
struct Window { IOMemoryMap *map; volatile uint32_t *va; uint32_t bytes; };
Window gTsens[2], gShm, gMbox;
uint32_t gRefusals;

bool open (Window &w, uint64_t pa, uint32_t bytes, IOOptionBits extra)
{
  if (w.map) return true;
  IODeviceMemory *mem = IODeviceMemory::withRange (pa, bytes);
  IOMemoryMap *map = mem ? mem->map (kIOMapAnywhere | kIOMapInhibitCache | extra) : nullptr;
  if (mem) mem->release ();
  if (!map) return false;
  w = {map, reinterpret_cast<volatile uint32_t *> (map->getVirtualAddress ()), bytes};
  return true;
}
}   // namespace

bool perfMapTsens ()
{
  bool ok = true;
  for (unsigned c = 0; c < 2; ++c) ok = open (gTsens[c], y700perf::kTsens[c], 0x1000, kIOMapReadOnly) && ok;
  return ok;
}

bool perfMapChannel ()
{
  return open (gShm, y700perf::kShmemTx, y700scmi::kShmemBytes, 0) && open (gMbox, y700perf::kMboxTx, 0x1000, 0);
}

const volatile uint32_t *perfTsensBase (unsigned cluster) { return cluster < 2 ? gTsens[cluster].va : nullptr; }

uint32_t perfShmRead (void *, uint32_t offset)
{
  return gShm.va && offset % 4 == 0 && offset + 4 <= gShm.bytes ? gShm.va[offset / 4] : 0;
}

// The channel's own words only: status, flags, length, header, and payload words 0 and 1 (no message of the gate's list has more).
static bool channelWord (uint32_t offset)
{
  using namespace y700scmi;
  return offset == kChanStatus || offset == kChanFlags || offset == kLength || offset == kHeader ||
         offset == kPayload || offset == kPayload + 4 * (kMaxInWords - 1);
}

void perfShmWrite (void *, uint32_t offset, uint32_t value)
{
  if (!gShm.va || !channelWord (offset) || offset + 4 > gShm.bytes) { ++gRefusals; return; }
  gShm.va[offset / 4] = value;                                  // device store 1 of 2: the SCMI tx channel
  __builtin_arm_dsb (0xf);
}

void perfRing (void *)
{
  if (!gMbox.va) { ++gRefusals; return; }
  __builtin_arm_dsb (0xf);
  gMbox.va[y700perf::kDoorbell / 4] = y700perf::kDoorbellValue;  // device store 2 of 2: the CPUCP tx channel 0 doorbell
  __builtin_arm_dsb (0xf);
}

uint32_t perfShmRefusals () { return gRefusals; }
