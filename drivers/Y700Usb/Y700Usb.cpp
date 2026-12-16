// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700Usb: USB device-mode CDC-ACM live kernel console for Lenovo Legion Y700 Gen 4
// (TB322FC / elden, SM8750P) running macOS 27.3.
//
// Ported from:
//   - onepluspad-2pro-macos@403128f:drivers/soc/usb/PianoDwc3/{Dwc3Gadget.h,Dwc3Regs.h,
//     SmmuStream.h,LogCursor.h,UsbDescriptors.h,PianoUsbHw.h,PianoDwc3.cpp}
//   - UNIXNU_elden_TAY@fdd0265:soc/sm8750/include/{EldenUsbResources.h,EldenPonResources.h},
//     scripts/driver-patches/EldenUsbDebugXnu.inc
//
// Default OFF (inert unless y700-usb-console=1 or 2 is passed in boot-args).
// Boot arguments (prefix: y700-usb-):
//   y700-usb-console=0|1|2     0 (default): disabled; 1: run live USB CDC console; 2: pure read-only probe (zero writes)
//                              Any other value is rejected with a single log line.
//   y700-usb-cold=0|1|2        0: inherited state only; 1 (default): auto cold bringup (GCC/role/M31 PHY); 2: force cold bringup
//   y700-usb-smmu=0|1          1 (default): ensure SMMU SID 0x40 VA64 bypass; 0: check-only
//   y700-usb-utmi=0|1          1 (default): select UTMI clock as PIPE clock in QSCRATCH (HS-only)
//   y700-usb-port=-1|0|1       -1 (default): keep firmware TLMM GPIO 29 mux; 0: C1 long-edge; 1: C2 short-edge
//   y700-usb-replay=0|1        1 (default): replay retained boot log from byte 0 on first host open; 0: tail from now
//   y700-usb-pid=0x7004        USB product ID override (VID is fixed 0x1209)
//   y700-usb-trace=N           log first N DWC3 events after each bus reset (default 64, 0 off)
//   y700-usb-pmic-probe=0|1    0 (default): do not write SPMI observer command; 1: opt-in SPMI observer read (mode 1 only)
//   y700-usb-pmic-reset=0|1    0 (default): do not touch PM8550VE GPIO 6; 1: opt-in release (mode 1 only)
//   y700-usb-input=0|1         0 (default): off; 1: publish virtual keyboard + mouse HID & accept type/key/m CDC commands (mode 1 only)
//   y700-usb-net=0|1           0 (default): off; exactly =1: add a CDC-NCM network function after the console (mode 1 only) and
//                              publish Y700UsbNet, an Ethernet interface for macOS (only in the network build, out/y700-usb/net)
//   y700-usb-net-fifo=0|1      1 (default): with the network function, lay out the TX FIFOs of the IN endpoints in use
//                              (GTXFIFOSIZ1/2/7/8); 0: keep the sizes the soft reset left
//   y700-usb-net-txflow=0|1    0 (default): drop a frame when the queue to the host is full; exactly =1: stall the family's queue
//   y700-usb-handoff=0|1       0 (default): the controller is Y700Usb's for the whole boot; exactly =1 (mode 1, without y700-usb-input
//                              and y700-usb-net): Y700UsbHostH2 may borrow it for a host session and give it back (UsbHandoff.h,
//                              docs/status/u4.md). Ported from onepluspad-2pro-macos@403128f PianoDwc3.cpp (piano-usb-handoff).
//
// Ported from onepluspad-2pro-macos@403128f:drivers/soc/usb/PianoDwc3/PianoDwc3.cpp (piano-usb-net): the network function's
// endpoint count check, its TX FIFO plan and the Hal's network hooks.
//
// Every log line carries the "Y700Usb: " prefix.
#include <IOKit/IOService.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IORegistryEntry.h>
#include <libkern/c++/OSData.h>
#include <libkern/libkern.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <kern/debug.h>
#include <sys/msgbuf.h>
#include <stdarg.h>

#include "Y700UsbHw.h"
#include "Y700PmicReset.h"
#include "Dwc3Gadget.h"
#include "SmmuStream.h"
#include "LogCursor.h"
#include "UsbInput.h"
#include "UsbInputParser.h"
#include "UsbNet.h"
#include "UsbHandoff.h"

using namespace pianousb;
using namespace y700usb;

extern "C" {
// Provided by kernel/0060-console-ring-and-panic-hook-for-y700-usb-console.patch.
uint64_t y700_usb_log_attach(uint8_t *buf, uint32_t cap);
uint32_t y700_usb_log_read(uint64_t *cursor, uint8_t *dst, uint32_t cap, uint64_t *lost);
void y700_usb_set_panic_drain(void (*fn)(void));
// Kernel PSCI SYSTEM_RESET path (same PE_halt_restart -> PSCI SYSTEM_RESET conduit as piano-reset-after).
void halt_all_cpus(boolean_t reboot) __attribute__((noreturn));
// The shared lock words, the kernel's (kernel/0070, docs/wifi-plan.md 9.2): the GCC vote word around the GPLL0 vote read-modify-write
// (0x52020; Y700A830, Y700Wifi and Y700Touch take it for theirs), the apps-SMMU word around the stream's bank choice and programming
// (Y700Wifi takes it for SID 0x1401's banks).
extern volatile uint32_t sm8750_gcc_vote_owner;
extern volatile uint32_t sm8750_apps_smmu_owner;
}

namespace {

// ----------------------------------------------------------------------------- boot-args
// Always parse into 64-bit integers so wide values like 0x100000001 cannot truncate to 1.
struct Args {
  uint64_t console;    // y700-usb-console: 0 off (default), 1 run, 2 pure read-only probe
  uint64_t cold;       // y700-usb-cold: 0 inherited only, 1 auto (default), 2 force
  uint64_t smmu;       // y700-usb-smmu: 1 setup bypass (default), 0 check-only
  uint64_t utmi;       // y700-usb-utmi: 1 UTMI-as-PIPE (default), 0 keep QSCRATCH
  int64_t  port;       // y700-usb-port: -1 keep (default), 0 C1 long-edge, 1 C2 short-edge
  uint64_t replay;     // y700-usb-replay: 1 replay from byte 0 (default), 0 from now
  uint64_t pid;        // y700-usb-pid: default 0x7004
  uint64_t trace;      // y700-usb-trace: default 64
  uint64_t pmicProbe;  // y700-usb-pmic-probe: 0 off (default), 1 opt-in SPMI observer query (mode 1 only)
  uint64_t pmicReset;  // y700-usb-pmic-reset: 0 off (default), 1 opt-in PM8550VE GPIO 6 release (mode 1 only)
  uint64_t input;      // y700-usb-input: 0 off (default), 1 virtual keyboard HID over CDC (mode 1 only)
  uint64_t inputDebug; // y700-usb-input-debug: 0 off (default), 1 log raw HID usage bytes + handleReport rc
  bool     inputDebugInvalid;
  uint64_t net;        // y700-usb-net: 0 off (default), exactly =1 the CDC-NCM network function (mode 1 only)
  bool     netInvalid;
  uint64_t netFifo;    // y700-usb-net-fifo: 1 (default) TX FIFO plan for the endpoints in use, 0 keep the reset's sizes
  uint64_t netTxFlow;  // y700-usb-net-txflow: 0 (default) drop on a full queue, exactly =1 stall and retry
  bool     netTxFlowInvalid;
  uint64_t handoff;    // y700-usb-handoff: 0 off (default), exactly =1 the controller may be lent to Y700UsbHostH2 (UsbHandoff.h)
  bool     handoffInvalid;
};

Args gArgs;
uint32_t gHandoffReclaims = 0;   // U4: reclaims begun (the hand-off below); a console open is logged with it

uint64_t bootArgU64(const char *name, uint64_t fallback)
{
  uint64_t v = fallback;
  if (!PE_parse_boot_argn(name, &v, sizeof v)) v = fallback;
  return v;
}

int64_t bootArgI64(const char *name, int64_t fallback)
{
  int64_t v = fallback;
  if (!PE_parse_boot_argn(name, &v, sizeof v)) v = fallback;
  return v;
}

Args readArgs()
{
  Args a{};
  a.console   = bootArgU64("y700-usb-console", 0);
  a.cold      = bootArgU64("y700-usb-cold", 1);
  a.smmu      = bootArgU64("y700-usb-smmu", 1);
  a.utmi      = bootArgU64("y700-usb-utmi", 1);
  a.port      = bootArgI64("y700-usb-port", -1);
  a.replay    = bootArgU64("y700-usb-replay", 1);
  a.pid       = bootArgU64("y700-usb-pid", kProduct);
  a.trace     = bootArgU64("y700-usb-trace", 64);
  a.pmicProbe  = bootArgU64("y700-usb-pmic-probe", 0);
  a.pmicReset  = bootArgU64("y700-usb-pmic-reset", 0);
  a.input      = bootArgU64("y700-usb-input", 0);
  a.inputDebug = y700usb::parseStrictBoolBootArg(PE_boot_args(), "y700-usb-input-debug", &a.inputDebugInvalid) ? 1ULL : 0ULL;
  a.net        = y700usb::parseStrictBoolBootArg(PE_boot_args(), "y700-usb-net", &a.netInvalid) ? 1ULL : 0ULL;
  a.netFifo    = bootArgU64("y700-usb-net-fifo", 1);
  a.netTxFlow  = y700usb::parseStrictBoolBootArg(PE_boot_args(), "y700-usb-net-txflow", &a.netTxFlowInvalid) ? 1ULL : 0ULL;
  a.handoff    = y700usb::parseStrictBoolBootArg(PE_boot_args(), "y700-usb-handoff", &a.handoffInvalid) ? 1ULL : 0ULL;
  return a;
}

// ----------------------------------------------------------------------------- platform guard (QEMU vs Y700)
constexpr uint64_t kSm8750TimerHz = 19200000ULL;

bool isY700Hardware(uint64_t *outFrq, uint64_t *outMainBase)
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
  if (outFrq) *outFrq = frq;
  if (outMainBase) *outMainBase = mainBase;

  // Emulator check: virtio-gpu or QEMU 62.5 MHz timer / low DRAM (< 4 GiB) has no SM8750 USB MMIO.
  if (IORegistryEntry *vgpu = IORegistryEntry::fromPath("/arm-io/virtio-gpu", gIODTPlane)) {
    vgpu->release();
    return false;
  }
  return frq == kSm8750TimerHz && mainBase >= 0x800000000ULL;
}

// ----------------------------------------------------------------------------- MMIO helpers
// Explicit ldr/str so stores never use wzr (Qualcomm SMMU trapped registers require a GPR).
inline uint32_t rd32(uintptr_t a)
{
  uint32_t v;
  __asm__ volatile("ldr %w0, [%1]" : "=r"(v) : "r"(a) : "memory");
  return v;
}

inline void wr32(uintptr_t a, uint32_t v)
{
  __asm__ volatile("str %w0, [%1]" :: "r"(v), "r"(a) : "memory");
}

inline void dsb() { __asm__ volatile("dsb sy" ::: "memory"); }

struct Region {
  IOMemoryMap *map;
  uintptr_t va;
};

bool mapRegion(Region &r, uint64_t pa, uint64_t bytes, IOOptionBits cache = kIOMapInhibitCache)
{
  if (r.va) return true;
  const uint64_t base = pa & ~0xfffULL;
  const uint64_t len  = ((pa + bytes + 0xfffULL) & ~0xfffULL) - base;
  IODeviceMemory *m = IODeviceMemory::withRange(base, len);
  r.map = m ? m->map(kIOMapAnywhere | cache) : nullptr;
  if (m) m->release();
  r.va = r.map ? uintptr_t(r.map->getVirtualAddress()) + uintptr_t(pa - base) : 0;
  return r.va != 0;
}

uint64_t nowNs()
{
  uint64_t ns = 0;
  absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
  return ns;
}

void logDirect(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void logDirect(const char *fmt, ...)
{
  char line[256];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(line, sizeof line, fmt, ap);
  va_end(ap);
  IOLog("Y700Usb: %s\n", line);
}

// ----------------------------------------------------------------------------- byte ring
struct ByteRing {
  uint8_t *buf;
  uint32_t cap;
  uint32_t head;
  uint32_t tail;
  uint64_t dropped;

  bool alloc(uint32_t bytes)
  {
    buf = static_cast<uint8_t *>(IOMallocData(bytes));
    cap = buf ? bytes : 0;
    head = tail = 0;
    dropped = 0;
    return buf != nullptr;
  }

  uint32_t used() const { return head - tail; }
  uint32_t space() const { return cap - used(); }

  uint32_t put(const uint8_t *src, uint32_t n)
  {
    const uint32_t take = n < space() ? n : space();
    for (uint32_t i = 0; i < take; ++i) buf[(head + i) % cap] = src[i];
    head += take;
    if (take < n) dropped += (n - take);
    return take;
  }

  uint32_t get(uint8_t *dst, uint32_t n)
  {
    const uint32_t take = n < used() ? n : used();
    for (uint32_t i = 0; i < take; ++i) dst[i] = buf[(tail + i) % cap];
    tail += take;
    return take;
  }
};

// ----------------------------------------------------------------------------- global state
Region gGccUsb, gGccQusb, gGccPll, gGccVote, gTcsrUsb2, gDwc, gQs, gM31, gSmmu, gTlmm29;
IOBufferMemoryDescriptor *gDma;
IOMemoryMap *gDmaMap;
uint8_t *gDmaVa;
uint64_t gDmaPa;
IOLock *gLock;
ByteRing gTxRing;
ByteRing gNoteRing;

volatile uint32_t gRoleSeen = 0xffu, gRoleRefused = 0, gRoleRefusedFirst = 0;
volatile uint32_t gUsbBusy = 0;
volatile uint32_t gUsbActive = 0;
volatile int32_t  gUsbOwnerState = 0;  // 0=idle, 1=running, 2=stopping
IOService        *gUsbOwner = nullptr;
volatile uint32_t gUsbWorkerDone = 1;
volatile uint32_t gNoteStop = 0;
volatile uint32_t gNoteDone = 1;
uint32_t gSnpsId = 0;
uint16_t gLineState = 0;
bool gHostSeen = false;
bool gFirstOpenDone = false;
uint64_t gLogCursor = 0;
uint64_t gLogLost = 0;
uint64_t gStreamedBytes = 0;
uint32_t gLastDsts = 0xffffffffu;
uint32_t gRecoveries = 0;

// Fallback log reader (pstore-console / msgbufp) if kernel/0060 ring has no data.
struct FallbackLog {
  Region map;
  const volatile uint32_t *hdr;
  const volatile uint8_t *data;
  uint32_t cap, startWord, sizeWord;
  bool ok, msgbuf;
  LogCursor cur;

  uint32_t start() const
  {
    if (msgbuf) return msgbufp ? uint32_t(msgbufp->msg_bufx) % cap : 0;
    return hdr[startWord] % cap;
  }
  uint32_t size() const
  {
    if (msgbuf) return cap;
    const uint32_t s = hdr[sizeWord];
    return s > cap ? cap : s;
  }
  uint8_t at(uint32_t i) const { return msgbuf ? uint8_t(msgbufp->msg_bufc[i]) : data[i]; }
};
FallbackLog gFallbackLog;
bool gUseKernelRing = true;

// Deferred note logging so IOLog never stalls DWC3 EP0 control transfers.
// Never acquires gLock during panic.
void noteLater(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void noteLater(const char *fmt, ...)
{
  if (panic_active()) return;
  char line[224];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(line, sizeof line - 1, fmt, ap);
  va_end(ap);
  if (n <= 0) return;
  if (n >= int(sizeof line) - 1) n = int(sizeof line) - 2;
  line[n++] = '\n';
  if (!gLock || !gNoteRing.buf) {
    line[n - 1] = 0;
    IOLog("Y700Usb: %s\n", line);
    return;
  }
  IOLockLock(gLock);
  gNoteRing.put(reinterpret_cast<const uint8_t *>(line), uint32_t(n));
  IOLockWakeup(gLock, &gNoteRing, false);
  IOLockUnlock(gLock);
}

void noteThread(void *, wait_result_t)
{
  char line[256];
  uint32_t len = 0;
  for (;;) {
    uint8_t tmp[256];
    IOLockLock(gLock);
    while (!gNoteRing.used() && !__atomic_load_n(&gNoteStop, __ATOMIC_ACQUIRE)) {
      IOLockSleep(gLock, &gNoteRing, THREAD_UNINT);
    }
    const uint32_t n = gNoteRing.get(tmp, sizeof tmp);
    const bool stopping = (n == 0 && __atomic_load_n(&gNoteStop, __ATOMIC_ACQUIRE) != 0);
    IOLockUnlock(gLock);
    if (stopping) break;
    for (uint32_t i = 0; i < n; ++i) {
      if (tmp[i] == '\n' || len + 1 >= sizeof line) {
        line[len] = 0;
        if (len) IOLog("Y700Usb: %s\n", line);
        len = 0;
      } else {
        line[len++] = char(tmp[i]);
      }
    }
  }
  if (len) {
    line[len] = 0;
    IOLog("Y700Usb: %s\n", line);
  }
  __atomic_store_n(&gNoteDone, 1u, __ATOMIC_RELEASE);
  thread_terminate(current_thread());
}

// ----------------------------------------------------------------------------- GCC / DWC3 MMIO
uint32_t gccRd(uint32_t off)
{
  if (off >= 0x39000u && off < 0x3a000u && gGccUsb.va)  return rd32(gGccUsb.va + (off - 0x39000u));
  if (off >= 0x12000u && off < 0x13000u && gGccQusb.va) return rd32(gGccQusb.va + (off - 0x12000u));
  if (off < 0x1000u && gGccPll.va)                      return rd32(gGccPll.va + off);
  if (off >= 0x52000u && off < 0x53000u && gGccVote.va) return rd32(gGccVote.va + (off - 0x52000u));
  return 0;
}

void gccWr(uint32_t off, uint32_t v)
{
  if (off >= 0x39000u && off < 0x3a000u && gGccUsb.va)       wr32(gGccUsb.va + (off - 0x39000u), v);
  else if (off >= 0x12000u && off < 0x13000u && gGccQusb.va) wr32(gGccQusb.va + (off - 0x12000u), v);
  else if (off >= 0x52000u && off < 0x53000u && gGccVote.va) wr32(gGccVote.va + (off - 0x52000u), v);
  dsb();
}

bool waitGcc(uint32_t off, uint32_t mask, uint32_t want, unsigned us)
{
  for (unsigned w = 0; w < us; w += 10) {
    if ((gccRd(off) & mask) == want) return true;
    IODelay(10);
  }
  return (gccRd(off) & mask) == want;
}

static constexpr uint32_t kUsbBranches[] = {
  kGccCfgNocUsb3Axi, kGccAggreUsb3Axi, kGccUsb30Master, kGccUsb30Sleep, kGccUsb30MockUtmi,
};

bool glueClocked()
{
  const uint32_t gdsc = gccRd(kGccUsb30Gdsc);
  if (!(gdsc & kGdscPwrOn) || (gdsc & kGdscSwCollapse)) return false;
  for (uint32_t b : kUsbBranches) {
    if (gccRd(b) & kCbcrClkOff) return false;
  }
  return true;
}

bool roleAllows(uint32_t off)
{
  const uint32_t role = __atomic_load_n(&gRoleSeen, __ATOMIC_RELAXED);
  if ((dwc3::isDeviceReg(off) && role != dwc3::ROLE_DEVICE) ||
      (dwc3::isXhciReg(off) && role != dwc3::ROLE_HOST)) {
    if (__atomic_fetch_add(&gRoleRefused, 1u, __ATOMIC_RELAXED) == 0) gRoleRefusedFirst = off;
    return false;
  }
  return true;
}

uint32_t coreRd(uint32_t off)
{
  if (!roleAllows(off)) return 0;
  const uint32_t v = rd32(gDwc.va + off);
  if (off == dwc3::GCTL) __atomic_store_n(&gRoleSeen, dwc3::roleOf(v), __ATOMIC_RELAXED);
  return v;
}

void coreWr(uint32_t off, uint32_t v)
{
  if (!roleAllows(off)) return;
  wr32(gDwc.va + off, v);
  dsb();
  if (off == dwc3::GCTL) __atomic_store_n(&gRoleSeen, dwc3::roleOf(v), __ATOMIC_RELAXED);
}

bool isDwc3Id(uint32_t id)
{
  const uint32_t ip = id >> 16;
  return ip == 0x5533u || ip == 0x3331u || ip == 0x3332u;
}

// Map only GCC, TCSR, and TLMM first; DWC3/QSCRATCH/M31 are mapped lazily only when clocked
// (or when active mode enables clocks).
bool mapClockRegions(bool readOnly)
{
  const IOOptionBits opts = kIOMapInhibitCache | (readOnly ? kIOMapReadOnly : 0);
  return mapRegion(gGccUsb,   kGcc + 0x39000ULL, 0x1000U, opts) &&
         mapRegion(gGccQusb,  kGcc + 0x12000ULL, 0x1000U, opts) &&
         mapRegion(gGccPll,   kGcc + 0x00000ULL, 0x1000U, opts) &&
         mapRegion(gGccVote,  kGcc + 0x52000ULL, 0x1000U, opts) &&
         mapRegion(gTcsrUsb2, kTcsrUsb2ClkRef,   0x10U,   opts) &&
         mapRegion(gTlmm29,   kTlmmGpio29,       0x10U,   opts);
}

bool mapDwcAndPhyRegions(bool readOnly)
{
  const IOOptionBits opts = kIOMapInhibitCache | (readOnly ? kIOMapReadOnly : 0);
  return mapRegion(gDwc, kDwc3,     kDwc3Bytes,     opts) &&
         mapRegion(gQs,  kQscratch, kQscratchBytes, opts) &&
         mapRegion(gM31, kM31,      kM31Bytes,      opts);
}

// ----------------------------------------------------------------------------- hardware probe
// When readOnly == true (y700-usb-console=2): strictly ZERO writes anywhere (no SPMI observer!).
struct HwSnapshot {
  bool clocked;
  bool rcgOk;
  bool tcsrOk;
  bool coreOk;
  bool deviceRole;
  bool phyOk;
  uint32_t gdsc, cfgNoc, aggre, master, sleepClk, mockUtmi, masterCfg, mockCfg, gpll0, tcsr;
  uint32_t snpsId, gctl, gsts, qsGen, qsHs, qsSs;
  uint8_t  phyUtmi0, phyPor, phyCommon0, phyHs2, phyOverride;
  uint32_t gpio29Ctl, gpio29Io;
  PmicGpioState pmic6;
};

HwSnapshot probeHardware(bool readOnly, bool queryPmic)
{
  HwSnapshot s{};
  s.gdsc      = gccRd(kGccUsb30Gdsc);
  s.cfgNoc    = gccRd(kGccCfgNocUsb3Axi);
  s.aggre     = gccRd(kGccAggreUsb3Axi);
  s.master    = gccRd(kGccUsb30Master);
  s.sleepClk  = gccRd(kGccUsb30Sleep);
  s.mockUtmi  = gccRd(kGccUsb30MockUtmi);
  s.masterCfg = gccRd(kGccUsb30MasterRcg + 4);
  s.mockCfg   = gccRd(kGccUsb30MockUtmiRcg + 4);
  s.gpll0     = gccRd(kGccGpll0Mode);
  s.tcsr      = rd32(gTcsrUsb2.va);
  s.clocked   = glueClocked();
  s.rcgOk     = ((s.masterCfg & kRcgCfgMask) == kRcgMasterCfg) &&
                ((s.mockCfg & kRcgCfgMask) == kRcgMockUtmiCfg);
  s.tcsrOk    = (s.tcsr & 1u) != 0;

  logDirect("GCC: gdsc=%08x master=%08x cfg_noc=%08x aggre=%08x sleep=%08x mock=%08x rcg=(%08x,%08x) gpll0=%08x tcsr_usb2=%08x (%s)",
            s.gdsc, s.master, s.cfgNoc, s.aggre, s.sleepClk, s.mockUtmi, s.masterCfg, s.mockCfg, s.gpll0, s.tcsr,
            s.clocked ? "clocks on" : "clocks off");

  if (s.clocked && mapDwcAndPhyRegions(readOnly)) {
    s.snpsId = coreRd(dwc3::GSNPSID);
    s.gctl   = coreRd(dwc3::GCTL);
    s.gsts   = coreRd(dwc3::GSTS);
    s.qsGen  = rd32(gQs.va + kQsGeneralCfg);
    s.qsHs   = rd32(gQs.va + kQsHsPhyCtrl);
    s.qsSs   = rd32(gQs.va + kQsSsPhyCtrl);
    s.coreOk = isDwc3Id(s.snpsId);
    s.deviceRole = s.coreOk && y700usb::handoffSnapshotDevice(gArgs.handoff == 1ULL, s.gctl, s.gsts);   // Codex round 9 P0-1
    uint32_t dctl = 0, dsts = 0;
    if (s.deviceRole) {
      dctl = coreRd(dwc3::DCTL);
      dsts = coreRd(dwc3::DSTS);
    }
    logDirect("DWC3: id=%08x gctl=%08x (role=%u) gsts=%08x dctl=%08x dsts=%08x qscratch=(gen=%08x hs=%08x ss=%08x)",
              s.snpsId, s.gctl, dwc3::roleOf(s.gctl), s.gsts, dctl, dsts, s.qsGen, s.qsHs, s.qsSs);

    if (s.tcsrOk) {
      s.phyUtmi0    = uint8_t(rd32(gM31.va + kM31UtmiCtrl0));
      s.phyPor      = uint8_t(rd32(gM31.va + kM31Por));
      s.phyCommon0  = uint8_t(rd32(gM31.va + kM31Common0));
      s.phyHs2      = uint8_t(rd32(gM31.va + kM31HsCtrl2));
      s.phyOverride = uint8_t(rd32(gM31.va + kM31Override));
      s.phyOk       = (s.phyPor == 0) && ((s.phyCommon0 & 0x02u) != 0);
      logDirect("M31 PHY: utmi0=%02x por=%02x common0=%02x hs_ctrl2=%02x override=%02x (%s)",
                s.phyUtmi0, s.phyPor, s.phyCommon0, s.phyHs2, s.phyOverride, s.phyOk ? "ready" : "needs init");
    } else {
      logDirect("M31 PHY: clocks off (tcsr_usb2=%08x); skipping M31 PHY read", s.tcsr);
    }
  } else {
    logDirect("DWC3/PHY: clocks off; skipping DWC3, QSCRATCH, and M31 PHY reads");
  }

  s.gpio29Ctl = rd32(gTlmm29.va + 0);
  s.gpio29Io  = rd32(gTlmm29.va + 4);
  const bool gpio29Out = (s.gpio29Ctl & kTlmmCfgOe) != 0 && (s.gpio29Ctl & kTlmmCfgFuncMask) == 0;
  const bool gpio29High = (s.gpio29Io & kTlmmIoOut) != 0;
  logDirect("TLMM GPIO29 (port mux): ctl=%08x io=%08x (%s)",
            s.gpio29Ctl, s.gpio29Io,
            !gpio29Out ? "not GPIO output" : gpio29High ? "C2 short-edge (high)" : "C1 long-edge (low)");

  // SPMI observer writes a command word per read; skip in read-only mode (=2) and unless opted in.
  if (!readOnly && queryPmic) {
    s.pmic6 = inspectPtn3222Reset();
    if (s.pmic6.found && s.pmic6.regsRead) {
      logDirect("PM8550VE GPIO6 (PTN3222 reset, PPID 0x%03x): apid=%u owner=EE%u type=%02x/%02x regs=%02x %02x %02x %02x %02x %02x (%s)",
                kPtnResetPpid, s.pmic6.apid, s.pmic6.owner, s.pmic6.type, s.pmic6.subtype,
                s.pmic6.regs[0], s.pmic6.regs[1], s.pmic6.regs[2], s.pmic6.regs[3], s.pmic6.regs[4], s.pmic6.regs[5],
                s.pmic6.released() ? "reset released" : "reset ASSERTED/disabled");
    } else {
      logDirect("PM8550VE GPIO6 (PPID 0x%03x): spmiOk=%u found=%u apid=%u owner=%u regsRead=%u",
                kPtnResetPpid, s.pmic6.spmiOk, s.pmic6.found, s.pmic6.apid, s.pmic6.owner, s.pmic6.regsRead);
    }
  } else {
    logDirect("PM8550VE GPIO6: skipped (zero SPMI writes in %s)",
              readOnly ? "read-only probe" : "default mode without y700-usb-pmic-probe=1/pmic-reset=1");
  }
  return s;
}

// ----------------------------------------------------------------------------- cold bringup (non-PMIC)
bool configRcg(uint32_t cmdOff, uint32_t cfgVal)
{
  const uint32_t cur = gccRd(cmdOff + 4);
  if ((cur & kRcgCfgMask) == cfgVal) return true;
  gccWr(cmdOff + 4, (cur & ~kRcgCfgMask) | cfgVal);
  gccWr(cmdOff, gccRd(cmdOff) | kRcgUpdate);
  return waitGcc(cmdOff, kRcgUpdate, 0, 5000);
}

// Tags of this driver in the shared words. The GCC word: the GPU core's steps (every 10 us, at most 50 ms); the SMMU word: refA
// Sm8750SmmuLock.h's (every 5 us, at most 2.5 s). Both fail closed: without the word nothing is written (the cold bring-up or the
// stream's set-up stops, logged; the console then stays off). Nothing is logged while a word is held.
constexpr uint32_t kGccVoteTag = 0x55534230U, kSmmuTag = 0x55534230U;   // "USB0"
bool lockTake(volatile uint32_t *word, uint32_t tag, unsigned stepUs, unsigned steps)
{
  for (unsigned i = 0; i < steps; ++i) {
    uint32_t expected = 0;
    if (__atomic_compare_exchange_n(word, &expected, tag, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return true;
    IODelay(stepUs);
  }
  return false;
}
void lockGive(volatile uint32_t *word, uint32_t tag)
{
  uint32_t expected = tag;
  __atomic_compare_exchange_n(word, &expected, 0U, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
}

bool enableClocksAndRcgs()
{
  if (!(gccRd(kGccGpll0Mode) & kPllLockDet)) {
    if (!lockTake(&sm8750_gcc_vote_owner, kGccVoteTag, 10, 5000)) {
      logDirect("GCC: the vote word stayed held by %#x for 50 ms; GPLL0 not voted, cold bring-up stops", sm8750_gcc_vote_owner);
      return false;
    }
    gccWr(kGccGpllVote, gccRd(kGccGpllVote) | kGpll0Vote);
    lockGive(&sm8750_gcc_vote_owner, kGccVoteTag);
    if (!waitGcc(kGccGpll0Mode, kPllLockDet, kPllLockDet, 10000)) {
      logDirect("GCC: GPLL0 failed to lock (%08x)", gccRd(kGccGpll0Mode));
      return false;
    }
  }
  uint32_t gdsc = gccRd(kGccUsb30Gdsc);
  if (!(gdsc & kGdscPwrOn) || (gdsc & kGdscSwCollapse)) {
    gccWr(kGccUsb30Gdsc, (gdsc & ~kGdscSwCollapse) | kGdscRetainFf);
    if (!waitGcc(kGccUsb30Gdsc, kGdscPwrOn, kGdscPwrOn, 100000)) {
      logDirect("GCC: USB30 GDSC failed to power on (%08x)", gccRd(kGccUsb30Gdsc));
      return false;
    }
  }
  if (!configRcg(kGccUsb30MasterRcg, kRcgMasterCfg) ||
      !configRcg(kGccUsb30MockUtmiRcg, kRcgMockUtmiCfg)) {
    logDirect("GCC: RCG update failed (master=%08x mock=%08x)",
              gccRd(kGccUsb30MasterRcg + 4), gccRd(kGccUsb30MockUtmiRcg + 4));
    return false;
  }
  for (uint32_t b : kUsbBranches) {
    const uint32_t v = gccRd(b);
    if (!(v & kCbcrClkOff)) continue;
    gccWr(b, v | kCbcrClkEnable);
    if (!waitGcc(b, kCbcrClkOff, 0, 10000)) {
      logDirect("GCC: branch %#x stayed off (%08x)", b, gccRd(b));
      return false;
    }
  }
  if (!(rd32(gTcsrUsb2.va) & 1u)) {
    wr32(gTcsrUsb2.va, rd32(gTcsrUsb2.va) | 1u);
    dsb();
  }
  logDirect("GCC: clocks enabled (gdsc=%08x master=%08x tcsr_usb2=%08x)",
            gccRd(kGccUsb30Gdsc), gccRd(kGccUsb30Master), rd32(gTcsrUsb2.va));
  return glueClocked();
}

bool blockResetDwc3()
{
  gccWr(kGccUsb30Bcr, gccRd(kGccUsb30Bcr) | 1u);
  IODelay(20);
  gccWr(kGccUsb30Bcr, gccRd(kGccUsb30Bcr) & ~1u);
  IOSleep(1);
  __atomic_store_n(&gRoleSeen, 0xffu, __ATOMIC_RELAXED);
  const uint32_t id = coreRd(dwc3::GSNPSID);
  const uint32_t gctl = coreRd(dwc3::GCTL);
  logDirect("DWC3: USB30_PRIM_BCR done: id=%08x gctl=%08x (role=%u)", id, gctl, dwc3::roleOf(gctl));
  return isDwc3Id(id);
}

// Not in a hand-off boot (ensureDeviceRole below): it resets the block in GCC, halts an xHCI and stores GCTL.
bool recoverDeviceRole(bool gdscWasCollapsed)
{
  using namespace dwc3;
  uint32_t gctl = coreRd(GCTL);
  uint32_t role = roleOf(gctl);
  if (role == ROLE_DEVICE && !gdscWasCollapsed) return true;

  if (role == ROLE_HOST) {
    const uint32_t cap = coreRd(0) & 0xffu;
    if (cap >= 0x20u && (cap & 3u) == 0) {
      const uint32_t cmd = coreRd(cap);
      uint32_t sts = coreRd(cap + 4);
      if ((cmd & 1u) || !(sts & 1u)) {
        coreWr(cap, cmd & ~(1u | 4u));
        for (unsigned w = 0; w < 100000 && !(coreRd(cap + 4) & 1u); w += 100) IODelay(100);
        sts = coreRd(cap + 4);
        if (!(sts & 1u)) {
          logDirect("DWC3: xHCI failed to halt (usbcmd=%08x usbsts=%08x); refusing reset", cmd, sts);
          return false;
        }
      }
      logDirect("DWC3: xHCI halted cleanly (cap=%#x usbsts=%08x)", cap, sts);
    }
  }

  if (gdscWasCollapsed || role != ROLE_DEVICE) {
    if (!blockResetDwc3()) return false;
    gctl = coreRd(GCTL);
    role = roleOf(gctl);
    if (role != ROLE_DEVICE) {
      coreWr(GUSB2PHYCFG, coreRd(GUSB2PHYCFG) & ~(GUSB2PHYCFG_SUSPHY | GUSB2PHYCFG_ENBLSLPM));
      coreWr(GUSB3PIPECTL, coreRd(GUSB3PIPECTL) & ~GUSB3PIPECTL_SUSPHY);
      coreWr(GCTL, (gctl & ~GCTL_PRTCAPDIR_MASK) | GCTL_PRTCAP_DEVICE);
      for (unsigned w = 0; w < 10000 && (coreRd(GSTS) & GSTS_CURMOD_MASK) != GSTS_CURMOD_DEVICE; w += 100) IODelay(100);
      gctl = coreRd(GCTL);
      role = roleOf(gctl);
    }
  }
  if (role != ROLE_DEVICE) {
    logDirect("DWC3: failed to enter device role (gctl=%08x gsts=%08x)", gctl, coreRd(GSTS));
    return false;
  }
  return true;
}

bool ensureDeviceRole(bool gdscWasCollapsed)
{
  struct {
    uint32_t rd(uint32_t off) { return coreRd(off); }
  } core;
  const bool handoff = gArgs.handoff == 1ULL;
  const bool ok = y700usb::handoffEnsureRole(core, handoff, [&] { return recoverDeviceRole(gdscWasCollapsed); });
  if (!ok && handoff) {
    __atomic_store_n(&gRoleSeen, 0xffu, __ATOMIC_RELAXED);   // no device register from here on
    logDirect("DWC3: hand-off boot: GCTL and GSTS do not both read device mode: stopping (no role change, no block reset)");
  }
  return ok;
}

void initM31Phy()
{
  gccWr(kGccQusb2PhyBcr, gccRd(kGccQusb2PhyBcr) | 1u);
  IODelay(10);
  gccWr(kGccQusb2PhyBcr, gccRd(kGccQusb2PhyBcr) & ~1u);
  IODelay(10);
  for (const RegWrite &w : kM31Init) {
    if (w.offset == kDelay) {
      IODelay(w.value);
    } else {
      wr32(gM31.va + w.offset, w.value);
      dsb();
    }
  }
  logDirect("M31 PHY: initialized (utmi0=%02x por=%02x common0=%02x hs_ctrl2=%02x override=%02x)",
            uint8_t(rd32(gM31.va + kM31UtmiCtrl0)), uint8_t(rd32(gM31.va + kM31Por)),
            uint8_t(rd32(gM31.va + kM31Common0)), uint8_t(rd32(gM31.va + kM31HsCtrl2)),
            uint8_t(rd32(gM31.va + kM31Override)));
}

void selectUtmiClock()
{
  const uintptr_t cfg = gQs.va + kQsGeneralCfg;
  wr32(cfg, rd32(cfg) | kQsPipeUtmiClkDis); dsb();
  IODelay(100);
  wr32(cfg, rd32(cfg) | kQsPipeUtmiClkSel | kQsPipe3PhystatusSw); dsb();
  IODelay(100);
  wr32(cfg, rd32(cfg) & ~kQsPipeUtmiClkDis); dsb();
  logDirect("QSCRATCH: UTMI-as-PIPE selected (general_cfg=%08x)", rd32(cfg));
}

void setSessionValid()
{
  const uintptr_t hs = gQs.va + kQsHsPhyCtrl;
  const uintptr_t ss = gQs.va + kQsSsPhyCtrl;
  wr32(ss, rd32(ss) | kQsLane0PwrPresent); dsb();
  wr32(hs, rd32(hs) | kQsUtmiOtgVbusValid | kQsSwSessvldSel); dsb();
  logDirect("QSCRATCH: session valid override (hs=%08x ss=%08x)", rd32(hs), rd32(ss));
}

void maybeSetPortMux()
{
  if (gArgs.port != 0 && gArgs.port != 1) return;
  uint32_t ctl = rd32(gTlmm29.va + 0);
  ctl = (ctl & ~kTlmmCfgFuncMask) | kTlmmCfgOe;
  wr32(gTlmm29.va + 0, ctl);
  wr32(gTlmm29.va + 4, gArgs.port ? kTlmmIoOut : 0u);
  dsb();
  logDirect("TLMM GPIO29: forced %s (ctl=%08x io=%08x)",
            gArgs.port ? "C2 short-edge (high)" : "C1 long-edge (low)",
            rd32(gTlmm29.va + 0), rd32(gTlmm29.va + 4));
}

// ----------------------------------------------------------------------------- SMMU SID 0x40
bool setupSmmu()
{
  if (!mapRegion(gSmmu, kSmmu, kSmmuBytes)) {
    logDirect("SMMU: failed to map 0x%llx", (unsigned long long)kSmmu);
    return false;
  }
  auto smmuRd = [](uint32_t off) -> uint32_t { return rd32(gSmmu.va + off); };
  auto smmuWr = [](uint32_t off, uint32_t v) { wr32(gSmmu.va + off, v); dsb(); };

  // The plan (which bank is free) and its programming under the apps-SMMU word, so that Y700Wifi never picks the same bank between them;
  // the lines are logged after the word is given back.
  if (!lockTake(&sm8750_apps_smmu_owner, kSmmuTag, 5, 500000)) {
    logDirect("SMMU: the apps-SMMU word stayed held by %#x for 2.5 s; SID 0x%x not touched, refusing DMA", sm8750_apps_smmu_owner, kUsbStream);
    return false;
  }
  const SmmuPlan plan = planSmmuStream(kUsbStream, kSmmuBytes, smmuRd);
  const bool program = !plan.error && !plan.keep && gArgs.smmu;
  const char *err = nullptr;
  if (program) {
    const uint64_t deadline = nowNs() + 100000000ULL;
    err = applySmmuStream(plan, kUsbStream, smmuRd, smmuWr, [deadline] { return nowNs() >= deadline; });
  }
  const uint32_t smrNow = plan.error ? 0 : smmuRd(0x800 + 4 * plan.slot), s2crNow = plan.error ? 0 : smmuRd(0xc00 + 4 * plan.slot);
  lockGive(&sm8750_apps_smmu_owner, kSmmuTag);
  logDirect("SMMU SID 0x%x: groups=%u banks=%u pages=%u %s slot=%u bank=%u keep=%u (smr=%08x s2cr=%08x cba2r=%08x)%s%s",
            kUsbStream, plan.groups, plan.banks, plan.pages,
            plan.reuse ? "reuse" : "alloc", plan.slot, plan.bank, plan.keep,
            plan.smr, plan.s2cr, plan.cba2r,
            plan.error ? " err=" : "", plan.error ? plan.error : "");
  if (plan.error) return false;
  if (plan.keep) return true;
  if (!gArgs.smmu) {
    logDirect("SMMU: y700-usb-smmu=0 and SID 0x%x is not already VA64 bypass; refusing DMA", kUsbStream);
    return false;
  }
  if (err) {
    logDirect("SMMU: applySmmuStream failed: %s", err);
    return false;
  }
  logDirect("SMMU: SID 0x%x mapped to VA64 bypass bank %u (smr=%08x s2cr=%08x)", kUsbStream, plan.bank, smrNow, s2crNow);
  return true;
}

// ----------------------------------------------------------------------------- DMA allocation
bool allocDma()
{
  if (gDmaVa) return true;
  gDma = IOBufferMemoryDescriptor::inTaskWithOptions(
      kernel_task,
      IOOptionBits(kIODirectionInOut) | IOOptionBits(kIOMemoryPhysicallyContiguous) | IOOptionBits(kIOMemoryMapperNone),
      Layout::kBytes, 0x1000);
  if (!gDma) return false;
  IOByteCount contiguous = 0;
  gDmaPa = gDma->getPhysicalSegment(0, &contiguous, kIOMemoryMapperNone);
  uint8_t *cached = static_cast<uint8_t *>(gDma->getBytesNoCopy());
  if (!gDmaPa || (gDmaPa & 0xfffULL) || contiguous < Layout::kBytes || !cached) return false;
  bzero(cached, Layout::kBytes);
  for (uint32_t off = 0; off < Layout::kBytes; off += 64) {
    __asm__ volatile("dc civac, %0" :: "r"(cached + off) : "memory");
  }
  dsb();
  gDmaMap = gDma->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapWriteCombineCache);
  gDmaVa = gDmaMap ? reinterpret_cast<uint8_t *>(gDmaMap->getVirtualAddress()) : nullptr;
  logDirect("DMA: pa=%#llx (+%#x) va=%p", (unsigned long long)gDmaPa, Layout::kBytes, gDmaVa);
  return gDmaVa != nullptr;
}

// ----------------------------------------------------------------------------- log ingestion & commands
void initFallbackLog()
{
  uint64_t base = 0, bytes = 0x10000;
  if (PE_parse_boot_argn("pstore-console", &base, sizeof base) && base) {
    (void)PE_parse_boot_argn("pstore-console-size", &bytes, sizeof bytes);
    if (bytes >= 0x10000 && bytes <= 0x1000000 && mapRegion(gFallbackLog.map, base, bytes, kIOMapWriteCombineCache)) {
      gFallbackLog.hdr = reinterpret_cast<const volatile uint32_t *>(gFallbackLog.map.va);
      if (gFallbackLog.hdr[0] == 0x43474244u) {  // "DBGC"
        gFallbackLog.data = reinterpret_cast<const volatile uint8_t *>(gFallbackLog.map.va + 12);
        gFallbackLog.cap = uint32_t(bytes - 12);
        gFallbackLog.startWord = 1;
        gFallbackLog.sizeWord = 2;
        gFallbackLog.ok = true;
      }
    }
  }
  if (!gFallbackLog.ok && msgbufp && msgbufp->msg_size > 0 && msgbufp->msg_bufc) {
    gFallbackLog.msgbuf = true;
    gFallbackLog.cap = uint32_t(msgbufp->msg_size);
    gFallbackLog.ok = true;
  }
  if (gFallbackLog.ok) {
    gFallbackLog.cur.init(gFallbackLog.cap, gFallbackLog.start(), gFallbackLog.size(), nowNs() / 1000);
  }
}

void txPushText(const char *s, size_t n)
{
  uint8_t out[256];
  size_t i = 0;
  while (i < n) {
    uint32_t m = 0;
    while (i < n && m + 2 <= sizeof out) {
      const char c = s[i++];
      if (c == '\n') out[m++] = '\r';
      out[m++] = uint8_t(c);
    }
    if (m) gTxRing.put(out, m);
  }
}

void txPrintf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void txPrintf(const char *fmt, ...)
{
  char buf[256];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  if (n > 0) txPushText(buf, size_t(n < int(sizeof buf) ? n : int(sizeof buf) - 1));
}

void feedKernelLogToTx()
{
  if (!(gLineState & 1u)) return;
  if (gTxRing.space() < 1024) return;

  if (gUseKernelRing) {
    uint8_t tmp[512];
    for (unsigned iter = 0; iter < 16 && gTxRing.space() >= 1024; ++iter) {
      const uint32_t n = y700_usb_log_read(&gLogCursor, tmp, sizeof tmp, &gLogLost);
      if (!n) break;
      txPushText(reinterpret_cast<const char *>(tmp), n);
    }
    return;
  }

  if (gFallbackLog.ok) {
    gFallbackLog.cur.sync(gFallbackLog.start(), nowNs() / 1000);
    const uint32_t avail = gFallbackLog.cur.readable();
    const uint32_t take = avail < 512u ? avail : 512u;
    if (take) {
      uint8_t tmp[512];
      for (uint32_t i = 0; i < take; ++i) {
        tmp[i] = gFallbackLog.at(gFallbackLog.cur.index(gFallbackLog.cur.sent + i));
      }
      gFallbackLog.cur.consume(take);
      txPushText(reinterpret_cast<const char *>(tmp), take);
    }
  }
}

struct Y700Hal;
Gadget<Y700Hal> gGadget;

y700usb::CdcLineCollector gCmdLine;
volatile uint32_t gResetRequested = 0;

// Reset all per-session console/input state (called on start, stop, ANY DTR change,
// gadget bind, and gadget recovery) so an unfinished `type <secret>` can never carry over.
void resetConsoleSessionState(bool notifyInput)
{
  gCmdLine.reset();
  if (notifyInput && gArgs.input == 1ULL) {
    y700usb::inputOnDisconnect();
  }
}

void handleConsoleCommand(const char *cmd, unsigned len, bool hasBadByte)
{
  // Always intercept reserved USB input verbs (type/key/release/input-status) BEFORE the generic
  // console parser so a disabled/stopping input state can NEVER echo plaintext (e.g. passwords).
  const bool isInputVerb = y700usb::isReservedInputVerb(cmd, len);
  if (isInputVerb) {
    if (gArgs.input == 1ULL && y700usb::inputActive()) {
      char reply[320] = {};  // input-status with the K5g mouse counters is longer than 192
      if (y700usb::inputHandleLine(cmd, len, hasBadByte, reply, sizeof reply)) {
        if (reply[0]) txPushText(reply, strlen(reply));
        return;
      }
    }
    txPrintf("\n[Y700UsbInput] err: input inactive\n");
    return;
  }
  // Never echo any line that contained illegal/control/NUL/tab/UTF-8 bytes.
  if (hasBadByte) {
    txPrintf("\n[%s] err: invalid character (printable ASCII 0x20..0x7e only)\n",
             (gArgs.input == 1ULL && y700usb::inputActive()) ? "Y700UsbInput" : "Y700Usb");
    return;
  }
  while (*cmd == ' ' || *cmd == '\t') ++cmd;
  if (!*cmd) return;
  if (strcmp(cmd, "help") == 0) {
    if (gArgs.input == 1ULL && y700usb::inputActive()) {
      txPrintf("\n[Y700Usb] commands: help | status | uptime | args | replay | reset | type <text> | key <spec> | release | input-status | m <dx> <dy> <buttons> [<wheel> [<hwheel>]]\n");
    } else {
      txPrintf("\n[Y700Usb] commands: help | status | uptime | args | replay | reset\n");
    }
  } else if (y700usb::isConsoleResetCmd(cmd, strlen(cmd))) {
    if (!y700usb::shouldAllowConsoleReset(gArgs.console, panic_active())) {
      txPrintf("\n[Y700Usb] err: reset requires y700-usb-console=1\n");
      return;
    }
    uint32_t expected = 0;
    if (__atomic_compare_exchange_n(&gResetRequested, &expected, 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
      txPrintf("\n[Y700Usb] resetting via PSCI SYSTEM_RESET (retained log preserved)\n");
      noteLater("console reset requested; scheduling PSCI SYSTEM_RESET");
    } else {
      txPrintf("\n[Y700Usb] reset already in progress\n");
    }
  } else if (strcmp(cmd, "status") == 0) {
    const auto &st = gGadget.stats;
    txPrintf("\n[Y700Usb] id=%08x speed=%u addr=%u cfg=%u link=%u events=%u resets=%u tx=%llu lost=%llu dropped=%llu rec=%u\n",
             gSnpsId, st.speed, st.address, st.configuration, st.linkState,
             st.events, st.resets, (unsigned long long)gStreamedBytes,
             (unsigned long long)gLogLost, (unsigned long long)gTxRing.dropped, gRecoveries);
    if (gGadget.net()) {
      const ncm::NetStats &n = gGadget.netStats;
      char line[512];
      y700net::status(line, sizeof line);
      txPrintf("[Y700Usb] net: ");
      txPushText(line, strnlen(line, sizeof line));
      txPrintf("\n");
      txPrintf("[Y700Usb] net: alternate %u, NTB input size %u, filter %#x, %u notifications, %u zero-length packets, %u alternate changes\n",
               n.alt, n.ntbInSize, n.filter, n.notifications, n.zlps, n.altChanges);
    } else if (gArgs.net == 1ULL) {
      txPrintf("[Y700Usb] net: y700-usb-net=1 but the network function is left out (see the start log)\n");
    }
  } else if (strcmp(cmd, "uptime") == 0) {
    const uint64_t ns = nowNs();
    txPrintf("\n[Y700Usb] uptime %llu.%03llu s\n",
             (unsigned long long)(ns / 1000000000ULL), (unsigned long long)((ns / 1000000ULL) % 1000));
  } else if (strcmp(cmd, "args") == 0) {
    txPrintf("\n[Y700Usb] %s\n", PE_boot_args());
  } else if (strcmp(cmd, "replay") == 0) {
    gLogCursor = 0;
    if (gFallbackLog.ok) gFallbackLog.cur.rewind(true);
    txPrintf("\n[Y700Usb] --- replaying retained kernel log ---\n");
  } else {
    // Never echo unrecognized command payloads over CDC (a session reset splitting `type `
    // from its secret payload must never reflect the trailing fragment back to the host).
    txPrintf("\n[Y700Usb] unknown command (try: help)\n");
  }
}

// ----------------------------------------------------------------------------- Dwc3Gadget Hal
struct Y700Hal {
  uint32_t rd(uint32_t off) { return coreRd(off); }
  void wr(uint32_t off, uint32_t v) { coreWr(off, v); }
  void barrier() { dsb(); }
  void udelay(unsigned us)
  {
    if (us >= 1000 && !panic_active()) IOSleep(us / 1000);
    else IODelay(us);
  }
  uint64_t nowUs() { return nowNs() / 1000; }
  uint8_t *dma() { return gDmaVa; }
  uint64_t dmaPhys() { return gDmaPa; }

  unsigned txFill(unsigned port, uint8_t *dst, unsigned cap)
  {
    if (port != 0 || !(gLineState & 1u)) return 0;
    const uint32_t n = gTxRing.get(dst, cap);
    gStreamedBytes += n;
    return n;
  }

  // Must be >= 512 bytes so Dwc3Gadget arms High-Speed (512 B MPS) CDC bulk OUT transfers.
  unsigned rxSpace(unsigned port) { return (port == 0 && !panic_active()) ? Layout::kOutBytes : 0u; }

  void rxData(unsigned port, const uint8_t *src, unsigned len)
  {
    if (port != 0 || panic_active() || !(gLineState & 1u)) return;
    for (unsigned i = 0; i < len; ++i) {
      if (gCmdLine.feed(src[i])) {
        if (gCmdLine.overflow) {
          const bool isInput = gCmdLine.isInputCommandPrefix() ||
                               (gArgs.input == 1ULL && y700usb::inputActive());
          txPrintf("\n[%s] err: line too long (max %u bytes)\n",
                   isInput ? "Y700UsbInput" : "Y700Usb",
                   unsigned(y700usb::kMaxCmdLineBytes));
        } else if (gCmdLine.len > 0 || gCmdLine.hasBadByte) {
          handleConsoleCommand(gCmdLine.buf, unsigned(gCmdLine.len), gCmdLine.hasBadByte);
        }
        gCmdLine.reset();
      }
    }
  }

  void lineState(unsigned port, uint16_t state)
  {
    if (port != 0) return;
    const bool wasOpen = (gLineState & 1u) != 0;
    const bool isOpen  = (state & 1u) != 0;
    gLineState = state;
    if (panic_active()) return;  // Never touch locks or log during panic.
    if (wasOpen != isOpen) {
      // Clear any buffered partial command line on EVERY DTR transition (open or close).
      resetConsoleSessionState(true);
    }
    if (!wasOpen && isOpen) {
      if (!gFirstOpenDone) {
        gFirstOpenDone = true;
        if (!gArgs.replay) {
          uint8_t sink[512];
          while (y700_usb_log_read(&gLogCursor, sink, sizeof sink, &gLogLost) > 0) {}
        }
        if (gFallbackLog.ok) gFallbackLog.cur.open(gArgs.replay != 0);
      } else if (gFallbackLog.ok) {
        gFallbackLog.cur.open(false);
      }
      gHostSeen = true;
      noteLater("host opened CDC console (DTR=%u RTS=%u, reclaims %u)", state & 1u, (state >> 1) & 1u, gHandoffReclaims);   // taken now: the line may be printed later
      txPrintf("\n=== Y700Usb live kernel console (VID:PID %04x:%04x) ===\n", kVendor, unsigned(gArgs.pid));
    } else if (wasOpen && !isOpen) {
      if (gFallbackLog.ok) gFallbackLog.cur.close(gTxRing.used());
      // Flush unsent bytes from the closed CDC session so no stale [Y700UsbInput] ack can
      // ever cross into the next host session.
      gTxRing.head = gTxRing.tail = 0;
      noteLater("host closed CDC console (streamed %llu bytes)", (unsigned long long)gStreamedBytes);
    }
  }

  void note(const char *fmt, ...) __attribute__((format(printf, 2, 3)))
  {
    if (panic_active()) return;
    char buf[224];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    noteLater("%s", buf);
  }

  // The network function (y700-usb-net=1): UsbNet.cpp's queues and link. Never called without it (Gadget::bind(..., net)).
  unsigned netTxNext(uint8_t *dst, unsigned room) { return y700net::txNext(dst, room); }
  unsigned netRxSpace() { return y700net::rxSpace(); }
  bool netRxFrame(const uint8_t *src, unsigned len) { return y700net::rxFrame(src, len); }
  void netRxDone() { y700net::rxDone(); }
  void netLink(bool up, uint32_t bitsPerSecond)
  {
    y700net::link(up, bitsPerSecond);
    noteLater("net: the host %s the NCM data interface", up ? "selected" : "left");
  }
};

Y700Hal gHal;

// Bounded, lock-free, TX-only panic drain invoked via kernel/0060 hook on '\n' during panic.
// Never acquires gLock, never processes EP0/disconnect/lineState/rxData events, never allocates.
void panicDrain()
{
  if (!panic_active() || !__atomic_load_n(&gUsbActive, __ATOMIC_ACQUIRE)) return;
  if (!(gLineState & 1u) || !gGadget.configured()) return;
  uint32_t expected = 0;
  if (!__atomic_compare_exchange_n(&gUsbBusy, &expected, 1u, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return;
  // U4: a hand-off release clears gUsbActive only while it holds gUsbBusy, and keeps gUsbBusy for the whole host session; a drain that
  // got here between its first load and the release's compare-and-swap sees the cleared word now and leaves the core alone.
  if (!__atomic_load_n(&gUsbActive, __ATOMIC_ACQUIRE)) {
    __atomic_store_n(&gUsbBusy, 0u, __ATOMIC_RELEASE);
    return;
  }
  for (unsigned i = 0; i < 6; ++i) {
    feedKernelLogToTx();
    gGadget.pollTxOnly(0);
    gGadget.pumpTxOnly(0);
    IODelay(200);
  }
  __atomic_store_n(&gUsbBusy, 0u, __ATOMIC_RELEASE);
}

// ----------------------------------------------------------------------------- USB worker thread
bool bringUpController(const HwSnapshot &snap)
{
  const bool inheritedReady = snap.clocked && snap.rcgOk && snap.tcsrOk && snap.coreOk && snap.deviceRole && snap.phyOk;
  const bool needCold = (gArgs.cold == 2) || (gArgs.cold == 1 && !inheritedReady);

  if (inheritedReady && !needCold) {
    logDirect("Aloha handoff: inherited device state ready; keeping firmware clocks/PHY");
  } else if (gArgs.cold == 0) {
    logDirect("Aloha handoff: inherited state incomplete (clocked=%u rcg=%u tcsr=%u core=%u dev=%u phy=%u) and y700-usb-cold=0; stopping",
              snap.clocked, snap.rcgOk, snap.tcsrOk, snap.coreOk, snap.deviceRole, snap.phyOk);
    return false;
  } else {
    logDirect("Aloha handoff: running non-PMIC cold bringup (clocked=%u rcg=%u tcsr=%u core=%u dev=%u phy=%u)",
              snap.clocked, snap.rcgOk, snap.tcsrOk, snap.coreOk, snap.deviceRole, snap.phyOk);
    const bool gdscWasOff = !(snap.gdsc & kGdscPwrOn) || (snap.gdsc & kGdscSwCollapse);
    if (!enableClocksAndRcgs()) return false;
    if (!mapDwcAndPhyRegions(false)) {
      logDirect("DWC3/PHY: failed to map MMIO regions after clock enable");
      return false;
    }
    if (!ensureDeviceRole(gdscWasOff)) return false;
    if (!snap.phyOk || gArgs.cold == 2) initM31Phy();
  }

  if (!mapDwcAndPhyRegions(false)) {
    logDirect("DWC3/PHY: failed to map MMIO regions");
    return false;
  }

  gSnpsId = coreRd(dwc3::GSNPSID);
  if (!isDwc3Id(gSnpsId)) {
    logDirect("DWC3: invalid GSNPSID %08x", gSnpsId);
    return false;
  }
  const bool dwc31 = (gSnpsId >> 16) != 0x5533u;

  if (!ensureDeviceRole(false)) return false;
  // The console uses IN endpoints 1 and 2; the network function 7 and 8 whatever the port count, so it needs 9 (reference A: 16).
  // Read only with y700-usb-net=1: without it no register access here differs from before.
  // GHWPARAMS3: 17:12 all endpoints (physical), 22:18 the IN ones (as Linux's DWC3_NUM_EPS / DWC3_NUM_IN_EPS). Endpoint 8 needs 9
  // of each direction.
  const uint32_t hp3 = gArgs.net == 1ULL ? coreRd(dwc3::GHWPARAMS3) : 0u;
  const uint32_t inEps = (hp3 >> 18) & 0x1fu, allEps = (hp3 >> 12) & 0x3fu, outEps = allEps > inEps ? allEps - inEps : 0u;
  bool net = gArgs.net == 1ULL && inEps >= kNetInEndpoints && outEps >= kNetInEndpoints;
  if (gArgs.net == 1ULL) {
    logDirect("net: core has %u IN and %u OUT endpoints (GHWPARAMS3 %08x): %s", inEps, outEps, hp3,
              net ? "CDC-NCM network function after the console (interfaces 2 and 3, endpoints 7 and 8)"
                  : "no network function (it needs 9 of each)");
  }
  gLineState = 0;
  resetConsoleSessionState(true);
  gGadget.bind(&gHal, 1, uint16_t(gArgs.pid), uint32_t(gArgs.trace), net);
  if (!gGadget.halt(100)) {
    logDirect("DWC3: halt timed out (dsts=%08x); continuing with soft reset", coreRd(dwc3::DSTS));
  }
  if (!allocDma()) {
    logDirect("DMA: allocation failed");
    return false;
  }
  if (gArgs.utmi) selectUtmiClock();

  uint32_t waited = 0;
  if (!gGadget.softReset(dwc31, &waited)) {
    logDirect("DWC3: soft reset failed after %u us (dctl=%08x)", waited, coreRd(dwc3::DCTL));
    return false;
  }
  logDirect("DWC3: soft reset ok in %u us (gctl=%08x dsts=%08x)", waited, coreRd(dwc3::GCTL), coreRd(dwc3::DSTS));

  // The network function: the TX FIFOs of the IN endpoints in use (1, 2 and 7, 8) laid out after EP0's (TxFifoPlan.h), as the reset
  // values of FIFOs past the firmware's own are not known. Without y700-usb-net no FIFO register is written; y700-usb-net-fifo=0
  // keeps the reset's sizes.
  if (net) {
    logDirect("net: TX FIFOs after the reset: %08x %08x %08x %08x %08x %08x %08x %08x %08x", coreRd(dwc3::GTXFIFOSIZ0),
              coreRd(dwc3::GTXFIFOSIZ0 + 4), coreRd(dwc3::GTXFIFOSIZ0 + 8), coreRd(dwc3::GTXFIFOSIZ0 + 12), coreRd(dwc3::GTXFIFOSIZ0 + 16),
              coreRd(dwc3::GTXFIFOSIZ0 + 20), coreRd(dwc3::GTXFIFOSIZ0 + 24), coreRd(dwc3::GTXFIFOSIZ0 + 28), coreRd(dwc3::GTXFIFOSIZ0 + 32));
  }
  if (net && gArgs.netFifo != 1ULL) logDirect("net: y700-usb-net-fifo=%llu: the TX FIFOs stay as the reset left them",
                                             (unsigned long long)gArgs.netFifo);
  if (net && gArgs.netFifo == 1ULL) {
    uint8_t packets[TxFifoPlan::kMax] = {};
    packets[notifyEp(0)] = 1;
    packets[bulkEp(0)] = 4;
    packets[kNetNotifyEp] = 1;
    packets[kNetBulkEp] = 12;
    const uint32_t ip = gSnpsId >> 16;
    const uint32_t fifo0 = coreRd(dwc3::GTXFIFOSIZ0);
    const TxFifoPlan plan = planTxFifos(packets, TxFifoPlan::kMax, fifo0,
                                        txFifoRamWords(coreRd(dwc3::GHWPARAMS1), coreRd(dwc3::GHWPARAMS6), coreRd(dwc3::GHWPARAMS7)),
                                        txFifoWordBytes(coreRd(dwc3::GHWPARAMS0), coreRd(dwc3::GHWPARAMS6), ip == 0x3332u), dwc31);
    if (plan.error) {
      logDirect("net: TX FIFO plan: %s (FIFO 0 %08x, RAM %u words of %u bytes): the network function is left out", plan.error, fifo0,
                plan.ram, plan.wordBytes);
      net = false;
      gGadget.bind(&gHal, 1, uint16_t(gArgs.pid), uint32_t(gArgs.trace), false);
    } else {
      gGadget.setTxFifoPlan(plan);
      logDirect("net: TX FIFO plan: words %u..%u of %u (%u bytes each): 1 %08x 2 %08x 7 %08x 8 %08x", plan.begin, plan.end, plan.ram,
                plan.wordBytes, plan.value[1], plan.value[2], plan.value[7], plan.value[8]);
    }
  }

  if (!gGadget.init()) {
    logDirect("DWC3: gadget init failed");
    return false;
  }
  if (net) {
    logDirect("net: TX FIFOs now: %08x %08x %08x %08x %08x %08x %08x %08x %08x", coreRd(dwc3::GTXFIFOSIZ0), coreRd(dwc3::GTXFIFOSIZ0 + 4),
              coreRd(dwc3::GTXFIFOSIZ0 + 8), coreRd(dwc3::GTXFIFOSIZ0 + 12), coreRd(dwc3::GTXFIFOSIZ0 + 16), coreRd(dwc3::GTXFIFOSIZ0 + 20),
              coreRd(dwc3::GTXFIFOSIZ0 + 24), coreRd(dwc3::GTXFIFOSIZ0 + 28), coreRd(dwc3::GTXFIFOSIZ0 + 32));
  }
  setSessionValid();

  if (!gGadget.run(50)) {
    logDirect("DWC3: RUN_STOP failed to clear DEVCTRLHLT (dsts=%08x)", coreRd(dwc3::DSTS));
    return false;
  }
  logDirect("CDC console%s running (VID:PID %04x:%04x, serial Y700XNU, dcfg=%08x dctl=%08x dsts=%08x); waiting for Mac",
            net ? " + CDC-NCM" : "", kVendor, unsigned(gArgs.pid), coreRd(dwc3::DCFG), coreRd(dwc3::DCTL), coreRd(dwc3::DSTS));
  return true;
}

// ----------------------------------------------------------------------------- the hand-off to Y700UsbHostH2 (y700-usb-handoff=1)
// U4 (docs/status/u4.md), ported from onepluspad-2pro-macos@403128f:drivers/soc/usb/host/PianoDwc3/PianoDwc3.cpp (
// handoffRelease, handoffPark, callPlatformFunction "piano-usb-handoff"). Y700UsbHostH2 asks through callPlatformFunction (UsbHandoff.h);
// this worker acts between its passes. Without y700-usb-handoff=1 nothing of this runs and the platform function answers unsupported.
// Release: gUsbBusy taken and kept until the reclaim (the panic drain then never touches the core: it loses the compare-and-swap, and
// rechecks gUsbActive if it won it first), gUsbActive cleared and the drain hook unregistered, the device controller stopped (RUN_STOP 0,
// DEVCTRLHLT within 100 ms), its event interrupt masked (it already is: polled), the console session and TX ring dropped, the role
// forgotten (gRoleSeen 0xff: coreRd/coreWr refuse the device registers until GCTL is read again). Reclaim: the core's power domain and
// clocks re-read on and GCTL read as device, then the whole bring-up again (bringUpController with a fresh snapshot), the log cursor set
// back to where the release left it (the kernel ring reports what was overwritten as lost), the drain back on, gUsbBusy released last.
y700usb::HandoffCell gHandoff;   // the state and the pending ask in one word
// Codex P0: set when the worker stops while parked: the controller stays the host side's (gUsbBusy kept, no new start) until the reboot.
volatile uint32_t gHandoffLent = 0;
uint32_t gHandoffReleases = 0;
uint64_t gReplayFrom = 0;

// In the worker, outside its gUsbBusy section, the release taken (gHandoff.takeRelease). True: released (gUsbBusy held). False: unsafe (gUsbBusy held as well: the gadget is
// not run again until a reclaim).
bool handoffRelease()
{
  using namespace y700usb;
  uint32_t expected = 0;
  while (!__atomic_compare_exchange_n(&gUsbBusy, &expected, 1u, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {   // only a drain competes
    expected = 0;
    IOSleep(1);
  }
  __atomic_store_n(&gUsbActive, 0u, __ATOMIC_RELEASE);
  y700_usb_set_panic_drain(nullptr);
  // The pending events first, as any pass of this worker takes them (the device still runs); then the halt with the release's two stores only.
  // Round 5 P0-2: only with the clocks on and device mode reached; else no device register is touched here, not even for the log line.
  const bool device = glueClocked() && handoffDeviceMode(coreRd(dwc3::GCTL), coreRd(dwc3::GSTS));
  for (unsigned i = 0, quiet = 0; device && i < 20 && quiet < 3; ++i) {
    quiet = gGadget.poll() ? 0 : quiet + 1;
    IODelay(50);
  }
  const HandoffHalt halt = device ? handoffHalt(gHal, Layout::kEventBytes, 100) : HandoffHalt{};
  const bool halted = halt.halted;
  // Codex P1: the TX ring holds CDC bytes (CRs added, monitor replies) and a bulk-IN transfer may be in flight, so the unsent kernel bytes are
  // not known exactly: rewind by what is queued plus kReplaySlack. The Mac may see up to that much twice; nothing is skipped.
  gReplayFrom = handoffReplayFrom(gLogCursor, uint64_t(gTxRing.used()) + y700usb::kReplaySlack);
  // The fallback reader (no kernel/0060 ring): closed as a DTR drop closes it, so the next open resumes at the first unsent byte.
  if (!gUseKernelRing && gFallbackLog.ok && (gLineState & 1u)) gFallbackLog.cur.close(gTxRing.used());
  gLineState = 0;
  resetConsoleSessionState(true);
  gTxRing.head = gTxRing.tail = 0;
  ++gHandoffReleases;
  logDirect("hand-off: release %u: DCTL %08x DSTS %08x (%s); the console resumes at log byte %llu after the reclaim", gHandoffReleases,
            halt.dctl, halt.dsts,   // the halt's own reads: no device register is read here
            halted ? "halted" : halt.device ? "NOT halted within 100 ms" : "the clocks or device mode (GCTL, GSTS) not confirmed: not touched", (unsigned long long)gReplayFrom);
  if (!halted) {
    logDirect("hand-off: release REFUSED: the device did not halt; the controller is not lent (unsafe)");
    if (gHandoff.finishRelease(false) == kHoReclaiming) logDirect("hand-off: a reclaim came in during the release: taken now");
    return false;
  }
  __atomic_store_n(&gRoleSeen, 0xffu, __ATOMIC_RELAXED);
  if (gHandoff.finishRelease(true) == kHoReclaiming) logDirect("hand-off: a reclaim came in during the release: taken now");
  return true;
}

// Parked with gUsbBusy held: waits for a reclaim. True once the device runs again (gUsbBusy released); false when the driver stops
// (gUsbBusy released, nothing touched).
template <class Stop> bool handoffPark(Stop stopRequested)
{
  using namespace y700usb;
  for (;;) {
    if (stopRequested()) {
      // Codex P0: the host session may still own the core and its DMA: keep gUsbBusy (no drain) and refuse any later start.
      __atomic_store_n(&gHandoffLent, 1u, __ATOMIC_RELEASE);
      gHandoff.set(kHoFailed);
      logDirect("hand-off: stopped while the controller is lent: it stays lent until the reboot");
      return false;
    }
    if (gHandoff.takeReclaim()) {
      ++gHandoffReclaims;
      if (!glueClocked()) {
        logDirect("hand-off: reclaim %u: the core's power domain or clocks read off: no bring-up (parked)", gHandoffReclaims);
        gHandoff.set(kHoFailed);
        continue;
      }
      const uint32_t gctl = rd32(gDwc.va + dwc3::GCTL);
      __atomic_store_n(&gRoleSeen, dwc3::roleOf(gctl), __ATOMIC_RELAXED);
      if (dwc3::roleOf(gctl) != dwc3::ROLE_DEVICE) {
        logDirect("hand-off: reclaim %u: GCTL %08x is not the device role: no bring-up (parked)", gHandoffReclaims, gctl);
        gHandoff.set(kHoFailed);
        continue;
      }
      // Codex round 2 P1-7: the role reached, not only the one asked for, before any device register.
      uint32_t gsts = rd32(gDwc.va + dwc3::GSTS);
      for (unsigned w = 0; w < 10000 && !handoffDeviceMode(gctl, gsts); w += 100) {
        IODelay(100);
        gsts = rd32(gDwc.va + dwc3::GSTS);
      }
      if (!handoffDeviceMode(gctl, gsts)) {
        __atomic_store_n(&gRoleSeen, 0xffu, __ATOMIC_RELAXED);
        logDirect("hand-off: reclaim %u: GSTS %08x: CURMOD is not device within 10 ms: no bring-up (parked)", gHandoffReclaims, gsts);
        gHandoff.set(kHoFailed);
        continue;
      }
      logDirect("hand-off: reclaim %u: the core is back (GCTL %08x): the bring-up again", gHandoffReclaims, gctl);
      const HwSnapshot snap = probeHardware(false, false);
      if (bringUpController(snap)) {
        if (gUseKernelRing) gLogCursor = gReplayFrom;
        gFirstOpenDone = true;   // Codex P1: a first-ever open after the reclaim must not drain the session's lines (y700-usb-replay=0)
        __atomic_store_n(&gUsbActive, 1u, __ATOMIC_RELEASE);
        y700_usb_set_panic_drain(panicDrain);
        __atomic_store_n(&gUsbBusy, 0u, __ATOMIC_RELEASE);
        gHandoff.set(kHoDevice);
        logDirect("hand-off: reclaimed (%u): the device runs again; the console replays from log byte %llu (bytes the ring overwrote meanwhile "
                  "are counted as lost at the next read: monitor command status)", gHandoffReclaims, (unsigned long long)gReplayFrom);
        return true;
      }
      logDirect("hand-off: reclaim %u: the bring-up failed (parked)", gHandoffReclaims);
      gHandoff.set(kHoFailed);
      continue;
    }
    IOSleep(10);
  }
}

void usbWorkerThread(void *arg, wait_result_t)
{
  IOService *owner = static_cast<IOService *>(arg);
  auto stopRequested = []() {
    return __atomic_load_n(&gUsbOwnerState, __ATOMIC_ACQUIRE) != 1;
  };
  auto finishWorker = [&]() {
    __atomic_store_n(&gUsbActive, 0u, __ATOMIC_RELEASE);
    y700_usb_set_panic_drain(nullptr);
    while (__atomic_load_n(&gUsbBusy, __ATOMIC_ACQUIRE) != 0u && !__atomic_load_n(&gHandoffLent, __ATOMIC_ACQUIRE)) {
      IOSleep(1);
    }
    gLineState = 0;
    resetConsoleSessionState(true);
    gTxRing.head = gTxRing.tail = 0;
    if (owner) {
      y700usb::inputStop(owner);
      owner->release();
    }
    __atomic_store_n(&gUsbWorkerDone, 1u, __ATOMIC_RELEASE);
    thread_terminate(current_thread());
  };

  if (stopRequested()) {
    finishWorker();
    return;
  }

  const bool wantPmicQuery = (gArgs.console == 1) && (gArgs.pmicProbe == 1 || gArgs.pmicReset == 1);
  const HwSnapshot snap = probeHardware(false, wantPmicQuery);
  if (stopRequested()) {
    finishWorker();
    return;
  }
  maybeSetPortMux();

  if (gArgs.console == 1 && gArgs.pmicReset == 1) {
    if (snap.pmic6.released()) {
      logDirect("PM8550VE GPIO6: already released; skipping PMIC write");
    } else {
      const char *reason = nullptr;
      const bool ok = releasePtn3222Reset(snap.pmic6, &reason);
      logDirect("PM8550VE GPIO6: release %s (%s)", ok ? "OK" : "FAILED", reason ? reason : "ok");
      if (ok) IOSleep(3);
    }
  }

  if (stopRequested() || !bringUpController(snap)) {
    if (!stopRequested()) logDirect("controller bringup failed; USB console inactive");
    finishWorker();
    return;
  }

  if (stopRequested()) {
    finishWorker();
    return;
  }

  __atomic_store_n(&gUsbActive, 1u, __ATOMIC_RELEASE);
  y700_usb_set_panic_drain(panicDrain);
  if (gArgs.handoff == 1ULL) gHandoff.set(y700usb::kHoDevice);

  if (!stopRequested() && gArgs.input == 1ULL && owner) {
    (void)y700usb::inputStart(owner, gArgs.inputDebug == 1ULL);
  }
  // The Ethernet interface only when the gadget took the network function (enough endpoints, a TX FIFO plan): never an interface
  // macOS keeps for a device that enumerates ACM-only.
  if (!stopRequested() && gGadget.net() && owner && !y700net::startThread(owner)) {
    logDirect("net: no thread for the Ethernet controller: NCM enumerates but frames from the host are dropped");
  }

  const bool dwc31 = (gSnpsId >> 16) != 0x5533u;
  uint64_t lastDstsReport = 0;

  while (!stopRequested()) {
    // U4: the hand-off (y700-usb-handoff=1). A release is taken only in the device state, in one step with the state: a withdrawn one is never run.
    if (gArgs.handoff == 1ULL && gHandoff.takeRelease()) {
      (void)handoffRelease();
      if (!handoffPark(stopRequested)) break;
      lastDstsReport = 0;
      continue;
    }
    uint32_t expected = 0;
    if (__atomic_compare_exchange_n(&gUsbBusy, &expected, 1u, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
      const unsigned events = gGadget.poll();
      feedKernelLogToTx();
      if (gArgs.input == 1ULL && !panic_active() && (gLineState & 1u) && gTxRing.space() >= 512) {
        uint8_t rbuf[256];
        const uint32_t rn = y700usb::inputDrainReply(rbuf, sizeof rbuf);
        if (rn) txPushText(reinterpret_cast<const char *>(rbuf), rn);
      }
      gGadget.pump();
      gGadget.tick();

      if (gGadget.wedged() && gRecoveries < 3) {
        ++gRecoveries;
        noteLater("gadget wedged (%s); recovery %u/3", gGadget.wedgeReason(), gRecoveries);
        gLineState = 0;
        resetConsoleSessionState(true);
        gTxRing.head = gTxRing.tail = 0;
        uint32_t w = 0;
        if (!gGadget.recover(dwc31, &w)) {
          noteLater("recovery %u failed (dsts=%08x)", gRecoveries, coreRd(dwc3::DSTS));
        }
      }

      const uint64_t ns = nowNs();
      if (ns - lastDstsReport >= 1000000000ULL) {
        lastDstsReport = ns;
        const uint32_t dsts = coreRd(dwc3::DSTS);
        constexpr uint32_t kNoise = 0x3fff8u | dwc3::DSTS_COREIDLE;
        if ((dsts & ~kNoise) != (gLastDsts & ~kNoise)) {
          noteLater("DSTS=%08x (link=%u speed=%u cfg=%u events=%u)",
                    dsts, dwc3::dstsLinkState(dsts), dsts & 7u, gGadget.stats.configuration, gGadget.stats.events);
        }
        gLastDsts = dsts;
      }

      __atomic_store_n(&gUsbBusy, 0u, __ATOMIC_RELEASE);
      if (__atomic_load_n(&gResetRequested, __ATOMIC_ACQUIRE) != 0u) {
        // Drain the CDC reply until the TX ring stays continuously empty for 20 ms (capped at 150 ms)
        // so the host receives the acknowledgement before PSCI reset; abort immediately on stop/panic.
        y700usb::CdcResetDrainState drain{};
        y700usb::CdcResetDrainAction act = y700usb::CdcResetDrainAction::Continue;
        while (act == y700usb::CdcResetDrainAction::Continue) {
          bool txQuiet = false;
          uint32_t exp2 = 0;
          if (__atomic_compare_exchange_n(&gUsbBusy, &exp2, 1u, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
            const uint32_t usedBefore = gTxRing.used();
            const uint64_t streamedBefore = gStreamedBytes;
            gGadget.poll();
            feedKernelLogToTx();
            gGadget.pump();
            gGadget.tick();
            txQuiet = y700usb::cdcResetTickQuiet(usedBefore, gTxRing.used(), streamedBefore, gStreamedBytes);
            __atomic_store_n(&gUsbBusy, 0u, __ATOMIC_RELEASE);
          }
          act = drain.step(nowNs(), txQuiet, stopRequested(), panic_active());
          if (act == y700usb::CdcResetDrainAction::Continue) IOSleep(1);
        }
        if (act == y700usb::CdcResetDrainAction::Proceed &&
            !stopRequested() && y700usb::shouldAllowConsoleReset(gArgs.console, panic_active())) {
          // W1 (docs/w1-ufs-data.md 1.6): the persistent Data store flushes and closes its window first, at most 65 s (Y700UfsStore's
          // platform function; without a store build it is not published and nothing happens). The resource tells a store not yet open never to open.
          IOService::publishResource("y700-reset-requested");
          if (IOService *pe = IOService::getPlatform())
            pe->callPlatformFunction("y700-ufs-quiesce", false, reinterpret_cast<void *>(uintptr_t(65000)), nullptr, nullptr, nullptr);
          logDirect("console reset requested, PSCI SYSTEM_RESET");
          IOSleep(200);
          if (!stopRequested() && y700usb::shouldAllowConsoleReset(gArgs.console, panic_active())) {
            halt_all_cpus(TRUE);
          }
        }
        __atomic_store_n(&gResetRequested, 0u, __ATOMIC_RELEASE);
      }
      if (events) continue;
    }
    IOSleep(gGadget.configured() ? 1 : 5);
  }
  finishWorker();
}

}  // namespace

// ----------------------------------------------------------------------------- IOService
class Y700Usb : public IOService {
  OSDeclareDefaultStructors(Y700Usb)
public:
  bool start(IOService *provider) override;
  void stop(IOService *provider) override;
  IOReturn callPlatformFunction(const OSSymbol *functionName, bool waitForFunction, void *param1, void *param2, void *param3,
                                void *param4) override;
};

OSDefineMetaClassAndStructors(Y700Usb, IOService)

// U4: "y700-usb-handoff" (UsbHandoff.h): param1 the ask, param2 uint32_t * for the state after, param3 the wait in ms (at most 5000).
// Unsupported without y700-usb-handoff=1 (the controller stays Y700Usb's). Ported from PianoDwc3::callPlatformFunction (403128f).
IOReturn Y700Usb::callPlatformFunction(const OSSymbol *functionName, bool waitForFunction, void *param1, void *param2, void *param3,
                                       void *param4)
{
  using namespace y700usb;
  if (!functionName || !functionName->isEqualTo(kHandoffFunction))
    return IOService::callPlatformFunction(functionName, waitForFunction, param1, param2, param3, param4);
  uint32_t *state = static_cast<uint32_t *>(param2);
  if (gArgs.handoff != 1ULL) {
    if (state) *state = kHoOff;
    return kIOReturnUnsupported;
  }
  const uint32_t ask = uint32_t(uintptr_t(param1));
  uint32_t waitMs = uint32_t(uintptr_t(param3));
  if (waitMs > 5000) waitMs = 5000;
  const uint32_t word = gHandoff.post(ask);
  if (!handoffPending(ask, word)) {
    if (state) *state = handoffStateOf(word);
    return kIOReturnSuccess;
  }
  const uint64_t until = nowNs() + uint64_t(waitMs) * 1000000ull;
  for (;;) {
    const uint32_t s = gHandoff.state();
    if (handoffSettled(ask, s) || nowNs() >= until) break;
    IOSleep(10);
  }
  if (state) *state = gHandoff.state();
  return kIOReturnSuccess;
}

bool Y700Usb::start(IOService *provider)
{
  if (!IOService::start(provider)) return false;
  Args args = readArgs();
  if (args.console == 0ULL) {
    if (args.input != 0ULL) {
      logDirect("y700-usb-input requires y700-usb-console=1; staying inactive");
    }
    // Default OFF: stay completely silent and touch zero hardware.
    return false;
  }
  if (args.console != 1ULL && args.console != 2ULL) {
    // Only exact 64-bit values 1 (live console) and 2 (read-only probe) are accepted.
    logDirect("unsupported y700-usb-console=0x%llx (only 1 or 2 accepted); staying inactive",
              (unsigned long long)args.console);
    return false;
  }
  if (args.pmicProbe != 0ULL && args.pmicProbe != 1ULL) {
    logDirect("ignoring invalid y700-usb-pmic-probe=0x%llx (only 0 or 1 accepted)",
              (unsigned long long)args.pmicProbe);
    args.pmicProbe = 0;
  }
  if (args.pmicReset != 0ULL && args.pmicReset != 1ULL) {
    logDirect("ignoring invalid y700-usb-pmic-reset=0x%llx (only 0 or 1 accepted)",
              (unsigned long long)args.pmicReset);
    args.pmicReset = 0;
  }
  if (args.input != 0ULL && args.input != 1ULL) {
    logDirect("ignoring invalid y700-usb-input=0x%llx (only 0 or 1 accepted)",
              (unsigned long long)args.input);
    args.input = 0;
  }
  if (args.console == 2ULL && args.input == 1ULL) {
    logDirect("ignoring y700-usb-input=1 in read-only probe mode (y700-usb-console=2)");
    args.input = 0;
  }
  if (args.inputDebugInvalid) {
    logDirect("ignoring invalid y700-usb-input-debug (exact =0 or =1 required)");
    args.inputDebug = 0;
  }
  if (args.input == 0ULL) {
    args.inputDebug = 0;
  }
  if (args.netInvalid) {
    logDirect("ignoring invalid y700-usb-net (exact =0 or =1 required)");
    args.net = 0;
  }
  if (args.net == 1ULL && args.netTxFlowInvalid) {
    logDirect("ignoring invalid y700-usb-net-txflow (exact =0 or =1 required)");
    args.netTxFlow = 0;
  }
  if (args.console == 2ULL && args.net == 1ULL) {
    logDirect("ignoring y700-usb-net=1 in read-only probe mode (y700-usb-console=2)");
    args.net = 0;
  }
  if (args.net == 0ULL) args.netTxFlow = 0;
  if (args.handoffInvalid) {
    logDirect("ignoring invalid y700-usb-handoff (exact =0 or =1 required)");
    args.handoff = 0;
  }
  // U4 (Codex P0): the reclaim runs bringUpController with these arguments again, so only the inherited path (cold=0: no clock, RCG
  // or PHY programming) and the SMMU check (smmu=0: an existing VA64 bypass is used, never programmed) may lend the controller; round 3
  // P0-3: nor may such a boot select the port or write the PMIC. Forced, also when the hand-off itself is refused just below.
  if (args.handoff == 1ULL && y700usb::handoffRestrict(args))
    logDirect("y700-usb-handoff=1: cold=0 smmu=0 port=-1 pmic-probe=0 pmic-reset=0 forced (no clock, PHY, SMMU, TLMM or PMIC write in this boot)");
  if (args.handoff == 1ULL && (args.console != 1ULL || args.input == 1ULL || args.net == 1ULL)) {
    logDirect("y700-usb-handoff=1 needs y700-usb-console=1 without y700-usb-input and y700-usb-net: the hand-off stays off");
    args.handoff = 0;
  }
  if (__atomic_load_n(&gHandoffLent, __ATOMIC_ACQUIRE)) {
    logDirect("the controller is still lent to the host session of an earlier instance (stopped while parked): staying inactive");
    return false;
  }
  if (args.handoff == 1ULL) logDirect("hand-off on (y700-usb-handoff=1): Y700UsbHostH2 may borrow the controller (UsbHandoff.h)");
  if (args.pid > 0xffffULL) {
    logDirect("ignoring invalid y700-usb-pid=0x%llx; using default 0x%04x",
              (unsigned long long)args.pid, kProduct);
    args.pid = kProduct;
  }
  if (args.trace > 10000ULL) args.trace = 10000ULL;

  logDirect("starting (y700-usb-console=%llu cold=%llu smmu=%llu utmi=%llu port=%lld replay=%llu pmic-probe=%llu pmic-reset=%llu input=%llu input-debug=%llu pid=%04x)",
            (unsigned long long)args.console, (unsigned long long)args.cold, (unsigned long long)args.smmu,
            (unsigned long long)args.utmi, (long long)args.port, (unsigned long long)args.replay,
            (unsigned long long)args.pmicProbe, (unsigned long long)args.pmicReset,
            (unsigned long long)args.input, (unsigned long long)args.inputDebug, unsigned(args.pid));
  if (args.net == 1ULL) {
    logDirect("net requested (y700-usb-net=1 net-fifo=%llu net-txflow=%llu)", (unsigned long long)args.netFifo,
              (unsigned long long)args.netTxFlow);
  }

  uint64_t frq = 0, mainBase = 0;
  if (!isY700Hardware(&frq, &mainBase)) {
    logDirect("no USB hardware, probe skipped (cntfrq=%llu Hz, main-base=0x%llx)",
              (unsigned long long)frq, (unsigned long long)mainBase);
    return true;
  }

  int32_t expectedOwner = 0;
  if (!__atomic_compare_exchange_n(&gUsbOwnerState, &expectedOwner, 1,
                                   false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
    logDirect("already started or stopping; ignoring duplicate start");
    return false;
  }
  gArgs = args;
  __atomic_store_n(&gResetRequested, 0u, __ATOMIC_RELEASE);
  gLineState = 0;
  gHostSeen = false;
  gFirstOpenDone = false;
  resetConsoleSessionState(false);
  __atomic_store_n(&gUsbOwner, static_cast<IOService *>(this), __ATOMIC_RELEASE);

  auto abortStart = [&]() {
    __atomic_store_n(&gUsbOwner, static_cast<IOService *>(nullptr), __ATOMIC_RELEASE);
    __atomic_store_n(&gUsbOwnerState, 0, __ATOMIC_RELEASE);
  };

  const bool readOnly = (gArgs.console == 2);
  if (!mapClockRegions(readOnly)) {
    logDirect("failed to map GCC/TCSR/TLMM regions");
    abortStart();
    return false;
  }

  if (readOnly) {
    // Pure read-only hardware probe mode: ZERO writes anywhere (no SPMI observer writes).
    (void)probeHardware(true, false);
    if (mapRegion(gSmmu, kSmmu, kSmmuBytes, kIOMapInhibitCache | kIOMapReadOnly)) {
      auto smmuRd = [](uint32_t off) -> uint32_t { return rd32(gSmmu.va + off); };
      const SmmuPlan p = planSmmuStream(kUsbStream, kSmmuBytes, smmuRd);
      logDirect("SMMU probe SID 0x%x: groups=%u banks=%u slot=%u bank=%u keep=%u err=%s",
                kUsbStream, p.groups, p.banks, p.slot, p.bank, p.keep, p.error ? p.error : "none");
    }
    logDirect("probe-only mode (y700-usb-console=2) finished; zero writes performed");
    abortStart();
    return true;
  }

  // Mode 1: active USB CDC live console.
  if (!setupSmmu()) {
    logDirect("SMMU setup failed; refusing to start DWC3 DMA");
    abortStart();
    return false;
  }

  gLock = IOLockAlloc();
  if (!gLock || !gTxRing.alloc(256 * 1024)) {
    logDirect("failed to allocate TX ring or lock");
    abortStart();
    return false;
  }
  constexpr uint32_t kKernelLogRingBytes = 256 * 1024;
  uint8_t *klogBuf = static_cast<uint8_t *>(IOMallocData(kKernelLogRingBytes));
  if (klogBuf) {
    const uint64_t preloaded = y700_usb_log_attach(klogBuf, kKernelLogRingBytes);
    logDirect("attached 256 KiB live kernel log ring (%llu preloaded bytes)", (unsigned long long)preloaded);
    gUseKernelRing = true;
  } else {
    logDirect("live kernel log ring alloc failed; falling back to pstore/msgbuf");
    gUseKernelRing = false;
  }
  initFallbackLog();

  __atomic_store_n(&gNoteStop, 0u, __ATOMIC_RELEASE);
  __atomic_store_n(&gNoteDone, 1u, __ATOMIC_RELEASE);
  thread_t th = nullptr;
  if (gNoteRing.alloc(64 * 1024)) {
    __atomic_store_n(&gNoteDone, 0u, __ATOMIC_RELEASE);
    if (kernel_thread_start(noteThread, nullptr, &th) == KERN_SUCCESS) {
      thread_deallocate(th);
    } else {
      __atomic_store_n(&gNoteDone, 1u, __ATOMIC_RELEASE);
      gNoteRing.buf = nullptr;
    }
  } else {
    gNoteRing.buf = nullptr;
  }

  // y700-usb-net=1: the queues now (the worker uses them from its first enumeration). The Ethernet controller comes later, from
  // the worker once the gadget really took the network function (UsbNet.cpp's thread, after IOBSD), attached under this service.
  // Without the queues the device stays ACM-only, as without the boot-arg.
  if (gArgs.net == 1ULL) {
    if (!y700net::available()) {
      logDirect("net: this Y700Usb build has no network controller (link out/y700-usb/net/Y700Usb.json): ACM only");
      gArgs.net = 0;
    } else if (!y700net::init(&gGadget.netStats, gArgs.netTxFlow == 1ULL)) {
      logDirect("net: no queues: the network function is left out");
      gArgs.net = 0;
    } else {
      logDirect("net: CDC-NCM network function requested (y700-usb-net=1): MAC %02x:%02x:%02x:%02x:%02x:%02x here, "
                "%02x:%02x:%02x:%02x:%02x:%02x on the host", kNetDeviceMac[0], kNetDeviceMac[1], kNetDeviceMac[2], kNetDeviceMac[3],
                kNetDeviceMac[4], kNetDeviceMac[5], kNetHostMac[0], kNetHostMac[1], kNetHostMac[2], kNetHostMac[3], kNetHostMac[4],
                kNetHostMac[5]);
    }
  }

  __atomic_store_n(&gUsbWorkerDone, 0u, __ATOMIC_RELEASE);
  this->retain();
  if (kernel_thread_start(usbWorkerThread, this, &th) != KERN_SUCCESS) {
    this->release();
    __atomic_store_n(&gUsbWorkerDone, 1u, __ATOMIC_RELEASE);
    if (!__atomic_load_n(&gNoteDone, __ATOMIC_ACQUIRE) && gLock) {
      __atomic_store_n(&gNoteStop, 1u, __ATOMIC_RELEASE);
      IOLockLock(gLock);
      IOLockWakeup(gLock, &gNoteRing, false);
      IOLockUnlock(gLock);
      while (!__atomic_load_n(&gNoteDone, __ATOMIC_ACQUIRE)) IOSleep(2);
    }
    logDirect("failed to start USB worker thread");
    abortStart();
    return false;
  }
  thread_deallocate(th);
  registerService();
  return true;
}

void Y700Usb::stop(IOService *provider)
{
  if (__atomic_load_n(&gUsbOwner, __ATOMIC_ACQUIRE) == this) {
    __atomic_store_n(&gUsbOwnerState, 2, __ATOMIC_RELEASE);
    while (!__atomic_load_n(&gUsbWorkerDone, __ATOMIC_ACQUIRE)) {
      IOSleep(5);
    }
    y700usb::inputStop(this);
    __atomic_store_n(&gResetRequested, 0u, __ATOMIC_RELEASE);
    gLineState = 0;
    resetConsoleSessionState(false);
    gTxRing.head = gTxRing.tail = 0;
    if (!__atomic_load_n(&gNoteDone, __ATOMIC_ACQUIRE) && gLock) {
      __atomic_store_n(&gNoteStop, 1u, __ATOMIC_RELEASE);
      IOLockLock(gLock);
      IOLockWakeup(gLock, &gNoteRing, false);
      IOLockUnlock(gLock);
      while (!__atomic_load_n(&gNoteDone, __ATOMIC_ACQUIRE)) {
        IOSleep(2);
      }
    }
    __atomic_store_n(&gUsbOwner, static_cast<IOService *>(nullptr), __ATOMIC_RELEASE);
    __atomic_store_n(&gUsbOwnerState, 0, __ATOMIC_RELEASE);
  }
  IOService::stop(provider);
}
