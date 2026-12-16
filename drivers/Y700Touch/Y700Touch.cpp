// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700Touch: Novatek NT36536 SPI touchscreen driver for Lenovo Legion Y700 Gen 4
// (TB322FC / elden, SM8750P) running macOS 27.3.
//
// Ported from:
//   - tb322fc-unixnu-macos@8341b1c:package/Tb322fcTouch/Tb322fcTouch.cpp
//   - onepluspad-2pro-macos@403128f:drivers/board/erhai/touch/Nt36536.cpp
//   - UniXNU-native:package/PianoTouch/{GeniSpi.c,GeniSpi.h,TouchHid.h,TouchGesture.h,TouchTrack.h}
//   - UNIXNU_elden_TAY@fdd0265:drivers/EldenNovatekTouch/EldenNovatekTouch.c
//
// Default OFF: completely inert unless y700-touch is set in boot-args.
// Three-step bring-up (all boot-args use prefix y700-touch):
//   y700-touch=0 (default) : do nothing (no MMIO, no threads, no HID, no logs)
//   y700-touch=2           : Step 1 — pure read-only probe of GCC/TLMM/GENI SPI4/GPIO98/GPIO162
//                            (ZERO register writes, ZERO chip reset, ZERO FW load, ZERO PMIC).
//                            Always finishes with "Y700Touch: probe done: ...".
//                            On QEMU / non-Y700 platforms, detects emulator cleanly without touching
//                            SM8750 MMIO and prints "Y700Touch: probe done: not found (...)".
//   y700-touch=1           : Step 2 & 3 — enable QUP1/SE4 clocks + SPI4 pinmux, read NT36536
//                            chip trim ID + FW info + touch coordinates into kernel log, and
//                            (unless y700-touch-hid=0) publish an absolute pointer IOHIDDevice
//                            so WindowServer receives cursor movement and clicks.
//   y700-touch-hid=0|1     : 1 (default with y700-touch=1) enable HID pointer; 0 log coords only
//   y700-touch-hid-debug=0|1: 0 (default); 1 log raw 7-byte HID reports and handleReport IOReturn
//   y700-touch-gestures=0|1: 0 (default) plain direct single-finger click & drag; 1 multi-finger gestures
//   y700-touch-rot=0|90|180|270 : display rotation degrees (default 0, 1904x3040 portrait)
//   y700-touch-flip=0..3   : axis flip bitmask (0=none default, 1=flipX, 2=flipY, 3=flipXY)
//   y700-touch-scroll-px=N : gestures' two-finger scroll, desktop px of travel per wheel/AC Pan count (1..64, default 4)
// Run-time rotation (K5g): the property "piano-touch-rotation" (0/90/180/270, TouchRotation.h PAT_PROPERTY) set on the Y700Touch
// service by an administrator or the console user (IORegistryEntrySetCFProperty, e.g. tools/desktop/y700-rotated.js from
// CGDisplayRotation) overrides y700-touch-rot; it takes effect at the next touch-down, never during a touch.
// K5h (TouchPointer.h): that is the rotation of the absolute pointer (the HID report's X/Y). The gestures (two-finger scroll) work in
// the desktop of the property "y700-touch-gesture-rotation" (same rules); until it is set they follow the pointer's rotation.
//   y700-touch-hz=N        : SPI clock target in Hz (default 8000000, clamped to 1000000..10000000)
//   y700-touch-bus=0|1|2   : 0 (default) auto (GENI SPI4 -> GPIO SPI fallback); 1 GENI only; 2 GPIO SPI only
//   y700-touch-seirq=0|1|2 : 0 (default) auto (poll_only=1, retry poll_only=2 on loopback fail); 1 SE_IRQ_EN off; 2 on
//   y700-touch-loopback=0|1: 1 (default) run internal GENI_SPI_LOOP self-test before external reads; 0 skip
//   y700-touch-fw=0|1      : 1 (default with y700-touch=1) upload verified NT36536 firmware to volatile SRAM only; 0 disable upload
//
// Safety red lines enforced in code & build-time audit:
//   - ZERO flash write/erase commands or register paths (strict allowlist in nt36536WriteAddrAllowed).
//   - ONLY volatile ILM/DLM SRAM host-download using build-time SHA-256 verified firmware (never in git).
//   - ZERO PMIC / SPMI / RPMh regulator / PMIC GPIO / SMMU code.
//   - ZERO writes to TLMM GPIO 98 (shared panel/TDDI reset — read-only inspection only).
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/hid/IOHIDDevice.h>
#include <IOKit/hid/IOHIDKeys.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <libkern/libkern.h>
#include <pexpert/pexpert.h>
#include <stdarg.h>
#include <stdint.h>
#include <string.h>

extern "C" {
#include "GeniSpi.h"
// Embedded at build time into out/y700-touch/Y700TouchFwBlob.c after SHA-256 verification (never in git).
extern const uint8_t  y700_nt36536_fw_data[];
extern const uint32_t y700_nt36536_fw_len;
extern const uint8_t  y700_nt36536_fw_sha256[32];
// The GCC vote lock word, the kernel's (kernel/0070): Y700A830 (0x52000), Y700Wifi (0x52000/0x52008), Y700Usb (0x52020) and this
// driver's read-modify-writes of 0x52008 take it, so two of them never interleave (docs/wifi-plan.md 9.2).
extern volatile uint32_t sm8750_gcc_vote_owner;
}

#include "Y700TouchHw.h"
#include "TouchHid.h"
#include "TouchGesture.h"
#include "TouchPointer.h"

using namespace y700touch;

// ----------------------------------------------------------------------------- IOHIDDevice subclass (Step 3)
class Y700TouchHID : public IOHIDDevice {
  OSDeclareDefaultStructors(Y700TouchHID)
public:
  IOReturn newReportDescriptor(IOMemoryDescriptor **descriptor) const override
  {
    if (!descriptor) return kIOReturnBadArgument;
    static constexpr pianotouch::TouchDescriptor kDesc =
        pianotouch::makeTouchDescriptor(pianotouch::kTouchScrollResolution, false);
    *descriptor = IOBufferMemoryDescriptor::withBytes(kDesc.bytes, kDesc.length, kIODirectionNone);
    return *descriptor ? kIOReturnSuccess : kIOReturnNoMemory;
  }
  OSString *newTransportString() const override    { return OSString::withCString("SPI"); }
  OSString *newManufacturerString() const override { return OSString::withCString("Lenovo"); }
  OSString *newProductString() const override      { return OSString::withCString("Y700 NT36536 Touch"); }
  OSString *newSerialNumberString() const override { return OSString::withCString("Y700Touch0"); }
  OSNumber *newVendorIDNumber() const override     { return OSNumber::withNumber(kHidVendorId, 32); }
  OSNumber *newProductIDNumber() const override    { return OSNumber::withNumber(kHidProductId, 32); }
  OSNumber *newLocationIDNumber() const override   { return OSNumber::withNumber(0x59540001U, 32); }
  OSNumber *newPrimaryUsagePageNumber() const override { return OSNumber::withNumber(0x01U, 32); }
  OSNumber *newPrimaryUsageNumber() const override     { return OSNumber::withNumber(0x02U, 32); }
};

OSDefineMetaClassAndStructors(Y700TouchHID, IOHIDDevice)

namespace {

// ----------------------------------------------------------------------------- boot-args
// Parse into 64-bit integers so wide values like 0x100000001 cannot truncate to 1.
struct TouchArgs {
  uint64_t mode;      // y700-touch: 0 off (default), 1 run, 2 read-only probe
  uint64_t hid;       // y700-touch-hid: 1 enable HID pointer (default), 0 log only
  uint64_t hidDebug;  // y700-touch-hid-debug: 0 off (default), 1 log HID report bytes & rc
  uint64_t gestures;  // y700-touch-gestures: 0 plain direct click/drag (default), 1 multi-finger gestures
  uint64_t rotation;  // y700-touch-rot: 0, 90, 180, 270 (default 0)
  uint64_t flip;      // y700-touch-flip: 0 none (default), bit0=flipX, bit1=flipY
  uint64_t spiHz;     // y700-touch-hz: default 8 MHz, max 10 MHz
  uint64_t bus;       // y700-touch-bus: 0 auto (GENI -> GPIO fallback), 1 GENI only, 2 GPIO only
  uint64_t seirq;     // y700-touch-seirq: 0 auto (off then on), 1 SE_IRQ_EN off, 2 SE_IRQ_EN on
  uint64_t loopback;  // y700-touch-loopback: 1 internal GENI loopback self-test (default), 0 skip
  uint64_t fw;        // y700-touch-fw: 1 SRAM firmware upload enabled (default), 0 disable
  uint64_t scrollPx;  // y700-touch-scroll-px: gestures' scroll, px per wheel count (1..64, default 4 = GestureConfig's)
};

// The run-time rotations from setProperties, read by the worker at touch-down, packed in one word so that a pair told together is never
// seen half (K5h, Codex P1): bits 0-15 the pointer's degrees + 1 (0: none yet, y700-touch-rot applies), bits 16-31 the gestures' degrees
// + 1 (0: none yet, the gestures follow the pointer's rotation, the old behaviour; TouchPointer.h).
volatile uint32_t gRuntimeRotations = 0;

TouchArgs gArgs;

uint64_t bootArgU64(const char *name, uint64_t fallback)
{
  uint64_t v = fallback;
  return PE_parse_boot_argn(name, &v, sizeof v) ? v : fallback;
}

TouchArgs readArgs()
{
  TouchArgs a{};
  a.mode     = bootArgU64("y700-touch", 0);
  a.hid      = bootArgU64("y700-touch-hid", 1);
  a.hidDebug = bootArgU64("y700-touch-hid-debug", 0);
  a.gestures = bootArgU64("y700-touch-gestures", 0);
  a.rotation = bootArgU64("y700-touch-rot", 0);
  a.flip     = bootArgU64("y700-touch-flip", 0);
  a.spiHz    = bootArgU64("y700-touch-hz", kSpiDefaultHz);
  a.bus      = bootArgU64("y700-touch-bus", 0);
  a.seirq    = bootArgU64("y700-touch-seirq", 0);
  a.loopback = bootArgU64("y700-touch-loopback", 1);
  a.fw       = bootArgU64("y700-touch-fw", 1);
  a.scrollPx = bootArgU64("y700-touch-scroll-px", 4);
  return a;
}

void tlog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void tlog(const char *fmt, ...)
{
  char line[256];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(line, sizeof line, fmt, ap);
  va_end(ap);
  IOLog("Y700Touch: %s\n", line);
}

// ----------------------------------------------------------------------------- MMIO & timing
struct MmioRegion {
  IOMemoryMap *map = nullptr;
  uintptr_t va = 0;
  bool readOnly = true;

  void release()
  {
    OSSafeReleaseNULL(map);
    va = 0;
  }
};

inline uint32_t rd32(uintptr_t a)
{
  uint32_t v;
  __asm__ volatile("ldr %w0, [%1]" : "=r"(v) : "r"(a) : "memory");
  return v;
}

inline void wr32(uintptr_t a, uint32_t v)
{
  __asm__ volatile("str %w0, [%1]\n\tdsb sy" :: "r"(v), "r"(a) : "memory");
}

bool mapMmio(MmioRegion &r, uint64_t pa, uint64_t bytes, bool readOnly)
{
  r.release();
  IODeviceMemory *mem = IODeviceMemory::withRange(pa, bytes);
  if (!mem) return false;
  IOOptionBits opts = kIOMapAnywhere | kIOMapInhibitCache;
  if (readOnly) opts |= kIOMapReadOnly;
  r.map = mem->map(opts);
  mem->release();
  r.va = r.map ? uintptr_t(r.map->getVirtualAddress()) : 0;
  r.readOnly = readOnly;
  return r.va != 0;
}

uint64_t nowUs()
{
  uint64_t ns = 0;
  absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
  return ns / 1000ULL;
}

uint64_t nowMs()
{
  return nowUs() / 1000ULL;
}

uint64_t gSpiHalfCycleTicks = 0;
uint64_t gSpiCsLeadTicks    = 0;

void initSpiTiming()
{
  uint64_t half = 0, lead = 0;
  nanoseconds_to_absolutetime(500ULL, &half);
  nanoseconds_to_absolutetime(1000ULL, &lead);
  gSpiHalfCycleTicks = half ? half : 1ULL;
  gSpiCsLeadTicks    = lead ? lead : 1ULL;
}

inline void spinTicks(uint64_t ticks)
{
  const uint64_t start = mach_absolute_time();
  while (mach_absolute_time() - start < ticks) {
    __asm__ volatile("yield");
  }
}

void delayUs(unsigned us)
{
  if (us >= 2000U) {
    IOSleep(us / 1000U);
    us %= 1000U;
  }
  if (us > 0U && us <= 50U) {
    // Ported from tb322fc-unixnu-macos@8341b1c:package/Tb322fcTouch/Tb322fcTouch.cpp:
    // accurate short spin independent of pre-ArmCpu idle-latency timer waits.
    uint64_t interval = 0;
    nanoseconds_to_absolutetime(uint64_t(us) * 1000ULL, &interval);
    const uint64_t start = mach_absolute_time();
    while (mach_absolute_time() - start < interval) {
      __asm__ volatile("yield");
    }
    return;
  }
  if (us) IODelay(us);
}

// ----------------------------------------------------------------------------- the GCC vote lock word
// The GPU core's protocol (refA Sm8750GpuPower.c gcc_gpll0_vote): 0 free, else the holder's tag; tried every 10 us for at most 50 ms.
// Unlike the GPU's, this driver fails closed (Codex lock-word review P1): without the word it does not write 0x52008 at all. Set-up
// then gives up the bus (touch off, logged); cleanup keeps its SE4 vote bit (a clock left voted on, harmless).
constexpr uint32_t kGccVoteTag = 0x54554348U;   // "TUCH"
bool gccVoteTake()
{
  for (unsigned step = 0; step < 5000U; ++step) {
    uint32_t expected = 0;
    if (__atomic_compare_exchange_n(&sm8750_gcc_vote_owner, &expected, kGccVoteTag, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return true;
    delayUs(10);
  }
  tlog("GCC vote word held by %#x for 50 ms: 0x52008 not written", sm8750_gcc_vote_owner);
  return false;
}
void gccVoteGive(bool held)
{
  if (!held) return;
  uint32_t expected = kGccVoteTag;
  __atomic_compare_exchange_n(&sm8750_gcc_vote_owner, &expected, 0U, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
}

// ----------------------------------------------------------------------------- platform guard (QEMU vs Y700)
bool isY700Platform(uint64_t *outCntFrq, uint64_t *outMainBase)
{
  uint64_t frq = 0;
  __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frq));
  uint64_t mainBase = 0;
  if (IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane)) {
    if (OSData *d = OSDynamicCast(OSData, chosen->getProperty("y700-main-base"))) {
      if (d->getLength() == sizeof(uint64_t)) memcpy(&mainBase, d->getBytesNoCopy(), sizeof(uint64_t));
    }
    chosen->release();
  }
  if (outCntFrq) *outCntFrq = frq;
  if (outMainBase) *outMainBase = mainBase;

  // Real Y700 Gen 4 (SM8750P): 19.2 MHz timer and high DRAM >= 0x800000000.
  // QEMU virt emulator: 62.5 MHz timer and low DRAM (< 0x100000000).
  return frq == kSm8750TimerHz && mainBase >= 0x800000000ULL;
}

// ----------------------------------------------------------------------------- Step 1: read-only probe
struct ProbeResult {
  bool     clocksOn = false;
  uint32_t se4Hz = 0;
  bool     geniRead = false;
  uint32_t qupHwVer = 0;
  uint32_t fwRev = 0;
  uint32_t proto = 0;
  uint32_t fifoDepth = 0;
  uint32_t fifoWidth = 0;
  int      fifoDisabled = 0;
  uint32_t geniStatus = 0;
  bool     geniActive = false;
  bool     rst98High = false;
  uint32_t irqEdges = 0;
  bool     irqHighInitial = false;
  bool     irqHighFinal = false;
};

uint32_t geniRdCb(void *ctx, uint32_t reg) { return rd32(uintptr_t(ctx) + reg); }
void geniWrCb(void *ctx, uint32_t reg, uint32_t val) { wr32(uintptr_t(ctx) + reg, val); }
void geniDelayCb(void *, unsigned us) { delayUs(us); }

uint32_t readSe4HzFromGcc(uintptr_t gccVa)
{
  const uint32_t dfs = rd32(gccVa + kSe4RcgOff + 0x14U);
  const bool dfsOn   = (dfs & 1u) != 0;
  const uint32_t cfg = rd32(gccVa + kSe4RcgOff + (dfsOn ? 0x1cU : 0x04U));
  const uint32_t m   = rd32(gccVa + kSe4RcgOff + (dfsOn ? 0x5cU : 0x08U));
  const uint32_t n   = rd32(gccVa + kSe4RcgOff + (dfsOn ? 0x9cU : 0x0cU));
  const uint32_t hz  = decodeSe4RcgHz(cfg, m, n);
  tlog("GCC SE4 RCG: dfs=%08x cfg=%08x m=%08x n=%08x -> %u Hz", dfs, cfg, m, n, hz);
  return hz;
}

bool cbcrsAllOn(uintptr_t gccVa, uint32_t outCbcr[5])
{
  bool ok = true;
  for (unsigned i = 0; i < 5; ++i) {
    outCbcr[i] = rd32(gccVa + kBranchCbcrs[i]);
    if (!cbcrIsOn(outCbcr[i])) ok = false;
  }
  return ok;
}

void logTlmmPin(const char *label, uint32_t gpio, uintptr_t va)
{
  const uint32_t ctl = rd32(va + 0);
  const uint32_t io  = rd32(va + 4);
  tlog("TLMM %s GPIO%u: ctl=%08x (func=%u pull=%u drv=%umA oe=%u) io=%08x (in=%u out=%u)",
       label, gpio, ctl, (ctl >> 2) & 0xfu, ctl & 3u, (((ctl >> 6) & 7u) + 1u) * 2u,
       (ctl >> 9) & 1u, io, io & 1u, (io >> 1) & 1u);
}

// Pure read-only probe: maps ONLY kIOMapReadOnly, writes ZERO registers anywhere.
enum WorkerState : int32_t {
  kWorkerIdle     = 0,
  kWorkerRunning  = 1,
  kWorkerStopping = 2,
};

ProbeResult runReadOnlyProbe(const volatile int32_t *stateFlag = nullptr)
{
  auto cancelled = [&]() {
    return stateFlag && __atomic_load_n(stateFlag, __ATOMIC_ACQUIRE) == kWorkerStopping;
  };
  ProbeResult res{};
  MmioRegion gcc, qup1, se4;
  MmioRegion pins[6];
  static constexpr uint32_t kPinNums[6] = {kPinMiso, kPinMosi, kPinClk, kPinCs, kPinIrq, kPinPanelRst};
  static constexpr const char *kPinNames[6] = {"SPI4_MISO", "SPI4_MOSI", "SPI4_CLK", "SPI4_CS", "TOUCH_IRQ", "PANEL_RST(RO)"};

  if (cancelled()) return res;

  if (!mapMmio(gcc, kGccBasePa, kGccBytes, true)) {
    tlog("probe done: failed (cannot map GCC 0x%llx read-only)", (unsigned long long)kGccBasePa);
    return res;
  }

  const uint32_t vote = rd32(gcc.va + kGccVoteOff);
  uint32_t cbcr[5] = {};
  res.clocksOn = cbcrsAllOn(gcc.va, cbcr);
  tlog("GCC QUP1/SE4: vote(0x52008)=%08x (want bits %08x) cbcr=[%08x %08x %08x %08x %08x] clocks=%s",
       vote, kGccVoteBits, cbcr[0], cbcr[1], cbcr[2], cbcr[3], cbcr[4], res.clocksOn ? "ON" : "OFF");
  res.se4Hz = readSe4HzFromGcc(gcc.va);

  for (unsigned i = 0; i < 6; ++i) {
    if (mapMmio(pins[i], kTlmmBasePa + uint64_t(kPinNums[i]) * kTlmmStride, kTlmmStride, true)) {
      logTlmmPin(kPinNames[i], kPinNums[i], pins[i].va);
    } else {
      tlog("TLMM %s GPIO%u: map failed", kPinNames[i], kPinNums[i]);
    }
  }

  if (pins[5].va) {
    const uint32_t io98 = rd32(pins[5].va + 4);
    res.rst98High = ((io98 & 1u) != 0) || ((io98 & 2u) != 0);
  }

  if (pins[4].va) {
    bool prev = (rd32(pins[4].va + 4) & 1u) != 0;
    res.irqHighInitial = prev;
    for (unsigned s = 0; s < 50; ++s) {
      if (cancelled()) break;
      IOSleep(1);
      const bool cur = (rd32(pins[4].va + 4) & 1u) != 0;
      if (cur != prev) {
        ++res.irqEdges;
        prev = cur;
      }
    }
    res.irqHighFinal = prev;
    tlog("TLMM TOUCH_IRQ GPIO162 50ms sample: initial=%s final=%s edges=%u",
         res.irqHighInitial ? "high" : "low", res.irqHighFinal ? "high" : "low", res.irqEdges);
  }

  if (cancelled()) {
    for (unsigned i = 0; i < 6; ++i) pins[i].release();
    gcc.release();
    return res;
  }

  // Re-check all 5 CBCRs immediately before touching GENI/QUP MMIO (50 ms elapsed above).
  // Unclocked GENI access can trigger an SError/external abort.
  res.clocksOn = cbcrsAllOn(gcc.va, cbcr);
  if (res.clocksOn &&
      mapMmio(qup1, kQup1BasePa, kQup1Bytes, true) &&
      mapMmio(se4, kSe4BasePa, kSe4Bytes, true)) {
    geni_spi probeSpi{};
    probeSpi.se.ctx      = reinterpret_cast<void *>(se4.va);
    probeSpi.se.rd       = geniRdCb;
    probeSpi.se.wr       = nullptr;  // guaranteed read-only
    probeSpi.se.delay_us = geniDelayCb;
    probeSpi.wrapper.ctx = reinterpret_cast<void *>(qup1.va);
    probeSpi.wrapper.rd  = geniRdCb;
    probeSpi.wrapper.wr  = nullptr;
    probeSpi.wrapper.delay_us = geniDelayCb;

    const int rc = geni_spi_read_info(&probeSpi);
    res.geniRead     = (rc == 0);
    res.qupHwVer     = probeSpi.info.qup_hw_version;
    res.fwRev        = probeSpi.info.fw_revision;
    res.proto        = probeSpi.info.protocol;
    res.fifoDepth    = probeSpi.info.tx_fifo_depth;
    res.fifoWidth    = probeSpi.info.fifo_width_bits;
    res.fifoDisabled = probeSpi.info.fifo_disabled;
    res.geniStatus   = probeSpi.info.geni_status;
    res.geniActive   = (probeSpi.info.geni_status & GENI_STATUS_ACTIVE) != 0u;
    tlog("GENI SPI4 (0xa90000): rc=%d qup=%08x fw=%08x proto=%u fifo=%ux%u fifo_dis=%d status=%08x",
         rc, res.qupHwVer, res.fwRev, res.proto, res.fifoDepth, res.fifoWidth,
         res.fifoDisabled, probeSpi.info.geni_status);
  } else if (!res.clocksOn) {
    tlog("GENI SPI4 (0xa90000): skipped read (QUP1/SE4 clocks OFF after Aloha handoff)");
  }

  const char *irqState = res.irqEdges > 0 ? "toggling" : (res.irqHighFinal ? "high" : "low");
  if (res.geniRead) {
    tlog("probe done: clocks=ON se4_hz=%u qup=%08x proto=%u fifo=%ux%u fifo_dis=%d rst98=%s irq162=%s edges=%u",
         res.se4Hz, res.qupHwVer, res.proto, res.fifoDepth, res.fifoWidth, res.fifoDisabled,
         res.rst98High ? "high" : "low", irqState, res.irqEdges);
  } else {
    tlog("probe done: clocks=%s se4_hz=%u qup=unclocked proto=- rst98=%s irq162=%s edges=%u",
         res.clocksOn ? "ON" : "OFF", res.se4Hz, res.rst98High ? "high" : "low", irqState, res.irqEdges);
  }

  for (unsigned i = 0; i < 6; ++i) pins[i].release();
  se4.release();
  qup1.release();
  gcc.release();
  return res;
}

// ----------------------------------------------------------------------------- Step 2 & 3 runtime state
enum class BusMode : uint8_t {
  None = 0,
  Geni = 1,
  Gpio = 2,
};

MmioRegion gGcc, gQup1, gSe4, gPin[5];
uint8_t gPinsModifiedMask = 0;
bool gGeniOwned = false;
bool gGeniActiveObserved = false;
uint32_t gAddedVoteBits = 0;
BusMode gBusMode = BusMode::None;
geni_spi gSpi{};
uint8_t gTxBuf[kNvtReportBytes + 8];
uint8_t gRxBuf[kNvtReportBytes + 8];
uint8_t gFwTxBuf[kNvtFwChunkLen + 4];
Y700TouchHID *gHidDev = nullptr;
IONotifier *gHidEventNotifier = nullptr;
HidButtonTracker gHidButtons{};
bool gHidLoggedFirstPress = false;
bool gHidLoggedFirstRelease = false;
uint64_t gHidReportErrs = 0;
bool gIrqEdgeArmed = false;
bool gIrqCfgWritten = false;
bool gIrqOwnershipConflict = false;
uint32_t gSavedIrqIntrCfg = 0;
NvtPageCache gPageCache{};
volatile int32_t gWorkerState = kWorkerIdle;
IOService *gActiveOwner = nullptr;

void logSpi4Pins(const char *tag)
{
  static constexpr uint32_t kPinNums[5] = {kPinMiso, kPinMosi, kPinClk, kPinCs, kPinIrq};
  static constexpr const char *kPinNames[5] = {"SPI4_MISO", "SPI4_MOSI", "SPI4_CLK", "SPI4_CS", "TOUCH_IRQ"};
  tlog("TLMM %s:", tag);
  for (unsigned i = 0; i < 5; ++i) {
    if (gPin[i].va) logTlmmPin(kPinNames[i], kPinNums[i], gPin[i].va);
  }
}

void logGeniRegs(const char *tag, uintptr_t seVa, uintptr_t qupVa, bool latchActive = false)
{
  const uint32_t qup = qupVa ? rd32(qupVa + QUPV3_HW_VER_REG) : 0u;
  const uint32_t fw  = rd32(seVa + GENI_FW_REVISION_RO);
  const uint32_t ifd = rd32(seVa + GENI_IF_DISABLE_RO);
  const uint32_t st  = rd32(seVa + SE_GENI_STATUS);
  const uint32_t hw0 = rd32(seVa + SE_HW_PARAM_0);
  const uint32_t hw1 = rd32(seVa + SE_HW_PARAM_1);
  if (latchActive && (st & GENI_STATUS_ACTIVE)) {
    gGeniActiveObserved = true;
    gSpi.wedged = 1;
  }
  tlog("GENI %s: qup=%08x fw=%08x(proto=%u) if_dis=%08x(fifo=%s) status=%08x hw0=%08x hw1=%08x",
       tag, qup, fw, (fw >> GENI_FW_PROTO_SHIFT) & 0xffu, ifd,
       (ifd & GENI_FIFO_IF_DISABLE) ? "DISABLED" : "enabled", st, hw0, hw1);
  tlog("GENI %s: m_cmd0=%08x m_irq=%08x s_irq=%08x m_irq_en=%08x se_irq_en=%08x dma_mode=%08x gsi_en=%08x",
       tag, rd32(seVa + SE_GENI_M_CMD0), rd32(seVa + SE_GENI_M_IRQ_STATUS),
       rd32(seVa + SE_GENI_S_IRQ_STATUS), rd32(seVa + SE_GENI_M_IRQ_EN),
       rd32(seVa + SE_IRQ_EN), rd32(seVa + SE_GENI_DMA_MODE_EN), rd32(seVa + SE_GSI_EVENT_EN));
  tlog("GENI %s: tx_fs=%08x rx_fs=%08x tx_wm=%08x rx_wm=%08x clk_cfg=%08x clk_sel=%08x delay=%08x trans_cfg=%08x",
       tag, rd32(seVa + SE_GENI_TX_FIFO_STATUS), rd32(seVa + SE_GENI_RX_FIFO_STATUS),
       rd32(seVa + SE_GENI_TX_WATERMARK_REG), rd32(seVa + SE_GENI_RX_WATERMARK_REG),
       rd32(seVa + GENI_SER_M_CLK_CFG), rd32(seVa + SE_GENI_CLK_SEL),
       rd32(seVa + SE_SPI_DELAY_COUNTERS), rd32(seVa + SE_SPI_TRANS_CFG));
}

void logGeniTimeoutSnap(const char *op, int rc, uint64_t elapsedMs)
{
  // Promote any pre-transfer wedge or currently active sequencer (even if snap_valid==0)
  // to the permanent global latch BEFORE returning.
  if (gSpi.wedged || (gSe4.va && (rd32(gSe4.va + SE_GENI_STATUS) & GENI_STATUS_ACTIVE))) {
    gGeniActiveObserved = true;
    gSpi.wedged = 1;
  }
  if (!gSpi.snap_valid) {
    tlog("GENI %s err rc=%d (%llu ms, no timeout snap, wedged=%d)",
         op, rc, (unsigned long long)elapsedMs, gSpi.wedged);
    return;
  }
  if ((gSpi.snap_status & GENI_STATUS_S_ACTIVE) ||
      (gSpi.snap_post_status & GENI_STATUS_ACTIVE)) {
    gGeniActiveObserved = true;
    gSpi.wedged = 1;
  }
  tlog("GENI %s fail rc=%d (%llu ms): m_irq=%08x s_irq=%08x m_cmd0=%08x status=%08x post_status=%08x if_dis=%08x",
       op, rc, (unsigned long long)elapsedMs,
       gSpi.snap_irq, gSpi.snap_s_irq, gSpi.snap_m_cmd0,
       gSpi.snap_status, gSpi.snap_post_status, gSpi.snap_if_disable);
  tlog("GENI %s snap: tx_fs=%08x rx_fs=%08x tx_wm=%08x rx_wm=%08x dma_mode=%08x gsi_en=%08x m_irq_en=%08x se_irq_en=%08x",
       op, gSpi.snap_txfs, gSpi.snap_rxfs, gSpi.snap_tx_wm, gSpi.snap_rx_wm,
       gSpi.snap_dma_mode, gSpi.snap_gsi_en, gSpi.snap_m_irq_en, gSpi.snap_se_irq_en);
  tlog("GENI %s snap: clk_cfg=%08x clk_sel=%08x delay=%08x trans_cfg=%08x dma_tx=%08x dma_rx=%08x dma_txin=%u dma_rxin=%u",
       op, gSpi.snap_clk_cfg, gSpi.snap_clk_sel, gSpi.snap_delay, gSpi.snap_trans_cfg,
       gSpi.snap_dma_tx, gSpi.snap_dma_rx, gSpi.snap_dma_txin, gSpi.snap_dma_rxin);
  tlog("TLMM %s snap: gpio48=%08x gpio49=%08x gpio50=%08x gpio51=%08x",
       op, gPin[0].va ? rd32(gPin[0].va) : 0u, gPin[1].va ? rd32(gPin[1].va) : 0u,
       gPin[2].va ? rd32(gPin[2].va) : 0u, gPin[3].va ? rd32(gPin[3].va) : 0u);
}

bool geniIsIdle(uintptr_t seVa)
{
  return (rd32(seVa + SE_GENI_STATUS) & GENI_STATUS_ACTIVE) == 0u;
}

void disarmTouchIrqEdgeLatch()
{
  if (!gIrqCfgWritten && !gIrqEdgeArmed) return;
  if (gPin[4].va) {
    const bool ok = disarmTouchIrqEdgeLatchOps(
        []() -> uint32_t { return rd32(gPin[4].va + kIrqIntrCfgOff); },
        [](uint32_t v) { wr32(gPin[4].va + kIrqIntrCfgOff, v); },
        [](uint32_t v) { wr32(gPin[4].va + kIrqIntrStatusOff, v); },
        gSavedIrqIntrCfg);
    if (!ok) {
      gIrqOwnershipConflict = true;
      tlog("cleanup: GPIO162 INTR_CFG was altered externally; skipped disarm write and GPIO162 parking");
    }
  }
  gIrqEdgeArmed = false;
  gIrqCfgWritten = false;
  gSavedIrqIntrCfg = 0;
}

IrqArmStatus armTouchIrqEdgeLatch()
{
  if (!gPin[4].va) return IrqArmStatus::Unavailable;
  uint32_t saved = 0;
  bool wroteCfg = false;
  const IrqArmStatus st = armTouchIrqEdgeLatchOps(
      []() -> uint32_t { return rd32(gPin[4].va + kIrqIntrCfgOff); },
      [&](uint32_t v) { wroteCfg = true; wr32(gPin[4].va + kIrqIntrCfgOff, v); },
      [](uint32_t v) { wr32(gPin[4].va + kIrqIntrStatusOff, v); },
      &saved);
  if (wroteCfg) {
    gPinsModifiedMask |= uint8_t(1u << 4);
    gSavedIrqIntrCfg = saved;
    gIrqCfgWritten = true;
  }
  if (st == IrqArmStatus::Armed) {
    gIrqEdgeArmed = true;
  } else if (st == IrqArmStatus::ExternalConflict) {
    gIrqEdgeArmed = false;
    gIrqOwnershipConflict = true;
    tlog("IRQ: GPIO162 external GIC/PDC routing conflict (intr_cfg=%08x); failing closed",
         rd32(gPin[4].va + kIrqIntrCfgOff));
  } else {
    gIrqEdgeArmed = false;
    gIrqCfgWritten = false;
    tlog("IRQ: GPIO162 TLMM edge-latch unavailable (intr_cfg=%08x); falling back to periodic poll",
         rd32(gPin[4].va + kIrqIntrCfgOff));
  }
  return st;
}

int takeTouchIrqEdge()
{
  if (!gIrqEdgeArmed || !gPin[4].va) return 0;
  return takeTouchIrqEdgeOps(
      []() -> uint32_t { return rd32(gPin[4].va + kIrqIntrCfgOff); },
      []() -> uint32_t { return rd32(gPin[4].va + kIrqIntrStatusOff); },
      [](uint32_t v) { wr32(gPin[4].va + kIrqIntrStatusOff, v); });
}

void cleanupBus()
{
  gPageCache.invalidate();
  disarmTouchIrqEdgeLatch();
  // Promote any existing gSpi.wedged to the permanently sticky global latch BEFORE bzero(&gSpi).
  if (gSpi.wedged) {
    gGeniActiveObserved = true;
  }
  // Step 1: Only touch GENI registers if this driver genuinely took ownership (geni_spi_init()==0),
  // never observed an active/wedged controller, and geni_spi_quiesce() verifies idle BEFORE writing.
  bool geniConfirmedIdle = false;
  const BusCleanupPlan prePlan = planBusCleanup(
      gGeniOwned, gSpi.wedged != 0, gGeniActiveObserved, false, gPinsModifiedMask, gAddedVoteBits != 0u);
  if (prePlan.quiesceGeni && gSe4.va) {
    if (geni_spi_quiesce(&gSpi) == 0) {
      geniConfirmedIdle = true;
    } else {
      gGeniActiveObserved = true;
      gSpi.wedged = 1;
      tlog("cleanup: GENI sequencer active or wedged (status=%08x wedged=%d); skipped/aborted quiesce",
           rd32(gSe4.va + SE_GENI_STATUS), gSpi.wedged);
    }
  } else if (!gGeniOwned && !gGeniActiveObserved && !gSpi.wedged && gSe4.va) {
    // GENI was previously quiesced (e.g. clean GPIO fallback) or never claimed after idle check:
    // verify clocks on and SE_GENI_STATUS positively idle (read-only); if active, latch permanently!
    uint32_t cbcr[5] = {};
    if (gGcc.va && cbcrsAllOn(gGcc.va, cbcr)) {
      if (geniIsIdle(gSe4.va)) {
        geniConfirmedIdle = true;
      } else {
        gGeniActiveObserved = true;
        gSpi.wedged = 1;
        tlog("cleanup: observed active GENI during unowned idle check (status=%08x); latching permanently",
             rd32(gSe4.va + SE_GENI_STATUS));
      }
    }
  }
  gGeniOwned = false;

  const uint8_t effectiveParkMask = filterParkPinMask(gPinsModifiedMask, gIrqOwnershipConflict);
  const BusCleanupPlan plan = planBusCleanup(
      false, gSpi.wedged != 0, gGeniActiveObserved, geniConfirmedIdle, effectiveParkMask, gAddedVoteBits != 0u);

  // Step 2: Park ONLY the individually modified TLMM pins into an electrically safe GPIO input state:
  //   - CS (GPIO 51) FIRST -> Hi-Z pull-up HIGH (func=0, OE=0, pull-up, out=1)
  //   - MOSI (49), CLK (50), MISO (48) -> GPIO input pull-down (func=0, OE=0, out=0)
  //   - IRQ (162) -> GPIO input pull-up (func=0, OE=0, out=0), EXCLUDED if IRQ ownership conflict!
  // Never pulls CS low, never leaves MOSI/CLK driving, never hands pins back to QUP,
  // and produces ZERO TLMM writes for untouched pins. Never touches GPIO 98.
  if (plan.parkPinMask) {
    const bool csHighOk = parkModifiedPinsOps(
        plan.parkPinMask,
        [](unsigned i) -> uint32_t { return gPin[i].va ? rd32(gPin[i].va) : 0u; },
        [](unsigned i) -> uint32_t { return gPin[i].va ? rd32(gPin[i].va + 4) : 0u; },
        [](unsigned i, uint32_t v) { if (gPin[i].va) wr32(gPin[i].va, v); },
        [](unsigned i, uint32_t v) { if (gPin[i].va) wr32(gPin[i].va + 4, v); });
    if (!csHighOk) {
      tlog("cleanup: WARNING CS (GPIO 51) did not read back Hi-Z HIGH (ctl=%08x io=%08x)",
           gPin[3].va ? rd32(gPin[3].va) : 0u, gPin[3].va ? rd32(gPin[3].va + 4) : 0u);
    }
  }
  gPinsModifiedMask = 0;
  gIrqOwnershipConflict = false;

  // Step 3: Release only the dedicated SE4 branch vote bit we ourselves added, and ONLY if GENI was
  // positively confirmed idle with no active/wedged controller ever observed.
  if (plan.releaseVote && gGcc.va) {
    const bool held = gccVoteTake();
    if (held) {
      const uint32_t v = rd32(gGcc.va + kGccVoteOff);
      wr32(gGcc.va + kGccVoteOff, v & ~gAddedVoteBits);
      gccVoteGive(held);
    }
  }
  gAddedVoteBits = 0;
  // NOTE: gGeniActiveObserved is PERMANENTLY STICKY once set and MUST NEVER be cleared here.

  for (unsigned i = 0; i < 5; ++i) gPin[i].release();
  gSe4.release();
  gQup1.release();
  gGcc.release();
  gBusMode = BusMode::None;
  bzero(&gSpi, sizeof gSpi);
}

bool touchHidEventServicePublished(void *, void *, IOService *service, IONotifier *)
{
  if (!service) return true;
  // Walk ancestors using retained copyParentEntry() references (never borrowed getProvider()
  // pointers) so concurrent detachment of unrelated services cannot cause a UAF.
  IORegistryEntry *cur = service->copyParentEntry(gIOServicePlane);
  for (unsigned depth = 0; cur && depth < 8U; ++depth) {
    if (OSDynamicCast(Y700TouchHID, cur)) {
      tlog("event service %s published on Y700 NT36536 Touch",
           service->getMetaClass()->getClassName());
      OSSafeReleaseNULL(cur);
      break;
    }
    IORegistryEntry *next = cur->copyParentEntry(gIOServicePlane);
    cur->release();
    cur = next;
  }
  OSSafeReleaseNULL(cur);
  return true;
}

void cleanupHid(IOService *owner)
{
  if (gHidEventNotifier) {
    gHidEventNotifier->remove();
    gHidEventNotifier = nullptr;
  }
  if (gHidDev) {
    gHidDev->terminate();
    if (owner) gHidDev->detach(owner);
    OSSafeReleaseNULL(gHidDev);
  }
  gHidButtons.reset();
  gHidLoggedFirstPress = false;
  gHidLoggedFirstRelease = false;
  gHidReportErrs = 0;
}

bool publishHid(IOService *owner)
{
  cleanupHid(owner);
  Y700TouchHID *hid = OSTypeAlloc(Y700TouchHID);
  if (!hid || !hid->init(nullptr)) {
    OSSafeReleaseNULL(hid);
    tlog("Y700TouchHID init failed; continuing in coordinate-log-only mode");
    return false;
  }
  hid->setProperty(kIOHIDBuiltInKey, true);
  if (!hid->attach(owner)) {
    OSSafeReleaseNULL(hid);
    tlog("Y700TouchHID attach failed; continuing in coordinate-log-only mode");
    return false;
  }
  if (!hid->start(owner)) {
    hid->detach(owner);
    OSSafeReleaseNULL(hid);
    tlog("Y700TouchHID start failed; continuing in coordinate-log-only mode");
    return false;
  }
  gHidDev = hid;
  if (OSDictionary *matching = IOService::serviceMatching("IOHIDEventService")) {
    gHidEventNotifier = IOService::addMatchingNotification(
        gIOFirstPublishNotification, matching, touchHidEventServicePublished, nullptr, nullptr);
    matching->release();
  }
  tlog("published Y700TouchHID absolute pointer (VID 0x%04x PID 0x%04x Built-In=true)",
       kHidVendorId, kHidProductId);
  return true;
}

bool stopRequested()
{
  return __atomic_load_n(&gWorkerState, __ATOMIC_ACQUIRE) == kWorkerStopping;
}

// ----------------------------------------------------------------------------- GPIO bit-bang SPI fallback (TLMM only)
// Ported from:
//   - onepluspad-2pro-macos@403128f:drivers/board/erhai/touch/Nt36536.cpp (Mode 0 GPIO SPI & bus level sampling)
//   - UniXNU-native:package/PianoTouch/PianoTouch.cpp (pinsToGpio safe bring-up sequence)
// Uses ONLY TLMM gpio48..51 (MISO/MOSI/CLK/CS); zero PMIC/SMMU/GPIO98 access.
struct GpioSpiTrace {
  unsigned seenHigh = 0;
  unsigned seenLow = 0;
  unsigned mismatched = 0;
};

void gpioSetOut(unsigned idx, bool high)
{
  wr32(gPin[idx].va + 4, high ? 2u : 0u);
}

bool gpioReadIn(unsigned idx)
{
  return (rd32(gPin[idx].va + 4) & 1u) != 0;
}

void gpioSampleBus(GpioSpiTrace *tr, unsigned expectedOutputs)
{
  if (!tr) return;
  unsigned levels = 0;
  for (unsigned n = 0; n < 4; ++n) {
    if (gpioReadIn(n)) levels |= (1u << n);
  }
  tr->seenHigh |= levels;
  tr->seenLow |= (~levels) & 0xfu;
  tr->mismatched |= (levels ^ expectedOutputs) & 0xeu;  // MOSI(1), CLK(2), CS(3)
}

bool muxPinsToQupSpi4()
{
  // Refuse BEFORE writing any pin if GPIO162 has an external GIC/PDC IRQ owner.
  if (gPin[4].va && hasExternalTouchIrqOwner(rd32(gPin[4].va + kIrqIntrCfgOff))) {
    gIrqOwnershipConflict = true;
    tlog("TLMM qup1_se4 mux refused: GPIO162 external GIC/PDC routing active (intr_cfg=%08x)",
         rd32(gPin[4].va + kIrqIntrCfgOff));
    return false;
  }
  // Per y700-live.dtb qup-spi4-data-clk-state & qup-spi4-cs-state:
  // Establish & verify CS (GPIO 51) HIGH FIRST, then mux MISO/MOSI/CLK/IRQ stopping immediately
  // on any readback mismatch, then re-verify GENI idle BEFORE handing CS over to QUP LAST.
  // NEVER writes GPIO 98 (shared panel/TDDI reset).
  bool geniBusy = false;
  const bool ok = muxPinsToQupSpi4Ops(
      [](unsigned idx) -> uint32_t { return rd32(gPin[idx].va); },
      [](unsigned idx) -> uint32_t { return rd32(gPin[idx].va + 4); },
      [](unsigned idx, uint32_t v) { wr32(gPin[idx].va, v); },
      [](unsigned idx, uint32_t v) { wr32(gPin[idx].va + 4, v); },
      []() -> bool { return !gGeniActiveObserved && !gSpi.wedged && gSe4.va && geniIsIdle(gSe4.va); },
      &gPinsModifiedMask,
      &geniBusy);
  if (geniBusy) {
    gGeniActiveObserved = true;
    gSpi.wedged = 1;
  }
  logSpi4Pins("after qup1_se4 mux");
  if (!ok) {
    tlog("TLMM qup1_se4 mux failed (geniBusy=%u)", geniBusy ? 1u : 0u);
  }
  return ok;
}

bool muxPinsToGpioSpi()
{
  // Refuse BEFORE writing any pin if GPIO162 has an external GIC/PDC IRQ owner.
  if (gPin[4].va && hasExternalTouchIrqOwner(rd32(gPin[4].va + kIrqIntrCfgOff))) {
    gIrqOwnershipConflict = true;
    tlog("TLMM gpio-spi mux refused: GPIO162 external GIC/PDC routing active (intr_cfg=%08x)",
         rd32(gPin[4].va + kIrqIntrCfgOff));
    return false;
  }
  // Establish and verify CS (GPIO 51) HIGH FIRST before modifying MISO/MOSI/CLK/IRQ.
  // Records modified pins individually in gPinsModifiedMask so CS failure produces ZERO
  // writes to MISO/MOSI/CLK/IRQ during both mux and cleanup. NEVER writes GPIO 98.
  const bool ok = muxPinsToGpioSpiOps(
      [](unsigned idx) -> uint32_t { return rd32(gPin[idx].va); },
      [](unsigned idx) -> uint32_t { return rd32(gPin[idx].va + 4); },
      [](unsigned idx, uint32_t v) { wr32(gPin[idx].va, v); },
      [](unsigned idx, uint32_t v) { wr32(gPin[idx].va + 4, v); },
      &gPinsModifiedMask);
  logSpi4Pins("after gpio-spi mux");
  if (!ok) tlog("TLMM gpio-spi pin readback or CS-high check failed");
  return ok;
}

int gpioSpiTransfer(const uint8_t *tx, uint8_t *rx, size_t len, GpioSpiTrace *tr)
{
  if (!len || (!tx && !rx)) return GENI_ERR_PARAM;
  if (!gSpiHalfCycleTicks) initSpiTiming();
  // Mode 0 (CPOL=0, CPHA=0), 500 ns half-cycle (~1 MHz effective with dsb sy):
  // matches Ref A Nt36536.cpp halfCycleNs=500, well inside NT36536 10 MHz limit.
  const uint64_t halfTicks = gSpiHalfCycleTicks;
  gpioSetOut(3, false);  // CS assert (low)
  spinTicks(gSpiCsLeadTicks);
  for (size_t idx = 0; idx < len; ++idx) {
    uint8_t outByte = tx ? tx[idx] : 0u;
    uint8_t inByte = 0;
    for (unsigned bit = 0; bit < 8; ++bit) {
      const bool mosiHigh = (outByte & 0x80u) != 0;
      gpioSetOut(1, mosiHigh);
      spinTicks(halfTicks);
      if (tr) gpioSampleBus(tr, mosiHigh ? 2u : 0u);  // CS=0, CLK=0, MOSI=mosiHigh
      gpioSetOut(2, true);  // rising edge: slave samples MOSI, master samples MISO
      spinTicks(halfTicks);
      if (tr) gpioSampleBus(tr, mosiHigh ? 6u : 4u);  // CS=0, CLK=1, MOSI=mosiHigh
      inByte = uint8_t((inByte << 1) | (gpioReadIn(0) ? 1u : 0u));
      gpioSetOut(2, false);
      outByte = uint8_t(outByte << 1);
    }
    if (rx) rx[idx] = inByte;
  }
  spinTicks(halfTicks);
  gpioSetOut(3, true);  // CS deassert (high)
  spinTicks(gSpiCsLeadTicks);
  if (tr && tr->mismatched) return GENI_ERR_IO;
  return 0;
}

bool runGeniLoopback()
{
  static constexpr uint8_t kPat[4] = {0xa5u, 0x5au, 0x3cu, 0xc3u};
  uint8_t rx[4] = {};
  int rc = geni_spi_setup(&gSpi, GENI_SPI_LOOP, 0U);
  if (rc) {
    tlog("bus: GENI loopback setup failed rc=%d", rc);
    return false;
  }
  const uint64_t t0 = nowMs();
  rc = geni_spi_transfer(&gSpi, kPat, rx, sizeof kPat, 0);
  const uint64_t dt = nowMs() - t0;
  if (rc != 0) {
    logGeniTimeoutSnap("loopback", rc, dt);
    // Latch BOTH gGeniActiveObserved AND gSpi.wedged immediately so a transient active state
    // cannot be lost if the sequencer later turns idle before retry, fallback, or cleanup.
    if (gSpi.wedged || !geniIsIdle(gSe4.va)) {
      gSpi.wedged = 1;
      gGeniActiveObserved = true;
    } else if (geni_spi_setup(&gSpi, 0U, 0U) != 0) {
      gSpi.wedged = 1;
      gGeniActiveObserved = true;
    }
    return false;
  }
  const int tearRc = geni_spi_setup(&gSpi, 0U /* Mode 0, loopback off */, 0U);
  if (tearRc != 0) {
    gSpi.wedged = 1;
    gGeniActiveObserved = true;
    tlog("bus: GENI loopback teardown failed rc=%d (wedged=%d status=%08x)",
         tearRc, gSpi.wedged, rd32(gSe4.va + SE_GENI_STATUS));
    return false;
  }
  const bool match = memcmp(kPat, rx, sizeof kPat) == 0;
  tlog("bus: GENI loopback %s (%llu ms) tx=%02x%02x%02x%02x rx=%02x%02x%02x%02x",
       match ? "PASS" : "MISMATCH", (unsigned long long)dt,
       kPat[0], kPat[1], kPat[2], kPat[3], rx[0], rx[1], rx[2], rx[3]);
  return match;
}

// Read-only fail-closed check used by forced GPIO mode (y700-touch-bus=2) to verify GENI
// cannot be actively driving SPI4 without requiring RW GENI/GCC mappings.
bool geniNotActiveReadOnly()
{
  MmioRegion gccRo, se4Ro;
  uint32_t cbcr[5] = {};
  const bool gccMapped = mapMmio(gccRo, kGccBasePa, kGccBytes, true);
  if (gccMapped) {
    for (unsigned i = 0; i < 5; ++i) cbcr[i] = rd32(gccRo.va + kBranchCbcrs[i]);
    gccRo.release();
  }
  const QupClockState clkState = gccMapped ? classifyQup1Se4Clocks(cbcr) : QupClockState::Ambiguous;
  bool se4Mapped = false;
  uint32_t se4Status = 0u;
  if (gccMapped && clkState == QupClockState::AllOn) {
    se4Mapped = mapMmio(se4Ro, kSe4BasePa, kSe4Bytes, true);
    if (se4Mapped) {
      se4Status = rd32(se4Ro.va + SE_GENI_STATUS);
      se4Ro.release();
    }
  }
  if (!forcedGpioTakeoverAllowed(gccMapped, cbcr, se4Mapped, se4Status, GENI_STATUS_ACTIVE)) {
    gGeniActiveObserved = true;
    tlog("bus: refusing forced GPIO SPI takeover (gcc=%u clk=%u se4=%u status=%08x cbcr=[%08x %08x %08x %08x %08x])",
         gccMapped ? 1u : 0u, unsigned(clkState), se4Mapped ? 1u : 0u, se4Status,
         cbcr[0], cbcr[1], cbcr[2], cbcr[3], cbcr[4]);
    return false;
  }
  return true;
}

bool setupSpi4Bus()
{
  // Once active GENI has EVER been observed (including during read-only probe or a prior run),
  // permanently refuse bus takeover with ZERO MMIO writes.
  if (gGeniActiveObserved) {
    tlog("bus: active GENI was previously observed; permanently refusing bus takeover");
    return false;
  }
  cleanupBus();
  if (stopRequested()) return false;
  initSpiTiming();

  static constexpr uint32_t kPins[5] = {kPinMiso, kPinMosi, kPinClk, kPinCs, kPinIrq};
  for (unsigned i = 0; i < 5; ++i) {
    if (!mapMmio(gPin[i], kTlmmBasePa + uint64_t(kPins[i]) * kTlmmStride, kTlmmStride, false)) {
      tlog("bus: failed to map TLMM GPIO%u", kPins[i]);
      cleanupBus();
      return false;
    }
  }
  if (stopRequested()) {
    cleanupBus();
    return false;
  }

  // Fail closed with ZERO pin/GCC/GENI writes if GPIO162 already has an external GIC/PDC IRQ owner.
  if (hasExternalTouchIrqOwner(rd32(gPin[4].va + kIrqIntrCfgOff))) {
    gIrqOwnershipConflict = true;
    tlog("bus: GPIO162 already has external GIC/PDC IRQ routing active (intr_cfg=%08x); failing closed with zero writes",
         rd32(gPin[4].va + kIrqIntrCfgOff));
    cleanupBus();
    return false;
  }

  // Forced GPIO bit-bang SPI (y700-touch-bus=2): TLMM-only path; does not require GENI/GCC RW.
  if (gArgs.bus == 2ULL) {
    if (!geniNotActiveReadOnly()) {
      cleanupBus();
      return false;
    }
    if (!muxPinsToGpioSpi()) {
      cleanupBus();
      return false;
    }
    gBusMode = BusMode::Gpio;
    tlog("bus: GPIO bit-bang SPI4 ready (forced via y700-touch-bus=2)");
    return true;
  }

  if (!mapMmio(gGcc,  kGccBasePa,  kGccBytes,  false) ||
      !mapMmio(gQup1, kQup1BasePa, kQup1Bytes, false) ||
      !mapMmio(gSe4,  kSe4BasePa,  kSe4Bytes,  false)) {
    tlog("bus: failed to map GCC/QUP1/SE4");
    cleanupBus();
    return false;
  }

  // Enable QUP1 wrapper + SE4 clocks in GCC vote 0x52008 (monotonically set bits only; never touches PMIC).
  // Record only the dedicated SE4 branch bit (bit 26) if we added it so cleanup can release it safely.
  const bool voteHeld = gccVoteTake();
  if (!voteHeld) {
    tlog("bus: the GCC vote word is held elsewhere; touch gives up the bus");
    cleanupBus();
    return false;
  }
  const uint32_t vBefore = rd32(gGcc.va + kGccVoteOff);
  if ((vBefore & kGccVoteBits) != kGccVoteBits) {
    if (!(vBefore & (1u << 26))) gAddedVoteBits = (1u << 26);
    wr32(gGcc.va + kGccVoteOff, vBefore | kGccVoteBits);
  }
  gccVoteGive(voteHeld);
  uint32_t cbcr[5] = {};
  bool clkOk = false;
  for (unsigned tries = 0; tries < 200; ++tries) {
    if (stopRequested()) {
      cleanupBus();
      return false;
    }
    if (cbcrsAllOn(gGcc.va, cbcr)) {
      clkOk = true;
      break;
    }
    delayUs(20);
  }
  if (!clkOk) {
    tlog("bus: QUP1/SE4 clocks stayed off (vote=%08x->%08x cbcr=[%08x %08x %08x %08x %08x])",
         vBefore, rd32(gGcc.va + kGccVoteOff), cbcr[0], cbcr[1], cbcr[2], cbcr[3], cbcr[4]);
    cleanupBus();
    return false;
  }
  if (stopRequested()) {
    cleanupBus();
    return false;
  }

  logGeniRegs("pre-init", gSe4.va, gQup1.va, true);

  // Fail closed if a foreign command is already active on SE4 (including during pre-init snapshot);
  // NEVER take over pins from an active GENI engine.
  const uint32_t preSt    = rd32(gSe4.va + SE_GENI_STATUS);
  const uint32_t preIfDis = rd32(gSe4.va + GENI_IF_DISABLE_RO);
  const uint32_t preFwRev = rd32(gSe4.va + GENI_FW_REVISION_RO);
  const uint32_t rechkSt  = rd32(gSe4.va + SE_GENI_STATUS);
  const uint32_t fwProto  = geniFwProtocol(preFwRev);

  // Narrow pre-ownership exception: when SE4 is confirmed SPI (proto=1) with fifo_dis=1 in
  // auto mode (y700-touch-bus=0) and positively idle on BOTH status reads, skip the ~1.4 s GENI
  // loopback timeout and go directly to CS-first GPIO SPI (revalidating GENI idle before & after mux).
  // Any active observation on EITHER read latches gGeniActiveObserved + gSpi.wedged and aborts immediately.
  const FifoFastPathDecision fp = evaluateFifoDisabledFastPath(
      gArgs.bus == 0ULL, (preIfDis & GENI_FIFO_IF_DISABLE) != 0u, fwProto,
      gGeniActiveObserved, preSt, rechkSt, GENI_STATUS_ACTIVE);
  if (fp == FifoFastPathDecision::AbortActive) {
    gGeniActiveObserved = true;
    gSpi.wedged = 1;
    tlog("bus: GENI engine already active before init (pre=%08x recheck=%08x); failing closed (no GPIO takeover)",
         preSt, rechkSt);
    cleanupBus();
    return false;
  }
  if (fp == FifoFastPathDecision::TakeGpio) {
    tlog("bus: GENI SPI4 reports fifo_dis=1 proto=%u (status=%08x); skipping loopback timeout and switching directly to GPIO bit-bang SPI on TLMM gpio48..51",
         fwProto, rechkSt);
    if (stopRequested()) {
      cleanupBus();
      return false;
    }
    if (!geniIsIdle(gSe4.va)) {
      gGeniActiveObserved = true;
      gSpi.wedged = 1;
      tlog("bus: GENI became active right before fifo_dis GPIO mux (status=%08x); failing closed",
           rd32(gSe4.va + SE_GENI_STATUS));
      cleanupBus();
      return false;
    }
    if (!muxPinsToGpioSpi()) {
      cleanupBus();
      return false;
    }
    if (!geniIsIdle(gSe4.va)) {
      gGeniActiveObserved = true;
      gSpi.wedged = 1;
      tlog("bus: GENI became active during fifo_dis GPIO mux (status=%08x); parking pins and failing closed",
           rd32(gSe4.va + SE_GENI_STATUS));
      cleanupBus();
      return false;
    }
    gBusMode = BusMode::Gpio;
    return true;
  }

  uint32_t seHz = readSe4HzFromGcc(gGcc.va);
  if (!seHz) seHz = 19200000U;
  const uint32_t targetHz = uint32_t(gArgs.spiHz) < seHz ? uint32_t(gArgs.spiHz) : seHz;

  // Try GENI SPI4 FIFO mode (optionally trying SE_IRQ_EN off then on, matching UniXNU-native PianoTouch).
  bool geniReady = false;
  bool geniWedged = false;
  const unsigned passes = (gArgs.seirq == 0ULL && gArgs.loopback == 1ULL) ? 2U : 1U;
  for (unsigned pass = 0; pass < passes; ++pass) {
    if (stopRequested()) {
      cleanupBus();
      return false;
    }
    const bool irqOn = (gArgs.seirq == 2ULL) || (gArgs.seirq == 0ULL && pass == 1U);
    if (pass > 0) {
      if (gGeniActiveObserved || gSpi.wedged || !geniIsIdle(gSe4.va)) {
        geniWedged = true;
        gSpi.wedged = 1;
        gGeniActiveObserved = true;
        tlog("bus: GENI stays busy or active was observed after failed loopback (status=%08x); failing closed",
             rd32(gSe4.va + SE_GENI_STATUS));
        break;
      }
      tlog("bus: retrying GENI SPI4 with SE_IRQ_EN left enabled (poll_only=2)");
    }

    // P1-A: Isolate and hold CS (GPIO 51) as GPIO output HIGH BEFORE every GENI init/loopback pass
    // so GENI DEMUX/loopback configuration can never glitch CS low onto the touchscreen.
    if (!ensureCsHighBeforeGeniOps(
            [](unsigned idx) -> uint32_t { return rd32(gPin[idx].va); },
            [](unsigned idx) -> uint32_t { return rd32(gPin[idx].va + 4); },
            [](unsigned idx, uint32_t v) { wr32(gPin[idx].va, v); },
            [](unsigned idx, uint32_t v) { wr32(gPin[idx].va + 4, v); },
            &gPinsModifiedMask)) {
      tlog("bus: failed to isolate CS (GPIO 51) HIGH before GENI pass %u; failing closed", pass);
      cleanupBus();
      return false;
    }

    gGeniOwned = false;
    bzero(&gSpi, sizeof gSpi);
    gSpi.se.ctx              = reinterpret_cast<void *>(gSe4.va);
    gSpi.se.rd               = geniRdCb;
    gSpi.se.wr               = geniWrCb;
    gSpi.se.delay_us         = geniDelayCb;
    gSpi.wrapper.ctx         = reinterpret_cast<void *>(gQup1.va);
    gSpi.wrapper.rd          = geniRdCb;
    gSpi.wrapper.wr          = geniWrCb;
    gSpi.wrapper.delay_us    = geniDelayCb;
    gSpi.allow_fifo_disabled = 1;
    gSpi.poll_only           = irqOn ? 2 : 1;
    gSpi.poll_limit          = 50000U;  // 50 ms at 1 us/iter

    // Only mark gGeniOwned AFTER geni_spi_init() actually accepts ownership (rc == 0).
    // If geni_spi_init() refuses an active controller, cleanup MUST NOT write any GENI register.
    int rc = geni_spi_init(&gSpi);
    if (gSpi.wedged) gGeniActiveObserved = true;
    if (rc == 0) {
      gGeniOwned = true;
      rc = geni_spi_setup(&gSpi, 0U /* Mode 0 */, 0U /* CS 0 */);
      if (gSpi.wedged) gGeniActiveObserved = true;
    }
    if (!rc) {
      rc = geni_spi_set_clock(&gSpi, targetHz, seHz, 0U);
      if (gSpi.wedged) gGeniActiveObserved = true;
    }
    logGeniRegs(irqOn ? "post-init(irq-on)" : "post-init(irq-off)", gSe4.va, gQup1.va, true);
    if (rc || gGeniActiveObserved || gSpi.wedged) {
      tlog("bus: geni_spi_init/setup/clock failed or active observed rc=%d activeObs=%u wedged=%d proto=%u fifo_dis=%d depth=%u width=%u",
           rc, gGeniActiveObserved ? 1u : 0u, gSpi.wedged, gSpi.info.protocol, gSpi.info.fifo_disabled,
           gSpi.info.tx_fifo_depth, gSpi.info.fifo_width_bits);
      if (gGeniActiveObserved || gSpi.wedged || !geniIsIdle(gSe4.va)) {
        geniWedged = true;
        gSpi.wedged = 1;
        gGeniActiveObserved = true;
      }
      break;
    }

    if (gArgs.loopback == 0ULL || runGeniLoopback()) {
      geniReady = true;
      break;
    }
    if (gGeniActiveObserved || gSpi.wedged || !geniIsIdle(gSe4.va)) {
      geniWedged = true;
      gSpi.wedged = 1;
      gGeniActiveObserved = true;
      break;
    }
  }

  if (geniReady) {
    if (!muxPinsToQupSpi4()) {
      cleanupBus();
      return false;
    }
    gBusMode = BusMode::Geni;
    tlog("bus: GENI SPI4 ready (qup=%08x fw=%08x fifo_dis=%d depth=%u seHz=%u speed=%u poll_only=%d)",
         gSpi.info.qup_hw_version, gSpi.info.fw_revision, gSpi.info.fifo_disabled,
         gSpi.info.tx_fifo_depth, seHz, gSpi.cur_speed_hz, gSpi.poll_only);
    return true;
  }

  if (gArgs.bus == 1ULL) {
    tlog("bus: GENI SPI4 failed and GPIO fallback disabled (y700-touch-bus=1)");
    cleanupBus();
    return false;
  }

  // Once GENI activity/wedge was observed or ownership was never established, NEVER take over GPIO.
  // Only call geni_spi_quiesce() when we own GENI and never observed activity/wedge.
  const bool quiesceOk = (!gGeniActiveObserved && !geniWedged && !gSpi.wedged && gGeniOwned) &&
                         (geni_spi_quiesce(&gSpi) == 0);
  if (!canFallbackToGpio(true, gGeniActiveObserved, geniWedged || gSpi.wedged != 0, gGeniOwned, quiesceOk)) {
    gGeniActiveObserved = true;
    tlog("bus: GENI active/unowned or failed to quiesce (owned=%u activeObs=%u wedged=%d status=%08x); failing closed (refusing GPIO takeover)",
         gGeniOwned ? 1u : 0u, gGeniActiveObserved ? 1u : 0u, gSpi.wedged, rd32(gSe4.va + SE_GENI_STATUS));
    cleanupBus();
    return false;
  }
  gGeniOwned = false;

  tlog("bus: GENI SPI4 FIFO unusable (fifo_dis=%d); quiesced GENI and falling back to GPIO bit-bang SPI on TLMM gpio48..51",
       gSpi.info.fifo_disabled);
  if (!muxPinsToGpioSpi()) {
    cleanupBus();
    return false;
  }
  gBusMode = BusMode::Gpio;
  return true;
}

// ----------------------------------------------------------------------------- NT36536 SPI helpers (SRAM-only)
// Every NT36536 write is strictly gated by nt36536WriteAddrAllowed() before SPI I/O:
// ONLY volatile ILM/DLM SRAM and the 13 SRAM-boot registers are writable; ZERO flash paths exist.
int spiXfer(const char *op, const uint8_t *tx, uint8_t *rx, size_t len, GpioSpiTrace *tr = nullptr, bool verbose = true)
{
  if (gBusMode == BusMode::Gpio) {
    return gpioSpiTransfer(tx, rx, len, tr);
  }
  const uint64_t t0 = nowMs();
  const int rc = geni_spi_transfer(&gSpi, tx, rx, len, 0);
  if (rc != 0 && verbose) {
    logGeniTimeoutSnap(op, rc, nowMs() - t0);
  }
  return rc;
}

int nvtSetPage(uint32_t addr, bool verbose = true)
{
  gPageCache.invalidate();
  const uint8_t tx[3] = {
      0xffU,
      uint8_t((addr >> 15) & 0xffu),
      uint8_t((addr >> 7) & 0xffu),
  };
  return spiXfer("set_page", tx, nullptr, sizeof tx, nullptr, verbose);
}

int nvtWriteChecked(uint32_t addr, const uint8_t *data, size_t len, bool selectPage = true, bool verbose = true)
{
  if (!data || !len || len > kNvtFwChunkLen) return GENI_ERR_PARAM;
  if (!nt36536WriteAddrAllowed(addr, len, data)) {
    tlog("SAFETY: blocked disallowed NT36536 write addr=0x%06x len=%zu", addr, len);
    return GENI_ERR_PARAM;
  }
  if (selectPage) {
    const int rc = nvtSetPage(addr, verbose);
    if (rc) return rc;
  }
  gFwTxBuf[0] = uint8_t((addr & 0x7fu) | 0x80u);  // bit 7 = 1 -> write
  memcpy(gFwTxBuf + 1, data, len);
  return spiXfer("write_sram", gFwTxBuf, nullptr, len + 1u, nullptr, verbose);
}

int nvtReadWindowEx(uint32_t addr, uint8_t *out, size_t len, bool selectPage = true,
                    GpioSpiTrace *tr = nullptr, bool verbose = true)
{
  if (!out || !len || len > kNvtReportBytes) return -1;
  if (selectPage) {
    const int rc = nvtSetPage(addr, verbose);
    if (rc) return rc;
  }
  bzero(gTxBuf, len + 2);
  bzero(gRxBuf, len + 2);
  gTxBuf[0] = uint8_t(addr & 0x7fu);  // bit 7 = 0 -> read
  const int rc = spiXfer("read_win", gTxBuf, gRxBuf, len + 2, tr, verbose);
  if (rc) return rc;
  memcpy(out, gRxBuf + 2, len);
  return 0;
}

int nvtReadWindow(uint32_t addr, uint8_t *out, size_t len, GpioSpiTrace *tr = nullptr, bool verbose = true)
{
  return nvtReadWindowEx(addr, out, len, true, tr, verbose);
}

int nvtReadEventFrame(uint8_t *out, size_t len, bool verbose = true)
{
  const bool needPage = gPageCache.needsSelect(kNvtEventBuf);
  const int rc = nvtReadWindowEx(kNvtEventBuf, out, len, needPage, nullptr, verbose);
  if (rc == 0) {
    gPageCache.markSelected(kNvtEventBuf);
  } else {
    gPageCache.invalidate();
  }
  return rc;
}

bool sleepInterruptibleMs(unsigned totalMs)
{
  unsigned rem = totalMs;
  while (rem > 0u) {
    if (stopRequested()) return false;
    const unsigned slice = rem > 10u ? 10u : rem;
    IOSleep(slice);
    rem -= slice;
  }
  return !stopRequested();
}

// Ported from:
//   - 5aaee9/tb322fc-unixnu-macos@8341b1c:package/Tb322fcTouch/Tb322fcTouch.cpp
//   - yzddmr6/onepluspad-2pro-macos@403128f:drivers/board/erhai/touch/Nt36536.cpp
// Uploads the build-time SHA-256 verified NT36536 firmware strictly to volatile ILM/DLM SRAM.
bool uploadSramFirmware(const char *reason)
{
  gPageCache.invalidate();
  const char *busName = (gBusMode == BusMode::Gpio) ? "GPIO-SPI" : "GENI-SPI4";
  if (y700_nt36536_fw_len != kNvtFwExpectedBytes) {
    tlog("fw (%s): unexpected embedded firmware length %u (expected %u)",
         busName, y700_nt36536_fw_len, kNvtFwExpectedBytes);
    return false;
  }
  tlog("fw (%s): starting NT36536 SRAM-only upload (%s, bytes=%u, sha256=%02x%02x%02x%02x..%02x%02x)",
       busName, reason, y700_nt36536_fw_len,
       y700_nt36536_fw_sha256[0], y700_nt36536_fw_sha256[1],
       y700_nt36536_fw_sha256[2], y700_nt36536_fw_sha256[3],
       y700_nt36536_fw_sha256[30], y700_nt36536_fw_sha256[31]);

  for (unsigned attempt = 1u; attempt <= 3u; ++attempt) {
    if (stopRequested()) {
      tlog("fw (%s): upload cancelled before attempt %u/3", busName, attempt);
      return false;
    }
    const uint64_t t0 = nowMs();
    tlog("fw (%s): SRAM upload attempt %u/3", busName, attempt);
    const NvtUploadResult ur = nt36536UploadSramOps(
        y700_nt36536_fw_data, y700_nt36536_fw_len,
        [](uint32_t addr, const uint8_t *data, size_t len, bool selPage) -> int {
          return nvtWriteChecked(addr, data, len, selPage, true);
        },
        [](uint32_t addr, uint8_t *out, size_t len, bool selPage) -> int {
          return nvtReadWindowEx(addr, out, len, selPage, nullptr, true);
        },
        [](unsigned ms) { IOSleep(ms); },
        []() { return stopRequested(); });
    const uint64_t dt = nowMs() - t0;

    if (ur.ok) {
      tlog("fw (%s): SRAM upload OK in %llu ms (parts=%u bytes=%u cascade=%u strap=%02x reset=%02x)",
           busName, (unsigned long long)dt, ur.numParts, ur.totalBytes,
           ur.cascade ? 1u : 0u, ur.cascStrap, ur.resetState[0]);
      tlog("fw (%s): FW_INFO (0x%06x) ver=%02x.%02x proto=%02x pid=%04x sum=ok (%u-bit coords)",
           busName, kNvtEventBuf + kNvtFwInfoOff,
           ur.fwInfo.ver, ur.fwInfo.sub, ur.fwInfo.proto, ur.fwInfo.pid,
           ur.fwInfo.wide ? 16u : 12u);
      return true;
    }

    tlog("fw (%s): attempt %u/3 failed at stage=%s rc=%d (%llu ms, parts=%u wrote=%u strap=%02x auto=%02x rst=%02x ver=%02x/%02x pid=%04x)",
         busName, attempt, ur.stage, ur.lastRc, (unsigned long long)dt,
         ur.numParts, ur.totalBytes, ur.cascStrap, ur.autoCopyVal, ur.resetState[0],
         ur.fwInfo.ver, ur.fwInfo.verComp, ur.fwInfo.pid);

    if (stopRequested()) return false;
    if (gBusMode == BusMode::Geni && (gSpi.wedged || gGeniActiveObserved)) {
      tlog("fw (%s): GENI wedged during upload; aborting retries", busName);
      return false;
    }
    if (attempt < 3u && !sleepInterruptibleMs(250u)) return false;
  }
  tlog("fw (%s): NT36536 SRAM upload failed after 3 attempts", busName);
  return false;
}

enum class ChipProbeResult : uint8_t {
  Ready = 0,
  ChipOrFwFailed = 1,
  TransportError = 2,
};

ChipProbeResult probeChipOverSpi()
{
  if (stopRequested()) return ChipProbeResult::ChipOrFwFailed;

  const char *busName = (gBusMode == BusMode::Gpio) ? "GPIO-SPI" : "GENI-SPI4";
  uint8_t trim[6] = {};
  GpioSpiTrace tr{};
  int rc = nvtReadWindow(kNvtChipVerTrim, trim, sizeof trim, gBusMode == BusMode::Gpio ? &tr : nullptr, true);
  if (gBusMode == BusMode::Gpio) {
    tlog("chip: GPIO-SPI bus trace: seenHigh=0x%x seenLow=0x%x mismatched=0x%x (bits: 0=MISO 1=MOSI 2=CLK 3=CS)",
         tr.seenHigh, tr.seenLow, tr.mismatched);
  }
  if (rc != 0) {
    tlog("chip (%s): SPI read TRIM_ID (0x%06x) failed rc=%d (wedged=%d)",
         busName, kNvtChipVerTrim, rc, gBusMode == BusMode::Geni ? gSpi.wedged : 0);
    // Do not issue further commands after a transport failure (especially if GENI wedged).
    return ChipProbeResult::TransportError;
  }
  const bool trimOk = nt36536TrimIdMatches(trim);
  tlog("chip (%s): TRIM_ID (0x%06x) = %02x %02x %02x %02x %02x %02x (%s)",
       busName, kNvtChipVerTrim, trim[0], trim[1], trim[2], trim[3], trim[4], trim[5],
       trimOk ? "NT36536 match" : "unexpected (expected 15 0e ?? 23 65 03)");
  if (stopRequested()) return ChipProbeResult::ChipOrFwFailed;

  uint8_t resetBuf[5] = {};
  rc = nvtReadWindow(kNvtEventBuf + kNvtResetStateOff, resetBuf, sizeof resetBuf, nullptr, true);
  if (rc != 0) {
    tlog("chip (%s): SPI read RESET_STATE (0x%06x) failed rc=%d (wedged=%d)",
         busName, kNvtEventBuf + kNvtResetStateOff, rc, gBusMode == BusMode::Geni ? gSpi.wedged : 0);
    return ChipProbeResult::TransportError;
  }
  const bool fwRunning = (resetBuf[0] >= kNvtResetInitMin && resetBuf[0] <= kNvtResetInitMax);
  tlog("chip (%s): RESET_STATE (0x%06x) rc=0 val=%02x %02x %02x %02x %02x (%s)",
       busName, kNvtEventBuf + kNvtResetStateOff,
       resetBuf[0], resetBuf[1], resetBuf[2], resetBuf[3], resetBuf[4],
       fwRunning ? "FW running" : "FW NOT running");
  if (stopRequested()) return ChipProbeResult::ChipOrFwFailed;

  uint8_t info[38] = {};
  rc = nvtReadWindow(kNvtEventBuf + kNvtFwInfoOff, info, sizeof info, nullptr, true);
  if (rc != 0) {
    tlog("chip (%s): FW_INFO read failed rc=%d (wedged=%d)",
         busName, rc, gBusMode == BusMode::Geni ? gSpi.wedged : 0);
    return ChipProbeResult::TransportError;
  }
  const NvtFwInfo fwInfo = nt36536ParseFwInfo(info);
  tlog("chip (%s): FW_INFO (0x%06x) ver=%02x.%02x proto=%02x(%s) pid=%04x sum=%s%s",
       busName, kNvtEventBuf + kNvtFwInfoOff, fwInfo.ver, fwInfo.sub, fwInfo.proto,
       fwInfo.wide ? "16-bit ok" : "unexpected, expected 0xf1", fwInfo.pid,
       fwInfo.sumOk ? "ok" : "bad", fwInfo.pidOk ? " (expected 0x6097)" : " (mismatch)");

  if (trimOk && fwRunning && fwInfo.ok) {
    tlog("chip (%s): NT36536 firmware already running (ver=%02x.%02x pid=%04x)",
         busName, fwInfo.ver, fwInfo.sub, fwInfo.pid);
    return ChipProbeResult::Ready;
  }

  if (trimOk && (!fwRunning || !fwInfo.ok)) {
    if (gArgs.fw == 1ULL) {
      if (uploadSramFirmware(fwRunning ? "fw_info mismatch" : "FW not running")) {
        return ChipProbeResult::Ready;
      }
      return ChipProbeResult::ChipOrFwFailed;
    }
    tlog("chip: NT36536 SRAM firmware is not active; upload disabled via y700-touch-fw=0");
  }
  tlog("chip: probe failed (bus=%s trim=%s fw_running=%s fw_info=%s)",
       busName, trimOk ? "ok" : "FAIL", fwRunning ? "ok" : "FAIL", fwInfo.ok ? "ok" : "FAIL");
  return ChipProbeResult::ChipOrFwFailed;
}

bool sendHidReport(const pianotouch::PointerReport &g, PointerSpace space)
{
  if (!gHidDev) return false;
  // K5h: the gesture code's point (desktop at space.gestureRot) in the pointer's space (desktop at space.pointerRot), TouchPointer.h.
  const PatPoint pp = pointerFromGesture(space, g.x, g.y, kPanelW, kPanelH);
  pianotouch::PointerReport r = g;
  r.x = pp.x;
  r.y = pp.y;
  const int32_t deskW = pp.width, deskH = pp.height;
  uint8_t wire[pianotouch::kMaxReportBytes] = {};
  const unsigned len = pianotouch::pointerReport(r, deskW, deskH, false, wire);
  if (len != pianotouch::kPointerBytes) return false;
  // Allocate a fresh immutable buffer per handleReport() (matching K5e Y700UsbKeyboardHID)
  // so asynchronous IOHIDEventDriver consumption can never observe a overwritten report.
  IOBufferMemoryDescriptor *desc =
      IOBufferMemoryDescriptor::withBytes(wire, pianotouch::kPointerBytes, kIODirectionNone);
  const IOReturn rc = desc ? gHidDev->handleReport(desc, kIOHIDReportTypeInput, 0) : kIOReturnNoMemory;
  OSSafeReleaseNULL(desc);
  if (gArgs.hidDebug == 1ULL) {
    tlog("HID dbg report[7]=%02x %02x %02x %02x %02x %02x %02x (btn=%u pos=%d,%d) handleReport=0x%x",
         wire[0], wire[1], wire[2], wire[3], wire[4], wire[5], wire[6],
         r.buttons, r.x, r.y, unsigned(rc));
  } else if (rc != kIOReturnSuccess) {
    if (++gHidReportErrs <= 5ULL || (gHidReportErrs % 500ULL) == 0ULL) {
      tlog("HID handleReport failed #%llu rc=0x%x (btn=%u pos=%d,%d)",
           (unsigned long long)gHidReportErrs, unsigned(rc), r.buttons, r.x, r.y);
    }
  } else {
    if (r.buttons != 0 && !gHidLoggedFirstPress) {
      gHidLoggedFirstPress = true;
      tlog("HID first press accepted (btn=%u pos=%d,%d/%dx%d pointer-rot=%u gesture=%d,%d rot=%u rc=0x0)", r.buttons, r.x, r.y,
           deskW, deskH, space.pointerRot, g.x, g.y, space.gestureRot);
    } else if (r.buttons == 0 && gHidLoggedFirstPress && !gHidLoggedFirstRelease) {
      gHidLoggedFirstRelease = true;
      tlog("HID first release accepted (pos=%d,%d/%dx%d pointer-rot=%u rc=0x0)", r.x, r.y, deskW, deskH, space.pointerRot);
    }
  }
  return rc == kIOReturnSuccess;
}

uint64_t sendHidBatch(const pianotouch::GestureOut &out, PointerSpace space)
{
  uint64_t sent = 0;
  for (unsigned r = 0; r < out.n; ++r) {
    if (r > 0) {
      // Pace multi-report batches (e.g. plainDown [move, press] or tap [press, release]) so
      // WindowServer processes cursor movement cleanly before button state transitions.
      if (stopRequested() && out.r[r].buttons != 0) break;
      if (!stopRequested()) IOSleep(8);
    }
    const pianotouch::PointerReport &cur = out.r[r];
    auto sendRaw = [&](uint8_t btn, int32_t x, int32_t y) -> bool {
      pianotouch::PointerReport rep = cur;
      rep.buttons = btn;
      rep.x = x;
      rep.y = y;
      if (btn == 0u && cur.buttons != 0u) {
        rep.wheel = 0;
        rep.pan = 0;
      }
      return sendHidReport(rep, space);
    };
    if (gHidButtons.sendTracked(cur.buttons, cur.x, cur.y, sendRaw, [](unsigned ms) { IOSleep(ms); })) {
      ++sent;
    }
  }
  return sent;
}

void flushPendingHidRelease(PointerSpace space, uint64_t &totalReports)
{
  if (!gHidDev || !gHidButtons.releasePending) return;
  auto sendRelease = [&](uint8_t btn, int32_t x, int32_t y) -> bool {
    pianotouch::PointerReport rep{btn, x, y, 0, 0, 0};
    return sendHidReport(rep, space);
  };
  if (gHidButtons.flushPendingRelease(sendRelease, [](unsigned ms) { IOSleep(ms); })) {
    ++totalReports;
  }
}

void touchWorkerThread(void *arg, wait_result_t)
{
  IOService *owner = static_cast<IOService *>(arg);

  auto finishWorker = [&]() {
    cleanupHid(owner);
    cleanupBus();
    if (owner) owner->release();
    __atomic_store_n(&gActiveOwner, static_cast<IOService *>(nullptr), __ATOMIC_RELEASE);
    __atomic_store_n(&gWorkerState, kWorkerIdle, __ATOMIC_RELEASE);
    thread_terminate(current_thread());
  };

  if (stopRequested()) {
    finishWorker();
    return;
  }

  if (gArgs.bus != 2ULL) {
    const ProbeResult pr = runReadOnlyProbe(&gWorkerState);
    if (pr.geniActive) {
      gGeniActiveObserved = true;
      tlog("bus: read-only probe observed active GENI (status=%08x); refusing setup and GPIO takeover",
           pr.geniStatus);
      finishWorker();
      return;
    }
    if (stopRequested()) {
      tlog("stop requested after probe; touch worker stopping");
      finishWorker();
      return;
    }
  }

  if (!setupSpi4Bus()) {
    tlog("SPI4 bus init failed or cancelled; touch worker stopping (no HID published)");
    finishWorker();
    return;
  }
  if (stopRequested()) {
    tlog("stop requested after SPI4 init; touch worker stopping (no HID published)");
    finishWorker();
    return;
  }

  ChipProbeResult probeRes = probeChipOverSpi();
  // In automatic mode (y700-touch-bus=0), if an external GENI transfer timed out or errored,
  // allow one GPIO SPI reprobe ONLY if GENI was never observed active/wedged and quiesces cleanly.
  if (probeRes == ChipProbeResult::TransportError &&
      gBusMode == BusMode::Geni &&
      gArgs.bus == 0ULL &&
      !stopRequested()) {
    const bool quiesceOk = (!gGeniActiveObserved && !gSpi.wedged && gGeniOwned) &&
                           (geni_spi_quiesce(&gSpi) == 0);
    if (canFallbackToGpio(true, gGeniActiveObserved, gSpi.wedged != 0, gGeniOwned, quiesceOk)) {
      gGeniOwned = false;
      tlog("bus: external GENI transfer failed; quiesced GENI and retrying probe via GPIO bit-bang SPI");
      if (muxPinsToGpioSpi()) {
        gBusMode = BusMode::Gpio;
        probeRes = probeChipOverSpi();
      }
    } else {
      gGeniActiveObserved = true;
      tlog("bus: GENI active/wedged or failed to quiesce after external transfer error (status=%08x wedged=%d); refusing GPIO takeover",
           gSe4.va ? rd32(gSe4.va + SE_GENI_STATUS) : 0u, gSpi.wedged);
    }
  }

  if (probeRes != ChipProbeResult::Ready) {
    tlog("chip/FW probe failed or cancelled; touch worker stopping (no HID published, no touch polling)");
    finishWorker();
    return;
  }
  if (stopRequested()) {
    tlog("stop requested before HID publish; touch worker stopping (no HID published)");
    finishWorker();
    return;
  }

  // Only publish Y700TouchHID after SPI4 bus, NT36536 trim ID, and active FW are all verified.
  if (gArgs.hid == 1ULL) {
    (void)publishHid(owner);
    if (stopRequested()) {
      tlog("stop requested during HID publish; tearing down HID and stopping");
      finishWorker();
      return;
    }
  }

  pianotouch::Gesture gesture;
  pianotouch::GestureConfig gcfg;
  gcfg.gestures = (gArgs.gestures != 0);
  gcfg.scrollPx = int32_t(gArgs.scrollPx);
  pianotouch::gestureReset(gesture, gcfg);

  // The rotations in use (TouchPointer.h), latched only while no finger is down (latchRotation): the pointer's (y700-touch-rot, or the
  // run-time piano-touch-rotation) and the gestures' (the run-time y700-touch-gesture-rotation; until told, the pointer's).
  uint32_t rot = uint32_t(gArgs.rotation);
  uint32_t grot = rot;
  const uint32_t flipMask = uint32_t(gArgs.flip);
  PointerSpace space{grot, rot};
  auto latchRotation = [&]() {
    // Not while a button is still held or its release is to be sent again (Codex K5h P1): that release must go out in the space its press
    // used. The new rotations wait for a later touch-down.
    if (gHidButtons.releasePending || gHidButtons.deliveredButtons != 0u) return;
    const uint32_t packed = __atomic_load_n(&gRuntimeRotations, __ATOMIC_ACQUIRE);
    const uint32_t want = packed & 0xffffu, gwant = packed >> 16;   // degrees + 1, 0: none
    const uint32_t nrot = (want != 0u && pat_valid(want - 1u)) ? want - 1u : rot;
    const uint32_t ngrot = (gwant != 0u && pat_valid(gwant - 1u)) ? gwant - 1u : nrot;
    if (nrot == rot && ngrot == grot) return;
    tlog("rotation %u -> %u, gestures %u -> %u (run-time, piano-touch-rotation / y700-touch-gesture-rotation)", rot, nrot, grot, ngrot);
    rot = nrot;
    grot = ngrot;
    space = PointerSpace{grot, rot};
  };

  const IrqArmStatus irqArm = armTouchIrqEdgeLatch();
  if (irqArm == IrqArmStatus::ExternalConflict) {
    tlog("aborting touch polling due to GPIO162 external interrupt ownership conflict");
    finishWorker();
    return;
  }
  const bool edgeArmed = (irqArm == IrqArmStatus::Armed);

  uint32_t slotFrames[kNvtMaxSlots] = {};
  bool hadContacts = false;
  uint64_t lastPacketMs = 0;
  uint64_t lastSpiReadUs = 1000ULL;
  uint64_t lastCoordLogMs = 0;
  uint64_t totalPackets = 0;
  uint64_t badChecksums = 0;
  uint64_t spiErrors = 0;
  uint64_t totalReports = 0;
  unsigned esdReloads = 0;
  TouchRateStats rateStats{};
  rateStats.reset();

  auto flushRateStats = [&](uint64_t now, const char *tag) {
    if (!rateStats.packets) return;
    tlog("touch stats (%s): pps=%u pkts=%u avgSpiUs=%llu minSpiUs=%llu maxSpiUs=%llu timeoutMs=%llu totalPkt=%llu reports=%llu",
         tag, rateStats.packetsPerSec(now), rateStats.packets,
         (unsigned long long)rateStats.avgUs(),
         (unsigned long long)rateStats.minUs,
         (unsigned long long)rateStats.maxUs,
         (unsigned long long)touchCancelTimeoutMs(lastSpiReadUs),
         (unsigned long long)totalPackets,
         (unsigned long long)totalReports);
    rateStats.reset();
  };

  auto cancelContacts = [&](uint64_t now, const char *reason) {
    hadContacts = false;
    bzero(slotFrames, sizeof slotFrames);
    tlog("touch cancel (%s) pkt=%llu reports=%llu timeoutMs=%llu lastSpiUs=%llu",
         reason, (unsigned long long)totalPackets, (unsigned long long)totalReports,
         (unsigned long long)touchCancelTimeoutMs(lastSpiReadUs),
         (unsigned long long)lastSpiReadUs);
    if (gHidDev) {
      pianotouch::GestureOut out;
      pianotouch::gestureCancel(gesture, out, now);
      totalReports += sendHidBatch(out, space);
      flushPendingHidRelease(space, totalReports);
    }
    flushRateStats(now, reason);
  };

  const char *busName = (gBusMode == BusMode::Gpio) ? "GPIO-SPI" : "GENI-SPI4";
  const bool initIrqLow = (rd32(gPin[4].va + 4) & 1u) == 0;
  const PatPoint deskDim = pat_rotate(rot, 0, 0, kPanelW, kPanelH);
  tlog("polling active (bus=%s hid=%u gestures=%llu rot=%u flip=%u panel=%dx%d desk=%dx%d irq162=%s edgeLatch=%u)",
       busName, gHidDev ? 1u : 0u, (unsigned long long)gArgs.gestures, rot, flipMask,
       kPanelW, kPanelH, deskDim.width, deskDim.height, initIrqLow ? "low(rest)" : "high", edgeArmed ? 1u : 0u);

  while (!stopRequested()) {
    bool stopLoop = false;
    unsigned sleepMs = gIrqEdgeArmed ? (hadContacts ? 1u : 4u) : (hadContacts ? 4u : 8u);
    unsigned drained = 0;

    if (gHidDev && gHidButtons.releasePending) {
      flushPendingHidRelease(space, totalReports);
    }

    while (!stopRequested() && drained < kTouchMaxDrainBurst) {
      bool shouldRead = false;
      if (gIrqEdgeArmed) {
        const int edge = takeTouchIrqEdge();
        if (edge < 0) {
          gIrqOwnershipConflict = true;
          tlog("IRQ: GPIO162 INTR_CFG ownership conflict during polling; stopping touch worker (fail-closed)");
          if (hadContacts) cancelContacts(nowMs(), "irq-conflict");
          stopLoop = true;
          break;
        }
        shouldRead = (edge > 0);
      } else {
        // Periodic poll fallback when TLMM edge-latch is unavailable (GPIO162 rests physically LOW).
        shouldRead = (drained == 0u);
      }
      if (!shouldRead) break;
      ++drained;

      uint8_t report[kNvtChecksumBytes] = {};
      const bool logErr = (spiErrors < 10 || ((spiErrors + 1) % 500) == 0);
      const uint64_t spiT0Us = nowUs();
      const int spiRc = nvtReadEventFrame(report, sizeof report, logErr);
      const uint64_t spiT1Us = nowUs();
      const uint64_t spiReadUs = (spiT1Us >= spiT0Us) ? (spiT1Us - spiT0Us) : 0ULL;
      const uint64_t readNow = spiT1Us / 1000ULL;

      if (spiRc == 0) {
        lastSpiReadUs = spiReadUs;
        const DecodedFrame frame = nt36536DecodeFrame(report, sizeof report);
        if (frame.recoveryReq) {
          gPageCache.invalidate();
          if (hadContacts) {
            cancelContacts(readNow, "recovery");
          } else if (gHidDev) {
            pianotouch::GestureOut out;
            pianotouch::gestureCancel(gesture, out, readNow);
            totalReports += sendHidBatch(out, space);
            flushPendingHidRelease(space, totalReports);
          }
          if (gArgs.fw == 1ULL && esdReloads < 3u) {
            ++esdReloads;
            tlog("firmware recovery frame (0x77x6) observed; reloading SRAM firmware (%u/3)", esdReloads);
            if (!uploadSramFirmware("esd recovery 0x77x6")) {
              tlog("SRAM recovery reload failed; stopping touch worker");
              stopLoop = true;
              break;
            }
            if (gIrqEdgeArmed) {
              const int postRecEdge = takeTouchIrqEdge();
              if (postRecEdge < 0) {
                gIrqOwnershipConflict = true;
                tlog("IRQ: GPIO162 ownership conflict after ESD reload; stopping touch worker");
                stopLoop = true;
                break;
              }
            }
          } else {
            tlog("firmware recovery frame (0x77x6) observed; reload %s",
                 gArgs.fw == 1ULL ? "limit reached (3/3)" : "disabled (y700-touch-fw=0)");
          }
          sleepMs = 20u;
          break;
        } else if (!frame.checksumOk) {
          gPageCache.invalidate();
          if (++badChecksums <= 10 || (badChecksums % 500) == 0) {
            tlog("bad checksum #%llu (hdr=%02x %02x %02x %02x spiUs=%llu)",
                 (unsigned long long)badChecksums, report[0], report[1], report[2], report[3],
                 (unsigned long long)spiReadUs);
          }
          sleepMs = 4u;
          break;
        } else {
          const uint64_t cancelMs = touchCancelTimeoutMs(lastSpiReadUs);
          bool cancelledStale = false;
          if (hadContacts && touchTimedOut(readNow, lastPacketMs, cancelMs)) {
            cancelContacts(readNow, "timeout");
            cancelledStale = true;
          }

          ++totalPackets;
          lastPacketMs = readNow;
          rateStats.recordIfActive(hadContacts, frame.count, spiReadUs, readNow);

          if (!(cancelledStale && frame.count == 0)) {
            // A new rotation only at a touch-down: a held contact keeps the mapping it started with (TouchRotation.h).
            if (!hadContacts && pianotouch::gestureIdle(gesture)) latchRotation();
            pianotouch::GestureContact contacts[kNvtMaxSlots];
            for (unsigned i = 0; i < frame.count; ++i) {
              const TouchPoint &pt = frame.points[i];
              slotFrames[pt.slot] += 1u;
              int32_t px = pt.panelX;
              int32_t py = pt.panelY;
              nt36536ApplyFlip(px, py, flipMask, kPanelW, kPanelH);
              const PatPoint rp = pat_rotate(grot, px, py, kPanelW, kPanelH);   // the gestures' desktop (TouchPointer.h)
              contacts[i] = pianotouch::GestureContact{
                  uint8_t(pt.slot + 1u), false, rp.x, rp.y, slotFrames[pt.slot]
              };
            }
            for (unsigned s = 0; s < kNvtMaxSlots; ++s) {
              if (!(frame.activeMask & (1u << s))) slotFrames[s] = 0;
            }

            const bool transition = (frame.count > 0) != hadContacts;
            if (frame.count > 0 && (transition || totalPackets <= 20 || (readNow - lastCoordLogMs) >= 100u)) {
              for (unsigned base = 0; base < frame.count; base += 4u) {
                char ptsBuf[192] = {};
                size_t used = 0;
                const unsigned end = (base + 4u < frame.count) ? (base + 4u) : frame.count;
                for (unsigned i = base; i < end; ++i) {
                  const TouchPoint &pt = frame.points[i];
                  const int n = snprintf(ptsBuf + used, sizeof ptsBuf - used, "%ss%u=(%u,%u)->(%d,%d)",
                                         (i > base) ? " " : "", pt.slot, pt.rawX, pt.rawY, pt.panelX, pt.panelY);
                  if (n > 0) {
                    const size_t rem = sizeof ptsBuf - used;
                    used += (size_t(n) < rem) ? size_t(n) : (rem - 1u);
                  }
                }
                if (base == 0u) {
                  tlog("touch pkt=%llu contacts=%u spiUs=%llu [%s]",
                       (unsigned long long)totalPackets, frame.count, (unsigned long long)spiReadUs, ptsBuf);
                } else {
                  tlog("touch pkt=%llu contacts=%u (%u..%u) [%s]",
                       (unsigned long long)totalPackets, frame.count, base + 1u, end, ptsBuf);
                }
              }
              lastCoordLogMs = readNow;
            }

            hadContacts = (frame.count > 0);
            if (gHidDev) {
              pianotouch::GestureOut out;
              pianotouch::gestureUpdate(gesture, contacts, frame.count, readNow, out);
              totalReports += sendHidBatch(out, space);
            }

            if (transition && frame.count == 0) {
              tlog("touch lift pkt=%llu reports=%llu spiUs=%llu",
                   (unsigned long long)totalPackets, (unsigned long long)totalReports,
                   (unsigned long long)spiReadUs);
              flushRateStats(readNow, "lift");
            } else if (rateStats.packets >= 20u && (readNow - rateStats.windowStartMs) >= 2000ULL) {
              flushRateStats(readNow, "active");
            }
          }
          sleepMs = gIrqEdgeArmed ? (hadContacts ? 1u : 4u) : (hadContacts ? 4u : 8u);
        }
      } else {
        if (++spiErrors <= 10 || (spiErrors % 500) == 0) {
          tlog("SPI event read failed #%llu rc=%d spiUs=%llu (wedged=%d)",
               (unsigned long long)spiErrors, spiRc, (unsigned long long)spiReadUs,
               gBusMode == BusMode::Geni ? gSpi.wedged : 0);
        }
        if (shouldAbortPollingOnSpiError(gBusMode == BusMode::Geni, gSpi.wedged, gGeniActiveObserved)) {
          gGeniActiveObserved = true;
          tlog("GENI controller wedged during runtime polling; cancelling contacts, parking bus safely, and stopping worker");
          if (hadContacts) cancelContacts(readNow, "wedged");
          stopLoop = true;
          break;
        }
        sleepMs = 4u;
        break;
      }
    }

    if (stopLoop) break;

    const uint64_t checkNow = nowMs();
    if (hadContacts && touchTimedOut(checkNow, lastPacketMs, touchCancelTimeoutMs(lastSpiReadUs))) {
      cancelContacts(checkNow, "timeout");
    }
    if (stopRequested()) break;
    IOSleep(sleepMs);
  }

  if (hadContacts) {
    cancelContacts(nowMs(), "stop");
  } else if (gHidDev && (gHidButtons.releasePending || gHidButtons.deliveredButtons != 0u)) {
    gHidButtons.releasePending = true;
    flushPendingHidRelease(space, totalReports);
  }
  finishWorker();
}

}  // namespace

// ----------------------------------------------------------------------------- IOService driver
class Y700Touch : public IOService {
  OSDeclareDefaultStructors(Y700Touch)
public:
  bool start(IOService *provider) override;
  void stop(IOService *provider) override;
  IOReturn setProperties(OSObject *properties) override;
};

OSDefineMetaClassAndStructors(Y700Touch, IOService)

// "piano-touch-rotation" (the pointer's rotation) and/or, K5h, "y700-touch-gesture-rotation" (the gestures'; TouchPointer.h) = 0/90/180/270
// (OSNumbers; one or both keys in one call, both taken together) from an administrator or the console user (tools/desktop/y700-rotated.js).
// Nothing else is accepted. The worker latches them at the next touch-down; each property shows its last request.
IOReturn Y700Touch::setProperties(OSObject *properties)
{
  OSDictionary *dict = OSDynamicCast(OSDictionary, properties);
  if (!dict) return kIOReturnBadArgument;
  OSObject *po = dict->getObject(PAT_PROPERTY), *go = dict->getObject(kGestureRotationProperty);
  const unsigned keys = (po ? 1u : 0u) + (go ? 1u : 0u);
  if (keys == 0u || dict->getCount() != keys) return kIOReturnUnsupported;
  OSNumber *pn = OSDynamicCast(OSNumber, po), *gn = OSDynamicCast(OSNumber, go);
  if ((po && !pn) || (go && !gn)) return kIOReturnUnsupported;
  if (IOUserClient::clientHasPrivilege(current_task(), kIOClientPrivilegeAdministrator) != kIOReturnSuccess &&
      // "console": kIOClientPrivilegeConsoleUser (IOKitKeysPrivate.h, not in the kext SDK): the user of the session on the console
      IOUserClient::clientHasPrivilege(current_task(), "console") != kIOReturnSuccess) {
    return kIOReturnNotPrivileged;
  }
  const uint64_t pdeg = pn ? pn->unsigned64BitValue() : 0ULL, gdeg = gn ? gn->unsigned64BitValue() : 0ULL;
  if ((pn && (pdeg > 270ULL || !pat_valid(uint32_t(pdeg)))) || (gn && (gdeg > 270ULL || !pat_valid(uint32_t(gdeg))))) {
    return kIOReturnBadArgument;
  }
  uint32_t old = __atomic_load_n(&gRuntimeRotations, __ATOMIC_ACQUIRE), next;
  do {
    next = old;
    if (pn) next = (next & 0xffff0000u) | (uint32_t(pdeg) + 1u);
    if (gn) next = (next & 0xffffu) | ((uint32_t(gdeg) + 1u) << 16);
  } while (!__atomic_compare_exchange_n(&gRuntimeRotations, &old, next, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE));
  if (pn) {
    setProperty(PAT_PROPERTY, pdeg, 32);
    if ((old & 0xffffu) != (next & 0xffffu)) tlog("%s set to %llu (applies at the next touch-down)", PAT_PROPERTY, (unsigned long long)pdeg);
  }
  if (gn) {
    setProperty(kGestureRotationProperty, gdeg, 32);
    if ((old >> 16) != (next >> 16)) tlog("%s set to %llu (applies at the next touch-down)", kGestureRotationProperty, (unsigned long long)gdeg);
  }
  return kIOReturnSuccess;
}

bool Y700Touch::start(IOService *provider)
{
  if (!IOService::start(provider)) return false;
  TouchArgs args = readArgs();
  if (args.mode == 0ULL) {
    // Default OFF: stay completely silent and touch nothing.
    return false;
  }
  if (args.mode != 1ULL && args.mode != 2ULL) {
    tlog("unknown y700-touch=0x%llx (use 0=off, 1=run, 2=probe); staying inactive",
         (unsigned long long)args.mode);
    return false;
  }
  if (args.hid != 0ULL && args.hid != 1ULL) {
    tlog("ignoring invalid y700-touch-hid=0x%llx (use 0 or 1); defaulting to 1",
         (unsigned long long)args.hid);
    args.hid = 1ULL;
  }
  if (args.hidDebug != 0ULL && args.hidDebug != 1ULL) {
    tlog("ignoring invalid y700-touch-hid-debug=0x%llx (use 0 or 1); defaulting to 0",
         (unsigned long long)args.hidDebug);
    args.hidDebug = 0ULL;
  }
  if (args.gestures != 0ULL && args.gestures != 1ULL) {
    tlog("ignoring invalid y700-touch-gestures=0x%llx (use 0 or 1); defaulting to 0",
         (unsigned long long)args.gestures);
    args.gestures = 0ULL;
  }
  if (args.rotation > 360ULL || !pat_valid(uint32_t(args.rotation))) {
    args.rotation = 0ULL;
  }
  if (args.scrollPx < 1ULL || args.scrollPx > 64ULL) {
    tlog("ignoring invalid y700-touch-scroll-px=0x%llx (use 1..64); defaulting to 4", (unsigned long long)args.scrollPx);
    args.scrollPx = 4ULL;
  }
  if (args.flip > 3ULL) {
    tlog("ignoring invalid y700-touch-flip=0x%llx (use 0..3); defaulting to 0",
         (unsigned long long)args.flip);
    args.flip = 0ULL;
  }
  if (args.spiHz < 1000000ULL) args.spiHz = 1000000ULL;
  if (args.spiHz > kSpiMaxHz)  args.spiHz = kSpiMaxHz;
  if (args.bus > 2ULL) {
    tlog("ignoring invalid y700-touch-bus=0x%llx (use 0=auto, 1=geni, 2=gpio); defaulting to 0",
         (unsigned long long)args.bus);
    args.bus = 0ULL;
  }
  if (args.seirq > 2ULL) {
    tlog("ignoring invalid y700-touch-seirq=0x%llx (use 0=auto, 1=off, 2=on); defaulting to 0",
         (unsigned long long)args.seirq);
    args.seirq = 0ULL;
  }
  if (args.loopback > 1ULL) {
    tlog("ignoring invalid y700-touch-loopback=0x%llx (use 0 or 1); defaulting to 1",
         (unsigned long long)args.loopback);
    args.loopback = 1ULL;
  }
  if (args.fw > 1ULL) {
    tlog("ignoring invalid y700-touch-fw=0x%llx (use 0 or 1); defaulting to 1",
         (unsigned long long)args.fw);
    args.fw = 1ULL;
  }
  if (args.mode == 2ULL) {
    args.fw = 0ULL;  // Pure read-only probe never uploads firmware.
  }

  tlog("starting (y700-touch=%llu hid=%llu hid_dbg=%llu gestures=%llu scroll-px=%llu rot=%llu flip=%llu hz=%llu bus=%llu seirq=%llu loopback=%llu fw=%llu)",
       (unsigned long long)args.mode, (unsigned long long)args.hid,
       (unsigned long long)args.hidDebug, (unsigned long long)args.gestures, (unsigned long long)args.scrollPx,
       (unsigned long long)args.rotation, (unsigned long long)args.flip,
       (unsigned long long)args.spiHz, (unsigned long long)args.bus,
       (unsigned long long)args.seirq, (unsigned long long)args.loopback,
       (unsigned long long)args.fw);

  uint64_t frq = 0, mainBase = 0;
  if (!isY700Platform(&frq, &mainBase)) {
    tlog("platform check: not Y700/SM8750 (cntfrq=%llu Hz, main-base=0x%llx)",
         (unsigned long long)frq, (unsigned long long)mainBase);
    tlog("probe done: not found (emulator or non-Y700 platform)");
    return true;
  }

  if (args.mode == 2ULL) {
    // Step 1: pure read-only probe, zero hardware writes.
    const ProbeResult pr = runReadOnlyProbe();
    if (pr.geniActive) gGeniActiveObserved = true;
    return true;
  }

  if (gGeniActiveObserved) {
    tlog("active GENI was previously observed; permanently refusing start");
    return false;
  }

  int32_t expected = kWorkerIdle;
  if (!__atomic_compare_exchange_n(&gWorkerState, &expected, kWorkerRunning,
                                   false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
    tlog("already started or stopping; ignoring duplicate start");
    return false;
  }
  // Commit gArgs ONLY after exclusively acquiring worker ownership (prevents duplicate-start race).
  gArgs = args;
  __atomic_store_n(&gActiveOwner, static_cast<IOService *>(this), __ATOMIC_RELEASE);

  this->retain();
  thread_t th = nullptr;
  if (kernel_thread_start(touchWorkerThread, this, &th) != KERN_SUCCESS) {
    tlog("failed to launch touch worker thread");
    this->release();
    __atomic_store_n(&gActiveOwner, static_cast<IOService *>(nullptr), __ATOMIC_RELEASE);
    __atomic_store_n(&gWorkerState, kWorkerIdle, __ATOMIC_RELEASE);
    return false;
  }
  thread_deallocate(th);
  registerService();
  return true;
}

void Y700Touch::stop(IOService *provider)
{
  if (__atomic_load_n(&gActiveOwner, __ATOMIC_ACQUIRE) == this) {
    int32_t expected = kWorkerRunning;
    (void)__atomic_compare_exchange_n(&gWorkerState, &expected, kWorkerStopping,
                                      false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    // Wait until the worker thread completes cleanupHid()/cleanupBus()/release()
    // and clears gActiveOwner; never return while it could still touch MMIO or HID.
    uint64_t waitedMs = 0;
    while (__atomic_load_n(&gActiveOwner, __ATOMIC_ACQUIRE) == this) {
      IOSleep(5);
      waitedMs += 5;
      if ((waitedMs % 1000ULL) == 0ULL) {
        tlog("stop: waiting for touch worker thread to exit (%llu ms elapsed)",
             (unsigned long long)waitedMs);
      }
    }
  }
  IOService::stop(provider);
}
