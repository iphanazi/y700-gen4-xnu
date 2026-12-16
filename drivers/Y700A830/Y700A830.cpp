// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task G2): Y700A830, the Adreno 830 bring-up for the Legion Y700 Gen4 (docs/gpu-g2.md). Its own collection only
// (tools/gpu/link.sh -> out/kc-gpu.bin), never out/kc.bin, out/kc-graphics.bin or out/kc-gpuprobe.bin.
//   y700-gpu-stage absent or 0   nothing: no mapping, no read, no write (one log line)
//   y700-gpu-stage=N, N 2..6     the core's stages up to N (Y700A830Board.cpp lastOf): 2 power and clocks (S0, S1), 3 INIT_REGS, SMMU,
//                                bandwidth votes, GMU memory (S2-S4), 4 GMU (S5), 5 CP and ZAP (S6, S7), 6 fence and self-test (S8)
//   y700-gpu-stage=9             G7/G8, the desktop: every stage, S0..S10: S9 publishes the GPU service and the Metal accelerator
//                                (AGXAccelerator, Y700A830Board.cpp), S10 runs the service thread (retires finished jobs, polls faults)
//                                with the DCVS governor off (one fixed level). Recovery stays off (P3). This service then stays
//                                registered and answers NativeGopDisplay's "native-adreno-display-hold" and "native-adreno-fences"
//                                (the display's GPU fence rule).
// The hardware is touched only when /chosen/y700-gpu is there (tools/mkadt.py --gpu, tablet only) and names exactly the windows of
// drivers/Y700GpuProbe/Y700GpuProbeHw.h, and the CPU is Qualcomm's: the emulator has neither. Both checks and the class shape are
// Y700GpuProbe's (task G0). The start thread is tb322fc-unixnu-macos@8341b1c package/Tb322fcA830/Tb322fcA830Start.cpp's a830StartThread,
// without its delay argument. The accelerator is reference A's personality (Y700A830.json, Y700A830Board.cpp).
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSData.h>
#include <pexpert/pexpert.h>
#include <kern/thread.h>
#include "Y700GpuProbeHw.h"
#include "Y700A830.h"

class Y700A830 : public IOService {
  OSDeclareDefaultStructors (Y700A830)
public:
  bool start (IOService *provider) override;
  IOReturn callPlatformFunction (const OSSymbol *functionName, bool waitForFunction, void *param1, void *param2, void *param3,
                                 void *param4) override;
};
OSDefineMetaClassAndStructors (Y700A830, IOService)

// The display's fence rule without a link dependency (reference A board/PianoA830.cpp:2077-2082, 2342-2345): NativeGopDisplay finds
// this registered service by class and asks callPlatformFunction("native-adreno-fences", false, uint32_t *submitted, uint32_t *retired);
// native_adreno_fences answers kIOReturnSuccess with both, kIOReturnNotReady before S9. Lock-free, any thread context. Nothing else.
extern "C" bool native_adreno_fences (uint32_t *submitted, uint32_t *retired);
// desk7h (R1, docs/gpu-g1.md section 8): NativeGopDisplay asks "native-adreno-display-hold" first and falls back to the fence snapshot
// only when that is refused. The Metal frontend takes a display-hold ticket for each WindowServer commit, so the hold sees a frame still
// queued in the frontend, which the global fence snapshot does not. Reference A's answer (onepluspad-2pro-macos@403128f
// board/PianoA830.cpp:2329-2340); the tracker is the core's (NativeAdrenoPublish.cpp native_adreno_display_hold_*). Types only by pointer.
struct DisplayHoldSnapshot;
struct DisplayHoldWaitResult;
extern "C" bool native_adreno_display_hold_snapshot (DisplayHoldSnapshot *out);
extern "C" IOReturn native_adreno_display_hold_wait (uint64_t watermark, uint32_t timeoutMs, DisplayHoldWaitResult *out);
IOReturn Y700A830::callPlatformFunction (const OSSymbol *functionName, bool waitForFunction, void *param1, void *param2, void *param3,
                                         void *param4)
{
  if (functionName && functionName->isEqualTo ("native-adreno-display-hold")) {   // param1: 0 snapshot (param2), 1 wait (param2-4)
    const uintptr_t op = reinterpret_cast<uintptr_t> (param1);
    if (op == 0) {
      auto *snap = static_cast<DisplayHoldSnapshot *> (param2);
      if (!snap) return kIOReturnBadArgument;
      return native_adreno_display_hold_snapshot (snap) ? kIOReturnSuccess : kIOReturnNotReady;
    }
    if (op == 1)
      return native_adreno_display_hold_wait (uint64_t (uintptr_t (param2)), uint32_t (uintptr_t (param3)), static_cast<DisplayHoldWaitResult *> (param4));
    return kIOReturnBadArgument;
  }
  if (functionName && functionName->isEqualTo ("native-adreno-fences")) {
    if (!param1 || !param2) return kIOReturnBadArgument;
    return native_adreno_fences (static_cast<uint32_t *> (param1), static_cast<uint32_t *> (param2)) ? kIOReturnSuccess : kIOReturnNotReady;
  }
  return IOService::callPlatformFunction (functionName, waitForFunction, param1, param2, param3, param4);
}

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

static void startThread (void *arg, wait_result_t)
{
  y700_a830_board_start ((unsigned) (uintptr_t) arg);     // the thread ends when this returns (as the core's kThreadEntry)
}

bool Y700A830::start (IOService *provider)
{
  using namespace y700gpu;
  char mode[8] = "";
  if (!PE_parse_boot_arg_str ("y700-gpu-stage", mode, sizeof (mode)) || !mode[0] || !strcmp (mode, "0")) {
    IOLog ("Y700A830: y700-gpu-stage not set, nothing touched\n");
    return false;
  }
  if (strlen (mode) != 1 || ((mode[0] < '2' || mode[0] > '6') && mode[0] != '9')) {
    IOLog ("Y700A830: y700-gpu-stage=%s is not 2..6 or 9; nothing touched\n", mode);
    return false;
  }
  const unsigned stage = unsigned (mode[0] - '0');
  char probe[8] = "";
  if (PE_parse_boot_arg_str ("y700-gpu-probe", probe, sizeof (probe)) && probe[0] && strcmp (probe, "0")) {
    IOLog ("Y700A830: y700-gpu-probe is set as well: one at a time; nothing touched\n");
    return false;
  }
  Y700GpuPlace place;
  if (!readPlace (&place)) {
    IOLog ("Y700A830: no GPU hardware, stage %u skipped (no /chosen/y700-gpu in the device tree)\n", stage);
    return false;
  }
  if (place.gcc != kGcc || place.gpucc != kGpuCc || place.smmu != kSmmu || place.gmu != kGmu || place.cxmisc != kCxMisc || place.drv2 != kDrv2 ||
      place.cmddb != kCmdDb || place.smem != kSmem || place.qfprom != kQfprom || place.flags) {
    IOLog ("Y700A830: no GPU hardware, stage %u skipped (/chosen/y700-gpu is not this driver's SM8750 layout)\n", stage);
    return false;
  }
  uint64_t midr;
  __asm__ volatile ("mrs %0, midr_el1" : "=r" (midr));
  if (((midr >> 24) & 0xff) != 0x51) {
    IOLog ("Y700A830: no GPU hardware, stage %u skipped (CPU implementer %#llx is not Qualcomm)\n", stage, (midr >> 24) & 0xff);
    return false;
  }
  thread_t thread = nullptr;
  if (kernel_thread_start (startThread, (void *) (uintptr_t) stage, &thread) != KERN_SUCCESS) {
    IOLog ("Y700A830: y700-gpu-stage=%u: no bring-up thread; nothing touched\n", stage);
    return false;
  }
  thread_deallocate (thread);
  IOLog ("Y700A830: y700-gpu-stage=%u on SM8750 (MIDR %#llx), /chosen/y700-gpu matches: bring-up thread started\n", stage, midr);
  if (stage != 9) return false;   // the bring-up keeps its own state; no service
  // Stage 9: the service stays, for NativeGopDisplay's fence lookup (it answers "not ready" until S9 has published).
  if (!IOService::start (provider)) return false;
  registerService ();
  return true;
}
