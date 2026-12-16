// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task K4): Y700Ufs, a UFS driver for the Legion Y700 Gen4 (SM8750) that cannot write the flash. Its own collection only
// (tools/ufs/link.sh -> out/kc-ufs.bin), never one that boots Apple's RestoreRamDisk or BaseSystem.
//   y700-ufs absent or 0   nothing: no mapping, no read, no allocation (one log line)
//   y700-ufs=1             the read-only probe (Y700UfsProbe.cpp): GCC, controller and SMMU state as the firmware left it; zero writes
//   y700-ufs=2             the probe, then, only if it allows, LUN 0's partition table is read and logged (Y700UfsRead.cpp)
//   y700-ufs-publish=NAME  with y700-ufs=2 only: after the table, that LUN 0 partition as a read-only block device (Y700RoBlock.cpp)
//   y700-ufs-wake=1        with y700-ufs=2 only: if the device is in UFS-PowerDown/Sleep, one START STOP UNIT (POWER CONDITION ACTIVE) to LU 0xD0
// The hardware is touched only when /chosen/y700-ufs is there (tools/mkadt.py --ufs, tablet only) and names exactly the addresses of
// Y700UfsHw.h, and the CPU is Qualcomm's (MIDR implementer 0x51); the emulator's tree never has the property and its CPU is not Qualcomm's. Written for this port; the class shape follows K3's Y700Usb (task/k3), which also attaches to
// the platform expert device so that it runs early, before anything waits for a root disk.
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSData.h>
#include <pexpert/pexpert.h>
#include "Y700UfsHw.h"
#include "Y700UfsProbe.h"
#include "Y700UfsRead.h"
#include "Y700CpuClock.h"
#if Y700_UFS_STORE
#include "Y700UfsStore.h"
#endif

class Y700Ufs : public IOService {
  OSDeclareDefaultStructors (Y700Ufs)
public:
  bool start (IOService *provider) override;
};
OSDefineMetaClassAndStructors (Y700Ufs, IOService)

static bool readPlace (Y700UfsPlace *place)
{
  IORegistryEntry *chosen = IORegistryEntry::fromPath ("/chosen", gIODTPlane);
  if (!chosen) return false;
  OSData *data = OSDynamicCast (OSData, chosen->getProperty ("y700-ufs"));
  const bool ok = data && data->getLength () == sizeof (*place);
  if (ok) memcpy (place, data->getBytesNoCopy (), sizeof (*place));
  chosen->release ();
  return ok;
}

// W1, store builds: whenever this start ends without the read mode's transport, the store learns it at once (native_ufs_store_ready -1), so
// NativeRamBlock does not wait its 60 s for nothing. Not with y700-store-virtio=1: the emulator's transport comes from Y700StoreVirtio.
static bool noTransport (const char *why)
{
#if Y700_UFS_STORE
  uint32_t virtio = 0;
  if (!PE_parse_boot_argn ("y700-store-virtio", &virtio, sizeof (virtio)) || virtio != 1) y700storeGone (why);
#else
  (void) why;
#endif
  return false;
}

bool Y700Ufs::start (IOService *provider)
{
  y700CpuClockStart ();     // y700-cpu-mhz (Y700CpuClock.cpp): no device access; independent of y700-ufs
#if Y700_UFS_STORE
  y700storePublishTable (provider);  // W1 (W3: also the shutdown quiesce, below provider): NativeRamBlock's bridge finds the store calls (it waits for the transport through native_ufs_store_ready)
#endif
  uint32_t mode = 0;
  if (!PE_parse_boot_argn ("y700-ufs", &mode, sizeof (mode)) || mode == 0) {
    IOLog ("Y700Ufs: y700-ufs not set, nothing touched\n");
    return noTransport ("y700-ufs not set");
  }
  if (mode > 2) {
    IOLog ("Y700Ufs: y700-ufs=%u is not 1 (probe) or 2 (probe and partition table); nothing touched\n", mode);
    return noTransport ("y700-ufs is not 1 or 2");
  }
  Y700UfsPlace place;
  if (!readPlace (&place)) {
    IOLog ("Y700Ufs: no UFS hardware, probe skipped (no /chosen/y700-ufs in the device tree)\n");
    return noTransport ("no UFS hardware");
  }
  if (place.hc != Y700_UFS_HC_BASE || place.phy != Y700_UFS_PHY_BASE || place.gcc != Y700_UFS_GCC_BASE || place.tcsr != Y700_UFS_TCSR_BASE ||
      place.smmu != Y700_UFS_SMMU_BASE || place.sid != Y700_UFS_SID || place.spi != Y700_UFS_SPI || place.flags) {
    IOLog ("Y700Ufs: no UFS hardware, probe skipped (/chosen/y700-ufs hc=%llx gcc=%llx smmu=%llx sid=%llx is not this driver's SM8750 layout)\n",
           place.hc, place.gcc, place.smmu, place.sid);
    return noTransport ("no UFS hardware");
  }
  // Independent of the device tree: the tablet's cores are Qualcomm's (MIDR implementer 0x51); the emulator's are not.
  uint64_t midr;
  __asm__ volatile ("mrs %0, midr_el1" : "=r" (midr));
  if (((midr >> 24) & 0xff) != 0x51) {
    IOLog ("Y700Ufs: no UFS hardware, probe skipped (CPU implementer %#llx is not Qualcomm, MIDR %#llx)\n", (midr >> 24) & 0xff, midr);
    return noTransport ("no UFS hardware");
  }
  IOLog ("Y700Ufs: y700-ufs=%u on SM8750 (MIDR %#llx), /chosen/y700-ufs matches\n", mode, midr);
  const Y700UfsVerdict verdict = y700ufsProbe (&place);
  if (mode == 2) {
    uint32_t wake = 0;
    if (!PE_parse_boot_argn ("y700-ufs-wake", &wake, sizeof (wake)) || wake != 1) wake = 0;
    static char publish[40];
    // Always a string (PE_parse_boot_arg_str): PE_parse_boot_argn would turn a name that looks like a number, "65", into its value.
    if (!PE_parse_boot_arg_str ("y700-ufs-publish", publish, sizeof (publish))) publish[0] = 0;
    if ((verdict.bits & kVerdictReadable) == kVerdictReadable) {
      if (y700ufsReadTable (&place, wake == 1, publish, this)) return IOService::start (provider);   // the block device hangs below us
    } else {
      IOLog ("Y700Ufs: read done: refused by the probe: %s\n", verdict.stop ? verdict.stop : "?");
    }
  }
  return noTransport ("the read mode published nothing");            // nothing to keep: no service, no media
}
