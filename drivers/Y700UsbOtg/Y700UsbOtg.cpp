// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task U5): Y700UsbOtg, 5 V for a plain USB-C OTG adapter on the long-edge port without the ADSP (docs/usb-otg-plan.md, route A). Its own
// collection only (tools/usbotg/link.sh -> out/kc-usbotg.bin), never out/kc.bin or out/kc-graphics.bin. It writes PMIC registers: the owner approves
// the list in docs/usb-otg-plan.md section 5 first.
//   y700-usbotg absent or 0   nothing: no mapping, no read (one log line)
//   y700-usbotg=1             look: registers read through the SPMI observer, no PMIC write
//   y700-usbotg=2             role: the Type-C port sink-only -> source-only for the window, then back; the booster is not touched
//   y700-usbotg=3             power: the same, and the PMIC's booster on while a device's Rd is there
//   y700-usbotg-at=S          when the session starts (10..600 s after the driver, default 70: after Y700UsbHostH2 has the controller)
//   y700-usbotg-limit=N       the booster's current limit code, 0..2, default 1 (1000 mA if PMIH0108 has the family's table)
//   y700-usbotg-for=S         the window (10..300 s, default 110)
// It runs only with the ADSP cold (P1's reads decide): a running ADSP owns these registers. The guards are Y700PowerProbe.cpp's.
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSData.h>
#include <pexpert/pexpert.h>
#include <kern/thread.h>
#include "Y700UsbOtg.h"
#include "Y700UsbOtgSession.h"
#include "../Y700PowerProbe/Y700PowerProbe.h"
#include "../Y700PowerProbe/Y700PowerProbeLogic.h"
#include <stdarg.h>

class Y700UsbOtg : public IOService {
  OSDeclareDefaultStructors (Y700UsbOtg)
public:
  bool start (IOService *provider) override;
};
OSDefineMetaClassAndStructors (Y700UsbOtg, IOService)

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

struct KernelHal {
  bool read (uint16_t p, uint8_t reg, unsigned n, uint64_t &v) { return otgSpmiRead (p, reg, n, &v); }
  bool write (const y700otg::Saved &s, uint16_t p, uint8_t reg, uint8_t v) { return otgSpmiWrite (s, p, reg, v); }
  void sleep (uint32_t n) { IOSleep (n); }
  bool giveUp () { return false; }
  uint64_t ms () { uint64_t ns = 0; absolutetime_to_nanoseconds (mach_absolute_time (), &ns); return ns / 1000000; }
  void log (const char *f, ...) __attribute__ ((format (printf, 2, 3)))
  {
    char line[400];
    va_list a;
    va_start (a, f);
    vsnprintf (line, sizeof (line), f, a);
    va_end (a);
    IOLog ("Y700UsbOtg: %s\n", line);
  }
};
uint32_t gLevelArg, gAt, gFor, gCode;

uint32_t seconds (const char *name, uint32_t standard, uint32_t least, uint32_t most)
{
  uint32_t v = 0;
  return PE_parse_boot_argn (name, &v, sizeof (v)) && v >= least && v <= most ? v : standard;
}

void sessionThread (void *, wait_result_t)
{
  using namespace y700otg;
  IOLog ("Y700UsbOtg: session armed: level %u (%s) in %u s for %u s\n", gLevelArg, gLevelArg == kLevelLook ? "look" : gLevelArg == kLevelRole ? "role" : "power", gAt, gFor);
  IOSleep (gAt * 1000);
  const y700power::Reads reads = y700power::unpackReads (y700powerReads ());
  const bool cold = reads.verdict == y700power::kCold && !reads.refused;
  Result r;
  bool ran = false;
  if (!cold) IOLog ("Y700UsbOtg: the ADSP is %s: it may own the port: nothing is written\n", y700power::adspName (reads.verdict));
  else if (!otgSpmiOpen (gLevelArg)) IOLog ("Y700UsbOtg: the PMIC's channels are not as expected: nothing is written\n");
  else {
    KernelHal hal;
    Session<KernelHal> s (hal, gLevelArg, uint8_t (gCode));
    r = s.run (gFor * 1000);
    ran = true;
  }
  const OtgCounts c = otgSpmiCounts ();
  IOLog ("Y700UsbOtg: session done: level=%u ran=%s fault=%s role=%s rd=%s partner=%s attaches=%u enables=%u powered=%u hold-ms=%u itself=%s off=%s\n", gLevelArg, ran ? "yes" : "no", !ran ? "not-run" : faultName (r.fault),
         !r.roleBack ? "STUCK" : r.reachedRole ? "source-and-back" : "unchanged", r.rd ? "yes" : "no", partnerName (r), r.attaches, r.enables, r.powered, r.holdMs, r.itself ? "yes" : "no", r.off ? "yes" : "NO");
  IOLog ("Y700UsbOtg: session end: config=%s writes=%u refused=%u failed=%u\n", r.cfgBack ? "as-found" : "CHANGED", c.writes, c.refused, c.failed);
  thread_terminate (current_thread ());
}
}

bool Y700UsbOtg::start (IOService *provider)
{
  // A string, exactly "1", "2" or "3": PE_parse_boot_argn would cut a number to the width of its destination and takes a bare "y700-usbotg" as 1
  // (Y700GpuProbe's rule). Anything longer than the buffer arrives cut short and so is neither.
  char mode[8] = "";
  if (!PE_parse_boot_arg_str ("y700-usbotg", mode, sizeof (mode)) || !mode[0] || !strcmp (mode, "0")) {
    IOLog ("Y700UsbOtg: y700-usbotg not set, nothing touched\n");
    return false;
  }
  if (strcmp (mode, "1") && strcmp (mode, "2") && strcmp (mode, "3")) {
    IOLog ("Y700UsbOtg: y700-usbotg=%s is not 1, 2 or 3; nothing touched\n", mode);
    return false;
  }
  uint64_t frq;
  __asm__ volatile ("mrs %0, cntfrq_el0" : "=r" (frq));
  const uint64_t base = mainBase ();
  if (hasVirtioGpu () || frq != kSm8750TimerHz || base < 0x800000000ULL) {
    IOLog ("Y700UsbOtg: no tablet hardware, session skipped (virtio-gpu %s, timer %llu Hz, y700-main-base %#llx: not the tablet)\n",
           hasVirtioGpu () ? "present" : "absent", frq, base);
    return false;
  }
  uint64_t midr;
  __asm__ volatile ("mrs %0, midr_el1" : "=r" (midr));
  if (((midr >> 24) & 0xff) != 0x51) {
    IOLog ("Y700UsbOtg: no tablet hardware, session skipped (CPU implementer %#llx is not Qualcomm, MIDR %#llx)\n", (midr >> 24) & 0xff, midr);
    return false;
  }
  IOLog ("Y700UsbOtg: y700-usbotg=%s on SM8750 (MIDR %#llx, timer %llu Hz, y700-main-base %#llx)\n", mode, midr, frq, base);
  gLevelArg = uint32_t (mode[0] - '0');
  gAt = seconds ("y700-usbotg-at", 70, 10, 600);
  gCode = seconds ("y700-usbotg-limit", y700otg::kDefaultCode, 0, y700otg::kMaxCode);
  gFor = seconds ("y700-usbotg-for", 110, 10, 300);
  if (!IOService::start (provider)) return false;
  thread_t thread = THREAD_NULL;
  if (kernel_thread_start (sessionThread, nullptr, &thread) != KERN_SUCCESS) {
    IOLog ("Y700UsbOtg: no thread; nothing touched\n");
    return false;
  }
  thread_deallocate (thread);
  return true;             // stays attached: the thread runs in this kext
}
