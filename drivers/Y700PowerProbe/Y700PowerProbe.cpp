// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task P1): Y700PowerProbe, the read-only power and USB-C probe for the Legion Y700 Gen4 (SM8750) of docs/power-plan.md, section 5. Its own
// collection only (tools/powerprobe/link.sh -> out/kc-powerprobe.bin), never out/kc.bin or out/kc-graphics.bin.
//   y700-power-probe absent or 0   nothing: no mapping, no read (one log line)
//   y700-power-probe=1             loads only (Y700PowerProbeRead.cpp): pins, AOSS, RSC, cmd-db, SMEM (SMP2P, GLINK, crash reason); no store at all
//   y700-power-probe=2             the same, then the charger PMIC through the SPMI observer (Y700PowerProbeSpmi.cpp): no PMIC write, but each read
//                                  is asked for with one command word in the observer channel
//   y700-power-watch=S             with =2: look again every 5 s for S seconds (0..600, default 0) and print what changed, so that a charger can
//                                  be plugged in while it runs (`fastboot boot` always starts with the computer's cable in the long edge)
// The ADSP is not started and nothing is asked of it or of TrustZone. The guards are Y700UsbHost.cpp's (task U3): only the tablet passes.
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSData.h>
#include <pexpert/pexpert.h>
#include <kern/thread.h>
#include "Y700PowerProbe.h"
#include "Y700PowerProbeLogic.h"

class Y700PowerProbe : public IOService {
  OSDeclareDefaultStructors (Y700PowerProbe)
public:
  bool start (IOService *provider) override;
};
OSDefineMetaClassAndStructors (Y700PowerProbe, IOService)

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

// The whole probe, on its own thread: the watch takes minutes and start() must not.
void probeThread (void *argument, wait_result_t)
{
  using namespace y700power;
  const uint32_t mode = uint32_t (uintptr_t (argument)) & 0xff, watch = uint32_t (uintptr_t (argument)) >> 8;
  IOLog ("Y700PowerProbe: probe start (mode %u, watch %u s; read-only: no register writes%s)\n", mode, watch, mode == 2 ? " but the SPMI observer's read commands" : "");
  const Reads r = unpackReads (y700powerReads ());
  PmicResult p = { 0, kPmicOff, 0 };
  if (mode == 2) p = y700powerPmic (watch);
  const Key k = unpackKey (p.key);
  const bool seen = p.state == kPmicOk || p.state == kPmicLayout;
  IOLog ("Y700PowerProbe: probe done: adsp=%s items=%#x cmddb=%s refused=%u pmic=%s role=%s cc=%s vbus=%s portmode=%s charger=%s commands=%u\n", adspName (r.verdict), r.items,
         r.cmddb ? "ok" : "bad", r.refused, pmicName (p.state), seen ? roleName (k.misc) : "unread", seen ? ccName (k.misc) : "unread",
         !seen ? "unread" : (k.misc & 0x20) ? "yes" : "no", seen ? modeName (k.mode) : "unread", !seen ? "unread" : k.charge == 3 ? "charging" : k.charge == 7 ? "disabled" : "other", p.commands);
  thread_terminate (current_thread ());
}
}

bool Y700PowerProbe::start (IOService *provider)
{
  // A string, exactly "1" or "2": PE_parse_boot_argn would cut a number to the width of its destination and takes a bare "y700-power-probe" as 1
  // (Y700GpuProbe's rule). Anything longer than the buffer arrives cut short and so is neither.
  char mode[8] = "";
  if (!PE_parse_boot_arg_str ("y700-power-probe", mode, sizeof (mode)) || !mode[0] || !strcmp (mode, "0")) {
    IOLog ("Y700PowerProbe: y700-power-probe not set, nothing touched\n");
    return false;
  }
  if (strcmp (mode, "1") && strcmp (mode, "2")) {
    IOLog ("Y700PowerProbe: y700-power-probe=%s is not 1 or 2; nothing touched\n", mode);
    return false;
  }
  uint64_t frq;
  __asm__ volatile ("mrs %0, cntfrq_el0" : "=r" (frq));
  const uint64_t base = mainBase ();
  if (hasVirtioGpu () || frq != kSm8750TimerHz || base < 0x800000000ULL) {
    IOLog ("Y700PowerProbe: no tablet hardware, probe skipped (virtio-gpu %s, timer %llu Hz, y700-main-base %#llx: not the tablet)\n",
           hasVirtioGpu () ? "present" : "absent", frq, base);
    return false;
  }
  uint64_t midr;
  __asm__ volatile ("mrs %0, midr_el1" : "=r" (midr));
  if (((midr >> 24) & 0xff) != 0x51) {
    IOLog ("Y700PowerProbe: no tablet hardware, probe skipped (CPU implementer %#llx is not Qualcomm, MIDR %#llx)\n", (midr >> 24) & 0xff, midr);
    return false;
  }
  IOLog ("Y700PowerProbe: y700-power-probe=%s on SM8750 (MIDR %#llx, timer %llu Hz, y700-main-base %#llx)\n", mode, midr, frq, base);
  uint32_t watch = 0;
  if (!PE_parse_boot_argn ("y700-power-watch", &watch, sizeof (watch)) || watch > 600) watch = 0;
  if (!IOService::start (provider)) return false;
  thread_t thread = THREAD_NULL;
  if (kernel_thread_start (probeThread, reinterpret_cast<void *> (uintptr_t (uint32_t (mode[0] - '0') | watch << 8)), &thread) != KERN_SUCCESS) {
    IOLog ("Y700PowerProbe: no thread; nothing touched\n");
    return false;
  }
  thread_deallocate (thread);
  return true;             // stays attached: the thread runs in this kext
}
