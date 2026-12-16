// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task G0): Y700GpuProbe, the read-only GPU probe for the Legion Y700 Gen4 (SM8750, Adreno 830) of docs/gpu-plan.md, section 6 (G0).
// Its own collection only (tools/gpuprobe/link.sh -> out/kc-gpuprobe.bin), never out/kc.bin or out/kc-graphics.bin.
//   y700-gpu-probe absent or 0   nothing: no mapping, no read (one log line)
//   y700-gpu-probe=1             the probe (Y700GpuProbeRead.cpp): GCC first, then only what is clocked; zero writes
// The hardware is touched only when /chosen/y700-gpu is there (tools/mkadt.py --gpu, tablet only) and names exactly the addresses of
// Y700GpuProbeHw.h, and the CPU is Qualcomm's (MIDR implementer 0x51); the emulator's tree never has the property and its CPU is not
// Qualcomm's. The guards are Y700Ufs's (drivers/Y700Ufs/Y700Ufs.cpp, task K4), as is the class shape: it attaches to the platform expert
// device so that it runs early, and keeps nothing.
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSData.h>
#include <pexpert/pexpert.h>
#include "Y700GpuProbeHw.h"
#include "Y700GpuProbe.h"

class Y700GpuProbe : public IOService {
  OSDeclareDefaultStructors (Y700GpuProbe)
public:
  bool start (IOService *provider) override;
};
OSDefineMetaClassAndStructors (Y700GpuProbe, IOService)

static bool readPlace (Y700GpuPlace *place)
{
  IORegistryEntry *chosen = IORegistryEntry::fromPath ("/chosen", gIODTPlane);
  if (!chosen) return false;
  OSData *data = OSDynamicCast (OSData, chosen->getProperty ("y700-gpu"));
  const bool ok = data && data->getLength () == sizeof (*place);
  if (ok) memcpy (place, data->getBytesNoCopy (), sizeof (*place));
  chosen->release ();
  return ok;
}

bool Y700GpuProbe::start (IOService *provider)
{
  using namespace y700gpu;
  // A string, exactly "1": PE_parse_boot_argn would cut a number to the width of its destination (4294967297 reads as 1) and takes a bare
  // "y700-gpu-probe" as 1. Anything longer than the buffer arrives cut short and so is not "1" either.
  char mode[8] = "";
  if (!PE_parse_boot_arg_str ("y700-gpu-probe", mode, sizeof (mode)) || !mode[0] || !strcmp (mode, "0")) {
    IOLog ("Y700Gpu: y700-gpu-probe not set, nothing touched\n");
    return false;
  }
  if (strcmp (mode, "1")) {
    IOLog ("Y700Gpu: y700-gpu-probe=%s is not 1 (probe); nothing touched\n", mode);
    return false;
  }
  Y700GpuPlace place;
  if (!readPlace (&place)) {
    IOLog ("Y700Gpu: no GPU hardware, probe skipped (no /chosen/y700-gpu in the device tree)\n");
    return false;
  }
  if (place.gcc != kGcc || place.gpucc != kGpuCc || place.smmu != kSmmu || place.gmu != kGmu || place.cxmisc != kCxMisc || place.drv2 != kDrv2 ||
      place.cmddb != kCmdDb || place.smem != kSmem || place.qfprom != kQfprom || place.flags) {
    IOLog ("Y700Gpu: no GPU hardware, probe skipped (/chosen/y700-gpu gcc=%llx gpucc=%llx smmu=%llx gmu=%llx is not this driver's SM8750 layout)\n",
           place.gcc, place.gpucc, place.smmu, place.gmu);
    return false;
  }
  // Independent of the device tree: the tablet's cores are Qualcomm's (MIDR implementer 0x51); the emulator's are not.
  uint64_t midr;
  __asm__ volatile ("mrs %0, midr_el1" : "=r" (midr));
  if (((midr >> 24) & 0xff) != 0x51) {
    IOLog ("Y700Gpu: no GPU hardware, probe skipped (CPU implementer %#llx is not Qualcomm, MIDR %#llx)\n", (midr >> 24) & 0xff, midr);
    return false;
  }
  IOLog ("Y700Gpu: y700-gpu-probe=1 on SM8750 (MIDR %#llx), /chosen/y700-gpu matches\n", midr);
  y700gpuProbe (&place);
  return false;            // nothing to keep: no service
}
