// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task U3, stage H1): Y700UsbHost, the read-only USB host probe for the Legion Y700 Gen4 (SM8750) of docs/usb-host-plan.md, section 5
// (H1). Its own collection only (tools/usbhost/link.sh -> out/kc-usbhostprobe.bin), never out/kc.bin or out/kc-graphics.bin.
//   y700-usbhost-probe absent or 0   nothing: no mapping, no read (one log line)
//   y700-usbhost-probe=1             the probe (Y700UsbHostRead.cpp): GCC first, then only what is clocked; zero writes
// Later stages (H2 host switch, H3 Apple's stack) are not in this driver; nothing here can switch the role.
// The hardware is touched only on the tablet, decided by three independent tests, each of which the emulator fails:
//   - Y700Usb's platform guard (drivers/Y700Usb/Y700Usb.cpp isY700Hardware, task K3, used on every tablet run since 12-12): no
//     /arm-io/virtio-gpu, the generic timer at 19.2 MHz, and /chosen/y700-main-base (tools/mkadt.py) at or above 0x8_0000_0000;
//   - the CPU is Qualcomm's (MIDR implementer 0x51), as Y700Ufs and Y700GpuProbe require.
// Unlike Y700GpuProbe there is no /chosen/y700-usbhost from tools/mkadt.py: every address this probe maps is one Y700Usb already maps on the
// tablet (GCC, TCSR, DWC3, QSCRATCH, TLMM, the apps SMMU) or the QMP PHY's, all checked against y700-live.dtb (docs/usb-host-plan.md section 2).
// The class shape is Y700GpuProbe's: it attaches to the platform expert device so that it runs early, and keeps nothing.
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSData.h>
#include <pexpert/pexpert.h>
#include "Y700UsbHost.h"

class Y700UsbHost : public IOService {
  OSDeclareDefaultStructors (Y700UsbHost)
public:
  bool start (IOService *provider) override;
};
OSDefineMetaClassAndStructors (Y700UsbHost, IOService)

namespace {
constexpr uint64_t kSm8750TimerHz = 19200000ULL;

uint64_t mainBase ()
{
  uint64_t base = 0;
  if (IORegistryEntry *chosen = IORegistryEntry::fromPath ("/chosen", gIODTPlane)) {
    if (OSData *d = OSDynamicCast (OSData, chosen->getProperty ("y700-main-base")))
      if (d->getLength () == sizeof (base)) memcpy (&base, d->getBytesNoCopy (), sizeof (base));
    chosen->release ();
  }
  return base;
}

bool hasVirtioGpu ()
{
  IORegistryEntry *vgpu = IORegistryEntry::fromPath ("/arm-io/virtio-gpu", gIODTPlane);
  if (!vgpu) return false;
  vgpu->release ();
  return true;
}
}

bool Y700UsbHost::start (IOService *provider)
{
  // A string, exactly "1": PE_parse_boot_argn would cut a number to the width of its destination and takes a bare "y700-usbhost-probe" as 1
  // (Y700GpuProbe's rule). Anything longer than the buffer arrives cut short and so is not "1" either.
  char mode[8] = "";
  if (!PE_parse_boot_arg_str ("y700-usbhost-probe", mode, sizeof (mode)) || !mode[0] || !strcmp (mode, "0")) {
    IOLog ("Y700UsbHost: y700-usbhost-probe not set, nothing touched\n");
    return false;
  }
  if (strcmp (mode, "1")) {
    IOLog ("Y700UsbHost: y700-usbhost-probe=%s is not 1 (probe); nothing touched\n", mode);
    return false;
  }
  uint64_t frq;
  __asm__ volatile ("mrs %0, cntfrq_el0" : "=r" (frq));
  const uint64_t base = mainBase ();
  if (hasVirtioGpu () || frq != kSm8750TimerHz || base < 0x800000000ULL) {
    IOLog ("Y700UsbHost: no USB hardware, probe skipped (virtio-gpu %s, timer %llu Hz, y700-main-base %#llx: not the tablet)\n",
           hasVirtioGpu () ? "present" : "absent", frq, base);
    return false;
  }
  uint64_t midr;
  __asm__ volatile ("mrs %0, midr_el1" : "=r" (midr));
  if (((midr >> 24) & 0xff) != 0x51) {
    IOLog ("Y700UsbHost: no USB hardware, probe skipped (CPU implementer %#llx is not Qualcomm, MIDR %#llx)\n", (midr >> 24) & 0xff, midr);
    return false;
  }
  IOLog ("Y700UsbHost: y700-usbhost-probe=1 on SM8750 (MIDR %#llx, timer %llu Hz, y700-main-base %#llx)\n", midr, frq, base);
  y700usbhostProbe ();
  return false;            // nothing to keep: no service
}
