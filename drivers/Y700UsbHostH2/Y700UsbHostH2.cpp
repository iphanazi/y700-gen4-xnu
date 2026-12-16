// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task U4): Y700UsbHostH2, stage H2 of docs/usb-host-plan.md section 5: one boot-time host session on the Legion Y700 Gen4 (SM8750),
// borrowed from Y700Usb's device mode through the hand-off (drivers/Y700Usb/UsbHandoff.h) and given back. High speed (USB 2) only, through
// the long-edge port as ABL left the port mux; the user's dock brings its own power. Its own collection only (tools/usbhost/link-h2.sh ->
// out/kc-usbhost2.bin). docs/status/u4.md lists every register written and the order.
//   y700-usbhost absent or not exactly "2"   nothing (one log line)
//   y700-usbhost=2                           the session, below
//   y700-usbhost-at=S       seconds after this driver starts before the release (default 60, 10..600): the Mac has the console by then
//   y700-usbhost-back=S     seconds in host mode, from the switch to the way back (default 120, 10..1800)
// The session (a thread; every step logged with a "Y700UsbHostH2: " line):
//   1. the platform guard (Y700Usb's isY700Hardware and the Qualcomm MIDR, as Y700UsbHost H1);
//   2. the apps SMMU read (no store), under the shared apps-SMMU word (kernel/0070): stream 0x40 must bypass, through an S2CR bypass or a
//      bank with translation off and VA64 ("bypass-s2cr" or "bypass-bank", Y700UsbHostSurvey.h smmuRoute): else no session;
//   3. Y700Usb found by class, its hand-off state "device", then a release asked and "released" read back: else no session;
//   4. hostSession (Y700UsbHostH2Session.h, the code the host test runs under faults): hostSwitch, readCaps, walkProtocols, no port power
//      control (PPC), ringLayout (8 slots), the DMA region, xhciReset, xhciInit, xhciRun, the No-Op; every root port's state, its change bits
//      acknowledged; then a watch every 500 ms until the back time (a line per change: plug the dock in now);
//   5. xhciStop (halt + HCRST): if it is not confirmed, or the clocks read off at any time, the controller stays as it is for the rest of
//      the boot ("pinned"), no way back; else backToDevice, and a reclaim asked from Y700Usb (its bring-up again, the log replayed);
//   6. the summary line "Y700UsbHostH2: session done: ...".
// Every MMIO store goes through KernelHal::wr, which stores only what Y700UsbHostH2Policy.h's write list allows (a refused store is not
// made, counted and logged). No interrupt is enabled (polled). Not touched: GCC, TLMM (gpio29), PMIC, SPMI, the repeater, the PHYs, the
// SMMU (read only), ADSP, RPMh, VBUS. The DMA region (the rings) stays allocated for the life of the kernel once the controller saw it.
// Ported from yzddmr6/onepluspad-2pro-macos@403128f:drivers/soc/usb/host/PianoUsbHost/PianoUsbHost.cpp (dmaAlloc, cleanToPoc, KernelHal,
// hostSwitchLogged, xhciProbe, portLine, portsReport, portWatch, hostEnd, the hand-off asks): cut to level 5, our names and log lines.
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSSymbol.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/libkern.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include "Y700UsbHostH2Session.h"
#include "../Y700Usb/UsbHandoff.h"

extern "C" {
// kernel/0070: the apps-SMMU word around a stream's bank choice and programming (Y700Usb, Y700Wifi). H2 only reads under it.
extern volatile uint32_t sm8750_apps_smmu_owner;
}

using namespace y700usbhost;

class Y700UsbHostH2 : public IOService {
  OSDeclareDefaultStructors(Y700UsbHostH2)
public:
  bool start(IOService *provider) override;
};
OSDefineMetaClassAndStructors(Y700UsbHostH2, IOService)

namespace {

constexpr uint64_t kSm8750TimerHz = 19200000ULL;
constexpr uint32_t kSmmuTag = 0x55483248u;   // "UH2H": who holds the apps-SMMU word
constexpr uint32_t kGccWindow = 0x39000, kQsPage = 0x0a6f8000, kDwc3Bytes = 0x10000;

#define note(fmt, ...) IOLog("Y700UsbHostH2: " fmt "\n", ##__VA_ARGS__)

uint64_t nowMs()
{
  uint64_t ns = 0;
  absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
  return ns / 1000000ULL;
}

// ------------------------------------------------------------------------------------------------------------- MMIO
// Explicit ldr/str (as Y700Usb's rd32/wr32): a store never uses wzr.
inline uint32_t rd32(uintptr_t a)
{
  uint32_t v;
  __asm__ volatile("ldr %w0, [%1]" : "=r"(v) : "r"(a) : "memory");
  return v;
}
inline void wr32(uintptr_t a, uint32_t v) { __asm__ volatile("str %w0, [%1]" ::"r"(v), "r"(a) : "memory"); }
inline void dsb() { __asm__ volatile("dsb sy" ::: "memory"); }

struct Window {
  IOMemoryMap *map;
  uintptr_t va;
  uint64_t pa;
  uint32_t bytes;
};
bool mapWindow(Window &w, uint64_t pa, uint32_t bytes, bool readOnly)
{
  if (w.va) return true;
  IODeviceMemory *m = IODeviceMemory::withRange(pa, bytes);
  w.map = m ? m->map(kIOMapAnywhere | kIOMapInhibitCache | (readOnly ? kIOMapReadOnly : 0)) : nullptr;
  if (m) m->release();
  w.va = w.map ? uintptr_t(w.map->getVirtualAddress()) : 0;
  w.pa = pa;
  w.bytes = w.va ? bytes : 0;
  return w.va != 0;
}
inline bool inside(const Window &w, uint64_t pa) { return w.va && pa >= w.pa && pa + 4 <= w.pa + w.bytes; }

Window gGccW, gDwcW, gQsW, gSmmuGlobal, gSmmuBank;   // GCC, SMMU: read only

// ------------------------------------------------------------------------------------------------------------- DMA
// The rings' region: physically contiguous, 64 KiB aligned, below 4 GiB when possible (then every high half is 0), else below 2^36.
// Stream 0x40 bypasses the SMMU (checked first), so its bus address is its physical one. The core reaches it without cache coherence:
// the CPU uses a second, write-combined (Normal non-cacheable) mapping only, after the cacheable alias is cleaned out of the caches.
// Kept for the life of the kernel once the controller has seen it. From reference A's dmaAlloc/cleanToPoc.
struct Dma {
  IOBufferMemoryDescriptor *buffer;
  IOMemoryMap *map;
  uint8_t *va;
  uint64_t bus;
  uint32_t bytes;
  bool below4g;
};
Dma gDma;

void cleanToPoc(const void *start, size_t length)
{
  uint64_t ctr = 0;
  __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
  const uintptr_t line = uintptr_t(4) << ((ctr >> 16) & 15);
  for (uintptr_t a = uintptr_t(start) & ~(line - 1); a < uintptr_t(start) + length; a += line) __asm__ volatile("dc civac, %0" ::"r"(a) : "memory");
  dsb();
}

bool dmaAlloc(uint32_t bytes)
{
  if (gDma.va) return gDma.bytes >= bytes;
  const uint64_t masks[2] = {0x00000000ffff0000ull, 0x0000000fffff0000ull};
  for (unsigned i = 0; i < 2 && !gDma.va; ++i) {
    IOBufferMemoryDescriptor *b = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, IOOptionBits(kIODirectionInOut) | IOOptionBits(kIOMemoryPhysicallyContiguous), bytes, masks[i]);
    if (!b) continue;
    if (b->prepare() != kIOReturnSuccess) {
      b->release();
      continue;
    }
    IOByteCount contiguous = 0;
    const uint64_t pa = b->getPhysicalSegment(0, &contiguous, kIOMemoryMapperNone);
    uint8_t *cached = static_cast<uint8_t *>(b->getBytesNoCopy());
    if (!pa || (pa & (kRegionAlign - 1)) || contiguous < bytes || !cached) {
      b->complete();
      b->release();
      continue;
    }
    bzero(cached, bytes);
    cleanToPoc(cached, bytes);
    IOMemoryMap *m = b->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapWriteCombineCache);
    if (!m) {
      b->complete();
      b->release();
      continue;
    }
    gDma = {b, m, reinterpret_cast<uint8_t *>(m->getVirtualAddress()), pa, bytes, i == 0};
  }
  return gDma.va != nullptr;
}

// ------------------------------------------------------------------------------------------------------------- the Hal
// Y700UsbHostXhci.h's Hal. Loads: the GCC window (read only), the DWC3/xHCI and QSCRATCH windows; anything else reads as all ones.
// Stores: only the DWC3/xHCI and QSCRATCH windows, and only what h2WriteRefused lets through (a dsb after each).
struct KernelHal {
  H2Bases bases;
  unsigned stores = 0, refused = 0, unmapped = 0, xhciStores = 0;   // xhciStores: stores into the xHCI's 32 KiB
  uint32_t rd(uint64_t pa)
  {
    if (inside(gDwcW, pa)) return rd32(gDwcW.va + uintptr_t(pa - gDwcW.pa));
    if (inside(gQsW, pa)) return rd32(gQsW.va + uintptr_t(pa - gQsW.pa));
    if (inside(gGccW, pa)) return rd32(gGccW.va + uintptr_t(pa - gGccW.pa));
    ++unmapped;
    return 0xffffffffu;
  }
  void wr(uint64_t pa, uint32_t v)
  {
    const uint32_t now = h2IsPortsc(pa, bases) ? rd(pa) : 0xffffffffu;   // the write list compares a PORTSC store with the register as it is
    const char *why = h2WriteRefused(pa, v, bases, now);
    const Window *w = inside(gDwcW, pa) ? &gDwcW : inside(gQsW, pa) ? &gQsW : nullptr;
    if (!why && !w) why = "outside the DWC3 and QSCRATCH windows";
    if (why) {
      if (++refused <= 8) note("store REFUSED (not made): %#llx <- %08x: %s", (unsigned long long)pa, v, why);
      return;
    }
    wr32(w->va + uintptr_t(pa - w->pa), v);
    dsb();
    ++stores;
    if (pa >= kXhci && pa < kXhci + kXhciBytes) ++xhciStores;
  }
  void delayUs(uint32_t us) { IODelay(us); }
  void sleepMs(uint32_t ms) { IOSleep(ms); }
  // The USB30 GDSC and the four branch clocks of the core and its glue, re-read now (the QSCRATCH store gate, K:7dffd78b342d).
  bool glueClocked()
  {
    const uint32_t gdsc = rd(kGcc + kGccUsb30Gdsc);
    if (gdsc == 0xffffffffu || !(gdsc & kGdscPwrOn) || (gdsc & kGdscSwCollapse)) return false;
    static const uint32_t branches[4] = {kGccUsb30Master, kGccUsb30Sleep, kGccCfgNocUsb3Axi, kGccAggreUsb3Axi};
    for (unsigned i = 0; i < 4; ++i) {
      const uint32_t v = rd(kGcc + branches[i]);
      if (v == 0xffffffffu || (v & kCbcrClkOff)) return false;
    }
    return true;
  }
  uint32_t memRd(uint32_t off) { return off + 4 <= gDma.bytes ? rd32(uintptr_t(gDma.va) + off) : 0; }
  void memWr(uint32_t off, uint32_t v)
  {
    if (off + 4 <= gDma.bytes) wr32(uintptr_t(gDma.va) + off, v);
  }
  void memBarrier() { dsb(); }
  uint64_t dmaBus() const { return gDma.bus; }
  void setBases(const H2Bases &b) { bases = b; }
  unsigned refusals() const { return refused; }
};
ClockLatch<KernelHal> gHal;

// ------------------------------------------------------------------------------------------------------------- arguments, guard
struct Args {
  uint32_t at = 60, back = 120;
};
Args gArgs;

uint32_t argSeconds(const char *name, uint32_t fallback, uint32_t lo, uint32_t hi)
{
  uint32_t v = fallback;
  if (!PE_parse_boot_argn(name, &v, sizeof v)) return fallback;
  if (v < lo || v > hi) {
    note("%s=%u is outside %u..%u: %u used", name, v, lo, hi, fallback);
    return fallback;
  }
  return v;
}

uint64_t mainBase()
{
  uint64_t base = 0;
  if (IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane)) {
    if (OSData *d = OSDynamicCast(OSData, chosen->getProperty("y700-main-base")))
      if (d->getLength() == sizeof(base)) memcpy(&base, d->getBytesNoCopy(), sizeof(base));
    chosen->release();
  }
  return base;
}
bool hasVirtioGpu()
{
  IORegistryEntry *vgpu = IORegistryEntry::fromPath("/arm-io/virtio-gpu", gIODTPlane);
  if (!vgpu) return false;
  vgpu->release();
  return true;
}

// ------------------------------------------------------------------------------------------------------------- the SMMU check (loads only)
const char *smmuCheck()
{
  if (!mapWindow(gSmmuGlobal, kSmmu, 0x2000, true)) return "the apps SMMU's global pages do not map";
  uint32_t expected = 0;
  bool held = false;
  for (unsigned i = 0; i < 500 && !held; ++i) {
    expected = 0;
    held = __atomic_compare_exchange_n(&sm8750_apps_smmu_owner, &expected, kSmmuTag, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
    if (!held) IOSleep(5);
  }
  if (!held) return "the apps-SMMU word stayed held for 2.5 s";
  auto load = [](Block, uint32_t off) -> uint32_t {
    if (off + 4 <= 0x2000) return rd32(gSmmuGlobal.va + off);
    if (gSmmuBank.va && off >= gSmmuBank.pa - kSmmu && off + 4 <= gSmmuBank.pa - kSmmu + gSmmuBank.bytes)
      return rd32(gSmmuBank.va + (off - uint32_t(gSmmuBank.pa - kSmmu)));
    return 0xffffffffu;
  };
  const Smmu s = surveySmmu(kUsbStream, load);
  SmmuBank b = {};
  if (s.bankKnown && mapWindow(gSmmuBank, kSmmu + s.bankPage, 0x1000, true)) b = surveySmmuBank(s, load);
  expected = kSmmuTag;
  __atomic_compare_exchange_n(&sm8750_apps_smmu_owner, &expected, 0u, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
  const char *route = smmuRoute(s, b);
  note("SMMU stream %#x: slot %u smr %08x s2cr %08x (type %u) bank %u cba2r %08x sctlr %08x: %s%s%s", kUsbStream, s.slot, s.smr, s.s2cr, s.type,
       s.bank, s.cba2r, b.sctlr, route, s.why[0] ? "; " : "", s.why);
  if (strcmp(route, "bypass-bank") && strcmp(route, "bypass-s2cr")) return "stream 0x40 does not bypass the SMMU (no DMA from here)";
  return nullptr;
}

// ------------------------------------------------------------------------------------------------------------- Y700Usb, the hand-off
IOService *gUsb;
const OSSymbol *gHandoffFn;   // Codex round 5 P1-1: made once, before the first ask, and kept: no later ask can fail for want of it
uint32_t handoffAsk(uint32_t ask, uint32_t waitMs, IOReturn *ret)
{
  uint32_t state = y700usb::kHoOff;
  const IOReturn r = gUsb->callPlatformFunction(gHandoffFn, false, reinterpret_cast<void *>(uintptr_t(ask)), &state,
                                                reinterpret_cast<void *>(uintptr_t(waitMs)), nullptr);
  if (ret) *ret = r;
  return r == kIOReturnSuccess ? state : uint32_t(y700usb::kHoNoAnswer);
}

// ------------------------------------------------------------------------------------------------------------- the session's steps
void switchLine(const SwitchResult &sw)
{
  const CoreWords &f = sw.found, &n = sw.now;
  note("host switch: %s GSNPSID %08x GVERSION %08x; found GCTL %08x (PRTCAPDIR %u) DCTL %08x (run/stop %u, halted %u in %u us) GEVNTSIZ "
       "%08x, QSCRATCH hs %08x ss %08x general %08x; DCTL.CSFTRST %s in %u us, GCTL soft reset %s",
       ipName(sw.gsnpsid), sw.gsnpsid, sw.gversion, f.gctl, prtcap(f.gctl), f.dctl, sw.wasRunning, sw.devHalted, sw.haltUs, f.gevntsiz, f.qsHs,
       f.qsSs, f.qsGeneral, sw.csftrst ? "cleared" : "-", sw.csftrstUs, sw.gctlReset ? "pulsed 100 ms" : "not needed");
  note("host switch: now GCTL %08x (PRTCAPDIR %u) GSTS %08x (CURMOD %u after %u us) GUSB2PHYCFG %08x GUSB3PIPECTL %08x GUCTL %08x GUCTL1 %08x; "
       "QSCRATCH general %08x hs %08x ss %08x; override cleared %u, UTMI selected %u, clock gating turned off %u; %u stores (%u QSCRATCH): %s",
       n.gctl, prtcap(n.gctl), n.gsts, n.gsts & 3u, sw.curmodUs, n.gusb2, n.gusb3, n.guctl, n.guctl1, n.qsGeneral, n.qsHs, n.qsSs,
       sw.overrideCleared, sw.utmiSelected, sw.clockGatingOff, sw.stores, sw.glueStores, sw.ok ? "host mode" : sw.why);
}

void portLine(const XhciCaps &x, unsigned port, uint32_t v, const char *what)
{
  note("port %u (USB %u)%s%s PORTSC %08x: connected %u enabled %u power %u reset %u over-current %u, link state %u, speed %s, changes %03x", port,
       portMajor(x, port), *what ? " " : "", what, v, (v & kPortCcs) != 0, (v & kPortPed) != 0, (v & kPortPp) != 0, (v & kPortPr) != 0,
       (v & kPortOca) != 0, portLinkState(v), speedName(portSpeed(v)), (v & kPortChangeBits) >> 17);
}

// The session's Env (Y700UsbHostH2Session.h): the clock, the DMA region, the reclaim, and the log lines.
struct KernelEnv {
  uint64_t nowMs() { return ::nowMs(); }
  void text(const char *what, const char *more) { note("%s%s", what, more); }
  void pinned(const char *why)
  {
    note("PINNED: %s: nothing more is touched (no way back, no reclaim) until the reboot (%u accesses dropped)", why, gHal.blocked);
  }
  const char *reclaim()
  {
    const uint32_t state = y700usb::handoffReclaim([](uint32_t ask, uint32_t waitMs) { return handoffAsk(ask, waitMs, nullptr); }, 5000);
    note("Y700Usb reclaim: %s", y700usb::handoffStateName(state));
    return state == y700usb::kHoDevice ? "device" : state == y700usb::kHoFailed ? "failed" : "unsettled";
  }
  bool dmaAlloc(uint32_t bytes)
  {
    if (!::dmaAlloc(bytes)) return false;
    note("dma: %#x bytes at %#llx (%s), write-combined CPU mapping", gDma.bytes, (unsigned long long)gDma.bus,
         gDma.below4g ? "below 4 GiB" : "above 4 GiB: high halves first");
    return true;
  }
  void switched(const SwitchResult &sw) { switchLine(sw); }
  void caps(const XhciCaps &x, const RingLayout &l)
  {
    note("xHCI version %x.%02x, caplength %#x, %u slots (%u used), %u ports, %u scratchpad buffers, AC64 %u CSZ %u PPC %u; doorbells %#x "
         "runtime %#x; %u protocols; region %#x bytes%s%s",
         x.hciVersion >> 8, x.hciVersion & 0xff, x.capLength, x.maxSlots, l.slots, x.maxPorts, hcsScratchpads(x.cap[2]), x.ac64, x.csz, x.ppc,
         x.dbOff, x.rtsOff, x.protocolCount, l.bytes, l.error ? ": " : "", l.error ? l.error : "");
    for (unsigned i = 0; i < x.protocolCount; ++i)
      note("xHCI protocol USB %x.%02x: ports %u..%u (dword 2 %08x)", x.protocols[i].major, x.protocols[i].minor, x.protocols[i].portOffset,
           x.protocols[i].portCount ? x.protocols[i].portOffset + x.protocols[i].portCount - 1 : x.protocols[i].portOffset, x.protocols[i].ports);
  }
  void reset(const ResetResult &rs)
  {
    note("xHCI reset: USBCMD %08x USBSTS %08x (was running %u; ready %u us, halt %u us, HCRST + CNR %u us): %s", rs.usbcmd, rs.usbsts,
         rs.wasRunning, rs.cnrUs, rs.haltUs, rs.resetUs, rs.ok ? "ok" : rs.why);
  }
  void init(const InitResult &in)
  {
    note("xHCI rings: DCBAAP %#llx CRCR %#llx ERSTBA %#llx ERDP %#llx CONFIG %08x PAGESIZE %08x USBSTS %08x: %s", (unsigned long long)in.dcbaap,
         (unsigned long long)in.crcr, (unsigned long long)in.erstba, (unsigned long long)in.erdp, in.config, in.pageSize, in.usbsts,
         in.ok ? "read back" : in.why);
  }
  void run(const RunResult &run)
  {
    note("xHCI run: USBCMD %08x USBSTS %08x after %u us: %s", run.usbcmd, run.usbsts, run.waitedUs, run.ok ? "running" : run.why);
  }
  void noop(const NoopResult &n)
  {
    note("No-Op: event %08x %08x %08x %08x: type %u code %u for TRB %#llx (expected %#llx) after %u us, %u other events (ports %#x), USBSTS %08x: %s",
         n.completion.d[0], n.completion.d[1], n.completion.d[2], n.completion.d[3], n.completion.type(), n.completion.code(),
         (unsigned long long)n.completion.pointer(), (unsigned long long)n.trb, n.waitedUs, n.other, n.portEvents, n.usbsts, n.ok ? "PASS" : n.why);
  }
  void port(const XhciCaps &x, unsigned port, uint32_t v, bool first, uint64_t atMs)
  {
    char what[32] = "";
    if (!first) snprintf(what, sizeof what, "+%llu.%01llu s:", (unsigned long long)(atMs / 1000), (unsigned long long)(atMs % 1000 / 100));
    portLine(x, port, v, what);
  }
  void watched(const char *how, uint32_t usbsts, const Outcome &o)
  {
    note("port watch %s: %u changes; ports seen connected %#x; USBSTS %08x", strcmp(how, "ok") ? how : "done", o.changes, o.seen, usbsts);
  }
  void stopped(const StopResult &st)
  {
    note("xHCI stop: ready after %u us, %u USBCMD stores, USBSTS %08x: %s", st.readyUs, st.stores, st.usbsts, st.ok ? "halted and reset" : st.why);
  }
  void back(const BackResult &b)
  {
    note("back to device: GCTL %08x (PRTCAPDIR %u) GSTS %08x (CURMOD %u after %u us) GUSB2PHYCFG %08x GUSB3PIPECTL %08x GUCTL %08x GUCTL1 %08x "
         "QSCRATCH hs %08x ss %08x; GCTL soft reset %u, override restored %u, %u stores: %s",
         b.now.gctl, prtcap(b.now.gctl), b.now.gsts, b.now.gsts & 3u, b.curmodUs, b.now.gusb2, b.now.gusb3, b.now.guctl, b.now.guctl1, b.now.qsHs,
         b.now.qsSs, b.gctlReset, b.overrideRestored, b.stores, b.ok ? "device role" : b.why);
  }
};

void session(void *, wait_result_t)
{
  Outcome o;
  note("session armed: the release in %u s, then %u s in host mode, then the way back (y700-usbhost-at, y700-usbhost-back)", gArgs.at, gArgs.back);
  IOSleep(gArgs.at * 1000);
  do {
    if (!mapWindow(gGccW, kGcc + kGccWindow, 0x1000, true) || !mapWindow(gDwcW, kDwc3, kDwc3Bytes, false) || !mapWindow(gQsW, kQsPage, 0x1000, false)) {
      note("STOP: the GCC, DWC3 or QSCRATCH window does not map");
      break;
    }
    if (const char *why = smmuCheck()) {
      note("STOP before the release: %s", why);
      break;
    }
    gUsb = IOService::waitForMatchingService(IOService::serviceMatching("Y700Usb"), 5ULL * 1000 * 1000 * 1000);
    if (!gUsb) {
      note("STOP before the release: no Y700Usb service (y700-usb-console=1 and y700-usb-handoff=1 are needed)");
      break;
    }
    gHandoffFn = OSSymbol::withCString(y700usb::kHandoffFunction);
    if (!gHandoffFn) {
      note("STOP before the release: no memory for the hand-off's function name");
      break;
    }
    IOReturn r = kIOReturnSuccess;
    const uint32_t state = handoffAsk(y700usb::kAskState, 0, &r);
    note("Y700Usb hand-off state: %s (%#x)", y700usb::handoffStateName(state), r);
    if (r != kIOReturnSuccess || state != y700usb::kHoDevice) {
      note("STOP before the release: Y700Usb is not in the device state with the hand-off on");
      break;
    }
    note("asking Y700Usb for the controller in 3 s: the live console stops then (swap the Mac cable for the dock once it does); this session's "
         "lines come back with the reclaim (or in the retained log)");
    IOSleep(3000);   // Codex P1: the worker streams the line above to the Mac before it takes the release
    // Codex round 2 P0-1, P0-2: not released in 5 s: withdrawn, or (the worker already took it) a reclaim latched (handoffBorrow).
    const y700usb::HandoffBorrow b = y700usb::handoffBorrow([&](uint32_t ask, uint32_t waitMs) { return handoffAsk(ask, waitMs, &r); }, 5000);
    if (!b.released) {
      o.release = b.unsafe ? "unsafe" : b.reclaimAsked ? "late" : "refused";
      if (b.reclaimAsked) o.reclaim = b.state == y700usb::kHoDevice ? "device" : b.state == y700usb::kHoFailed ? "failed" : "latched";
      note("STOP: the controller was not released (%s); nothing of ours was written; Y700Usb now: %s%s", o.release, y700usb::handoffStateName(b.state),
           b.state == y700usb::kHoReleasing ? ": the reclaim is latched, the worker takes the controller back when the release ends" : "");
      break;
    }
    note("Y700Usb release: %s", y700usb::handoffStateName(b.state));
    o.release = "released";
    KernelEnv env;
    hostSession(gHal, env, o, gArgs.back);
  } while (false);
  note("session done: release=%s switch=%s noop=%s watch=%s ports=%u usb2-port=%u seen=%#x changes=%u stop=%s back=%s reclaim=%s%s stores=%u "
       "refused=%u unmapped=%u",
       o.release, o.sw, o.noop, o.watch, o.ports, o.usb2Port, o.seen, o.changes, o.stop, o.back, o.reclaim, o.pinned ? " PINNED" : "", gHal.stores,
       gHal.refused, gHal.unmapped);
  thread_terminate(current_thread());
}

}  // namespace

bool Y700UsbHostH2::start(IOService *provider)
{
  if (!IOService::start(provider)) return false;
  // A string, exactly "2" (Y700UsbHost H1's rule): PE_parse_boot_argn would cut a number to its destination's width.
  char mode[8] = "";
  if (!PE_parse_boot_arg_str("y700-usbhost", mode, sizeof(mode)) || !mode[0]) {
    note("y700-usbhost not set, nothing touched");
    return false;
  }
  if (strcmp(mode, "2")) {
    note("y700-usbhost=%s is not 2 (the H2 session); nothing touched", mode);
    return false;
  }
  uint64_t frq;
  __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frq));
  const uint64_t base = mainBase();
  if (hasVirtioGpu() || frq != kSm8750TimerHz || base < 0x800000000ULL) {
    note("no USB hardware, session skipped (virtio-gpu %s, timer %llu Hz, y700-main-base %#llx: not the tablet)", hasVirtioGpu() ? "present" : "absent",
         frq, base);
    return false;
  }
  uint64_t midr;
  __asm__ volatile("mrs %0, midr_el1" : "=r"(midr));
  if (((midr >> 24) & 0xff) != 0x51) {
    note("no USB hardware, session skipped (CPU implementer %#llx is not Qualcomm, MIDR %#llx)", (midr >> 24) & 0xff, midr);
    return false;
  }
  gArgs.at = argSeconds("y700-usbhost-at", 60, 10, 600);
  gArgs.back = argSeconds("y700-usbhost-back", 120, 10, 1800);
  note("y700-usbhost=2 on SM8750 (MIDR %#llx, timer %llu Hz, y700-main-base %#llx): at %u s, back %u s", midr, frq, base, gArgs.at, gArgs.back);
  thread_t th = nullptr;
  if (kernel_thread_start(session, nullptr, &th) != KERN_SUCCESS) {
    note("no thread for the session: nothing touched");
    return false;
  }
  thread_deallocate(th);
  registerService();
  return true;
}
