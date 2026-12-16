// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task K4): y700-ufs=2, read LUN 0's partition table and log it. Runs only after the probe said the read mode is possible: the
// firmware left the controller on with an idle request list, and the SMMU route of SID 0x60 is identity, so nothing but the controller's
// own registers is changed. No SMMU, PMIC, clock, regulator or GPIO write exists in this driver.
//
// What it writes, all through hcSet (refused unless Y700UfsGate.h gateHcSet allows that register and value, then a panic): IE=0, the request
// list stopped, AHIT=0, at most a Hibern8 exit (UIC, gateUic), UTRIACR=0, UTRLBA to our list, IS cleared, the list run, and slot 0's
// doorbell. Every command passes submit(), which checks the finished descriptor with gateCommand and panics on anything off the read-only
// list before the doorbell; submit() is the only place that rings it. The device is never woken: if it is not ACTIVE (bCurrentPowerMode
// 0x11), that needs START STOP UNIT, and the read mode stops instead.
//
// Ported from onepluspad-2pro-macos@403128f:drivers/soc/ufs/ (one-slot form, polled): RootTransportLayout.h (slot 0's layout),
// RootCommands.h (hostPrepareTransfer, hostIssue, hostAwait, hostResponseHeader, hostNop, hostScsiPrepare, hostScsiCheckResponse,
// hostQueryRead), TransferPoll.h (pollUfsTransfer), RootQueue.h (hostWaitRegister, hostStopQueue, hostLinkCommand, hostWakeLink,
// hostStartQueue), RootLayout.h (rootCrc32, the GPT header and entry checks and the entry log line), NativeUfs.cpp hostBringUp (the order:
// stop, list, NOP OUT, power mode query, TEST UNIT READY). From tb322fc-unixnu-macos@8341b1c:package/Tb322fcUfs/LunDiscovery.h: READ
// CAPACITY(10) with retries on unit attention. Left out of all of them: every write path, the SMMU takeover, START STOP UNIT, interrupts,
// the async queue, power management (so no SYNCHRONIZE CACHE on sleep either: this driver never joins the power tree).
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <kern/clock.h>
#include <kern/debug.h>
#include <libkern/libkern.h>
#include <pexpert/pexpert.h>
#include "Y700UfsHw.h"
#include "Y700UfsSmmu.h"
#include "Y700UfsGate.h"
#include "Y700UfsRead.h"
#include "Y700RoBlock.h"
#if Y700_UFS_STORE
#include "Y700UfsStore.h"           // W1: the store's provider and its window (docs/w1-ufs-data.md)
#endif

using namespace y700ufs;

namespace {
enum : uint32_t {                       // reference A RootTransportLayout.h, slot 0
  kUcdOffset = 4096, kRspOffset = kGateRspOffset, kPrdtOffset = kGatePrdtOffset, kDataOffset = 12288, kDataMax = 131072,
  kDmaBytes = kDataOffset + kDataMax,
};

struct Host {
  IOMemoryMap *hcMap;
  uintptr_t hc;
  IOBufferMemoryDescriptor *dma;      // never freed: after a timeout the controller may still own it
  uint8_t *virt;
  uint64_t phys;
  bool poisoned;                      // a command was rung and did not complete: nothing more is sent
  uint32_t ocs, sense, residual;
  uint8_t rspFlags;                   // the response UPIU's flags (overflow 0x40, underflow 0x20), for the write path's strict check
  uint16_t rspSegment;                // the response UPIU's data segment length (sense data), likewise
  uint64_t lastLba;                   // LUN 0, from READ CAPACITY
};
Host gHost;
IOLock *gLock;                        // W1: the one lock of slot 0, shared by the root's read-only devices and the store (docs 1.4)
WakeLatch gWake;                      // y700-ufs-wake=1: the one START STOP UNIT (Y700UfsGate.h)

uint32_t hcRead (unsigned offset) { return *reinterpret_cast<volatile uint32_t *> (gHost.hc + offset); }

// The only store to the controller.
void hcSet (unsigned offset, uint32_t value, HcUse use)
{
  if (!gateHcSet (offset, value, use)) panic ("Y700Ufs: register write refused by the read-only gate: offset %#x value %#x use %d", offset, value, int (use));
  __asm__ volatile ("dsb sy" ::: "memory");
  *reinterpret_cast<volatile uint32_t *> (gHost.hc + offset) = value;
  __asm__ volatile ("dsb sy" ::: "memory");
}

// Breadcrumbs for the SError seen on the tablet (2026-12-12, between "DMA region" and "taking over"): every register load of that window
// logs before and after itself, and waits for its completion first (dsb sy; isb), so that an asynchronous error is taken on its own line.
inline void settle () { __asm__ volatile ("dsb sy\n\tisb" ::: "memory"); }
uint32_t traced (const char *what, uintptr_t va, unsigned offset)
{
  IOLog ("Y700Ufs: before %s +%#x\n", what, offset);
  const uint32_t value = *reinterpret_cast<volatile uint32_t *> (va + offset);
  settle ();
  IOLog ("Y700Ufs: after %s +%#x = %08x\n", what, offset, value);
  return value;
}

IOMemoryMap *mapRo (uint64_t pa, uint64_t bytes, uintptr_t *va)
{
  IODeviceMemory *memory = IODeviceMemory::withRange (pa, bytes);
  if (!memory) return nullptr;
  IOMemoryMap *map = memory->map (kIOMapAnywhere | Y700_UFS_MAP_CACHE | kIOMapReadOnly);
  memory->release ();
  *va = map ? static_cast<uintptr_t> (map->getVirtualAddress ()) : 0;
  return map;
}

void cacheCivac (const void *start, size_t length)
{
  uintptr_t address = reinterpret_cast<uintptr_t> (start) & ~uintptr_t (63);
  for (uintptr_t end = reinterpret_cast<uintptr_t> (start) + length; address < end; address += 64) __asm__ volatile ("dc civac, %0" :: "r" (address) : "memory");
  __asm__ volatile ("dsb sy" ::: "memory");
}

// Device-owned lines must not be written back over DMA results; all callers use whole 64-byte lines of the page-aligned region.
void cacheInvalidate (const void *start, size_t length)
{
  __asm__ volatile ("dsb sy" ::: "memory");
  uintptr_t address = reinterpret_cast<uintptr_t> (start);
  for (uintptr_t end = address + length; address < end; address += 64) __asm__ volatile ("dc ivac, %0" :: "r" (address) : "memory");
  __asm__ volatile ("dsb sy" ::: "memory");
}

uint32_t be32 (const uint8_t *at) { return (uint32_t (at[0]) << 24) | (uint32_t (at[1]) << 16) | (uint32_t (at[2]) << 8) | at[3]; }
void putBe32 (uint8_t *at, uint32_t v) { at[0] = uint8_t (v >> 24); at[1] = uint8_t (v >> 16); at[2] = uint8_t (v >> 8); at[3] = uint8_t (v); }
uint32_t le32 (const uint8_t *at) { return uint32_t (at[0]) | (uint32_t (at[1]) << 8) | (uint32_t (at[2]) << 16) | (uint32_t (at[3]) << 24); }
uint64_t le64 (const uint8_t *at) { return uint64_t (le32 (at)) | (uint64_t (le32 (at + 4)) << 32); }

// How long a wait took (the tablet's mach time and real time disagree: "a sleep of 1000 ms took 1367" in another run's log), for the log.
struct WaitStats { uint32_t polls; uint64_t ticks; uint64_t at[8], read[8]; bool late; };   // late: seen only by the read after the deadline   // at: since the start, before poll i's read; read: its length
WaitStats gWait;
// Spacing between polls: a few short spins (sub-millisecond), then IOSleep (1), so that a long wait blocks instead of spinning
// (the coordinator, 2026-12-12: on one core, long IODelay waits stretched init's 1000 ms sleep to 1211..1367 ms). The deadline plus a final
// read still decides.
// The short spacing is a spin on the counter, not IODelay: in the emulator one IODelay (10) between two polls took 614 ms (ufsgpt5 stand-in
// run, 2026-12-13), as the Hibern8 exit's two polls took 1.39 s on the tablet; reference A's SM8750 wait also spins ("early boot has no
// scheduler wakeup guarantee for IODelay").
void spinMicros (unsigned us)
{
  uint64_t end;
  clock_interval_to_deadline (us, kMicrosecondScale, &end);
  while (mach_absolute_time () < end) __asm__ volatile ("yield");
}
void pollPause (uint32_t polls, unsigned spinUs, uint32_t spins)
{
  if (polls <= spins) spinMicros (spinUs);
  else IOSleep (1);
}
uint64_t counterFrequency () { uint64_t f; __asm__ volatile ("mrs %0, cntfrq_el0" : "=r" (f)); return f; }
uint64_t waitMicros (const WaitStats &w) { uint64_t ns = 0; absolutetime_to_nanoseconds (w.ticks, &ns); return ns / 1000; }

// Polls until (register & mask) == value. The deadline alone never decides: the time is read before each check, and the check made after the
// deadline passed is the last one and decides.
bool waitRegister (unsigned offset, uint32_t mask, uint32_t value, unsigned timeoutMs = 100)
{
  uint64_t deadline;
  clock_interval_to_deadline (timeoutMs, kMillisecondScale, &deadline);
  const uint64_t start = mach_absolute_time ();
  bool ok;
  for (gWait.polls = 1;; ++gWait.polls) {
    const bool expired = mach_absolute_time () >= deadline;
    const uint64_t t = mach_absolute_time ();
    const uint32_t v = hcRead (offset);
    if (gWait.polls <= 8) { gWait.at[gWait.polls - 1] = t - start; gWait.read[gWait.polls - 1] = mach_absolute_time () - t; }
    if ((ok = (v & mask) == value) || expired) { gWait.late = ok && expired; break; }
    pollPause (gWait.polls, 10, 10);
  }
  gWait.ticks = mach_absolute_time () - start;
  return ok;
}

uint8_t *ucd () { return gHost.virt + kUcdOffset; }
uint8_t *data () { return gHost.virt + kDataOffset; }

void diagnose (const char *what)
{
  IOLog ("Y700Ufs: %s: is=%08x hcs=%08x db=%08x run=%x ocs=%x\n", what, hcRead (kHcIs), hcRead (kHcHcs), hcRead (kHcUtrldbr), hcRead (kHcUtrlrsr), gHost.ocs);
}

// Clear the command descriptor (reference A hostClearUcd), refusing while slot 0 is still busy.
bool clearUcd ()
{
  if (gHost.poisoned || (hcRead (kHcUtrldbr) & 1) || (hcRead (kHcIs) & kUfsFatalStatus)) { gHost.poisoned = true; return false; }
  bzero (ucd (), kPrdtOffset + 16);
  return true;
}

// The choke point. direction: 0 none, 2 device to host (there is no 1). Builds slot 0's transfer descriptor around the UPIU the caller put in
// the command descriptor, checks the result with gateCommand (a refusal is a panic), rings the doorbell, polls for the completion.
IOReturn submit (uint32_t direction, uint32_t dataBytes, uint32_t timeoutUs)
{
  gHost.ocs = 15;
  if (gHost.poisoned) return kIOReturnNotReady;
#if Y700_UFS_DATA_WRITES
  if (dataBytes > kDataMax || (dataBytes & 3) || direction > 2) return kIOReturnBadArgument;   // W1: 1 (host to device) for WRITE(10) only (gate)
#else
  if (dataBytes > kDataMax || (dataBytes & 3) || (direction != 0 && direction != 2)) return kIOReturnBadArgument;
#endif
  uint8_t *utrd = gHost.virt;                                 // request list entry 0
  uint32_t *words = reinterpret_cast<uint32_t *> (utrd);
  for (unsigned i = 0; i < 8; i++) words[i] = 0;
  const uint64_t ucdPhys = gHost.phys + kUcdOffset, dataPhys = gHost.phys + kDataOffset;
  const uint32_t entries = dataBytes ? 1 : 0;
  words[0] = 0x10000000U | (direction << 25);                 // UFS storage command, polled (no I bit)
  words[2] = 0x0fU;                                           // OCS: invalid until the controller completes it
  words[4] = uint32_t (ucdPhys); words[5] = uint32_t (ucdPhys >> 32);
  words[6] = (512U >> 2) | ((kRspOffset >> 2) << 16);
  words[7] = entries | ((kPrdtOffset >> 2) << 16);
  if (dataBytes) {
    uint32_t *prd = reinterpret_cast<uint32_t *> (ucd () + kPrdtOffset);
    prd[0] = uint32_t (dataPhys); prd[1] = uint32_t (dataPhys >> 32); prd[2] = 0; prd[3] = dataBytes - 1;
  }
#if Y700_UFS_STORE
  const DataWindow *window = y700storeWindow ();
#else
  const DataWindow *window = nullptr;
#endif
  if (const char *why = gateCommand (utrd, ucd (), ucdPhys, ucd () + kPrdtOffset, dataBytes, entries, dataPhys, &gWake, window))
    panic ("Y700Ufs: command refused by the read-only gate: %s (upiu %02x flags %02x lun %02x op %02x)", why, ucd ()[0], ucd ()[1], ucd ()[2], ucd ()[16]);
  cacheCivac (utrd, 32);
  cacheCivac (ucd (), kPrdtOffset + 16);
  if (dataBytes) cacheCivac (data (), dataBytes);
  uint64_t deadline;
  clock_interval_to_deadline (timeoutUs, kMicrosecondScale, &deadline);
  hcSet (kHcIs, 1, HcUse::Plain);                             // acknowledge an old completion only; error bits stay as evidence
  hcSet (kHcUtrldbr, 1, HcUse::Doorbell);
  uint32_t seen = 0, polls = 0;
  for (;;) {                                                  // reference A pollUfsTransfer; the check after the deadline decides
    const bool expired = mach_absolute_time () >= deadline;
    const uint32_t doorbell = hcRead (kHcUtrldbr) & 1;
    seen |= hcRead (kHcIs);
    if (seen & kUfsFatalStatus) { gHost.poisoned = true; diagnose ("fatal controller status"); return kIOReturnIOError; }
    if (!doorbell) {
      cacheInvalidate (utrd, 64);
      gHost.ocs = *reinterpret_cast<volatile uint32_t *> (utrd + 8) & 0xff;
      if (gHost.ocs != 15) break;
    }
    if (expired) { gHost.poisoned = true; diagnose ("command timeout"); return kIOReturnTimeout; }
    pollPause (++polls, 2, 50);                                // 50 spins of 2 us (a command takes ~100 us), then IOSleep (1)
  }
  cacheInvalidate (ucd (), kPrdtOffset);
  if (dataBytes) cacheInvalidate (data (), (dataBytes + 63) & ~63U);
  return gHost.ocs == 0 ? kIOReturnSuccess : kIOReturnIOError;
}

// Reference A hostResponseHeader: validate a completed response before reading its fields.
bool responseHeader (uint8_t type, uint8_t lun, uint8_t tag)
{
  const uint8_t *rsp = ucd () + kRspOffset;
  const unsigned length = (unsigned (rsp[10]) << 8) | rsp[11];
  return rsp[0] == type && rsp[3] == tag && rsp[2] == lun && !rsp[8] && length <= 512 - 32;
}

IOReturn nop ()
{
  if (!clearUcd ()) return kIOReturnNotReady;
  ucd ()[3] = 1;
  IOReturn r = submit (0, 0, 200000);
  if (r != kIOReturnSuccess) return r;
  const uint8_t *rsp = ucd () + kRspOffset;
  return responseHeader (0x20, 0, 1) && !rsp[10] && !rsp[11] && !rsp[6] && !rsp[7] ? kIOReturnSuccess : kIOReturnIOError;
}

// Reference A hostQueryRead, READ ATTRIBUTE only.
IOReturn queryAttribute (uint8_t idn, uint32_t *value)
{
  if (!clearUcd ()) return kIOReturnNotReady;
  uint8_t *u = ucd ();
  u[0] = 0x16; u[3] = 1; u[5] = 0x01; u[12] = 0x03; u[13] = idn;
  IOReturn r = submit (0, 0, 200000);
  if (r != kIOReturnSuccess) return r;
  const uint8_t *rsp = u + kRspOffset;
  if (!responseHeader (0x36, 0, 1) || rsp[10] || rsp[11] || rsp[12] != 0x03 || rsp[13] != idn || rsp[14] || rsp[15] || rsp[6]) return kIOReturnIOError;
  *value = be32 (rsp + 20);
  return kIOReturnSuccess;
}

// Reference A hostScsiPrepare + hostSubmit + hostScsiCheckResponse. *got: the bytes the device returned (an underflow is a short answer).
#if Y700_UFS_DATA_WRITES
IOReturn scsi (uint8_t lun, const uint8_t *cdb, unsigned cdbLength, uint32_t dataBytes, uint32_t timeoutUs, uint32_t *status, uint32_t *got,
              bool out = false)
#else
IOReturn scsi (uint8_t lun, const uint8_t *cdb, unsigned cdbLength, uint32_t dataBytes, uint32_t timeoutUs, uint32_t *status, uint32_t *got)
#endif
{
  *status = 0xffff; gHost.sense = 0; gHost.residual = 0; gHost.rspFlags = 0xff; gHost.rspSegment = 0xffff;
  if (got) *got = 0;
  if (!cdbLength || cdbLength > 16) return kIOReturnBadArgument;
  if (!clearUcd ()) return kIOReturnNotReady;
  uint8_t *u = ucd ();
#if Y700_UFS_DATA_WRITES
  u[0] = 0x01; u[1] = out ? 0x20 : dataBytes ? 0x40 : 0x00; u[2] = lun; u[3] = 0;   // task tag: request list entry 0; W (W1's writes) or R
#else
  u[0] = 0x01; u[1] = dataBytes ? 0x40 : 0x00; u[2] = lun; u[3] = 0;   // task tag: request list entry 0
#endif
  putBe32 (u + 12, dataBytes);
  for (unsigned i = 0; i < cdbLength; i++) u[16 + i] = cdb[i];
#if Y700_UFS_DATA_WRITES
  IOReturn r = submit (out ? 1 : dataBytes ? 2 : 0, dataBytes, timeoutUs);
#else
  IOReturn r = submit (dataBytes ? 2 : 0, dataBytes, timeoutUs);
#endif
  if (r != kIOReturnSuccess) return r;
  if (!responseHeader (0x21, lun, 0)) return kIOReturnIOError;
  const uint8_t *rsp = u + kRspOffset;
  *status = (uint32_t (rsp[6]) << 8) | rsp[7];
  gHost.residual = be32 (rsp + 12);
  gHost.rspFlags = rsp[1];
  gHost.rspSegment = uint16_t ((unsigned (rsp[10]) << 8) | rsp[11]);
  const unsigned length = (unsigned (rsp[10]) << 8) | rsp[11];
  if (length >= 2) {
    const unsigned senseLength = (unsigned (rsp[32]) << 8) | rsp[33];
    const uint8_t *sense = rsp + 34;
    if (senseLength <= length - 2 && senseLength >= 14 && ((sense[0] & 0x7f) == 0x70 || (sense[0] & 0x7f) == 0x71))
      gHost.sense = (uint32_t (sense[2] & 15) << 16) | (uint32_t (sense[12]) << 8) | sense[13];
  }
  const bool shortAnswer = (rsp[1] & 0x60) == 0x20 && gHost.residual && gHost.residual <= dataBytes;
  if (!*status && ((rsp[1] & 0x60) || gHost.residual) && !shortAnswer) return kIOReturnIOError;
  if (got) *got = shortAnswer ? dataBytes - gHost.residual : dataBytes;
  return *status == 0 ? kIOReturnSuccess : kIOReturnNotReady;
}

IOReturn read10 (uint32_t lba, uint16_t blocks)
{
  const uint8_t cdb[10] = { 0x28, 0, uint8_t (lba >> 24), uint8_t (lba >> 16), uint8_t (lba >> 8), uint8_t (lba), 0, uint8_t (blocks >> 8), uint8_t (blocks), 0 };
  uint32_t status, got;
  IOReturn r = scsi (0, cdb, 10, uint32_t (blocks) * kBlockBytes, 1000000, &status, &got);
  if (r == kIOReturnSuccess && got != uint32_t (blocks) * kBlockBytes) return kIOReturnUnderrun;
  if (r != kIOReturnSuccess) IOLog ("Y700Ufs: READ(10) lba %u x%u failed: %#x status %#x sense %06x\n", lba, blocks, r, status, gHost.sense);
  return r;
}

#if Y700_UFS_DATA_WRITES
// W1 (docs/w1-ufs-data.md 1.2, 1.5): WRITE(10) of `blocks` (1..32) blocks from slot 0's data area, and SYNCHRONIZE CACHE(10). Success only for a
// complete command: OCS 0, a valid response, GOOD, no overflow/underflow flag, residual 0 (scsi() accepts a short GOOD answer for reads; a write
// takes none). BUSY and TASK SET FULL are retried as reference A does (RootCommands.h:579-585: up to 50, 50 us doubling up to 1 ms); nothing
// else. 30 s per command (A UfsAsyncQueue.h:12). Ported from onepluspad-2pro-macos@403128f:drivers/soc/ufs/RootCommands.h:743-803.
IOReturn outCommand (const uint8_t *cdb, uint32_t bytes)
{
  uint32_t status = 0;
  IOReturn r = kIOReturnError;
  for (unsigned attempt = 0;; ++attempt) {
    r = scsi (0, cdb, 10, bytes, 30000000, &status, nullptr, bytes != 0);
    if (r != kIOReturnNotReady || (status != 0x08 && status != 0x28) || attempt >= 50) break;
    spinMicros (attempt < 4 ? 50U << attempt : 1000U);
  }
  if (r == kIOReturnSuccess && (status || gHost.residual || gHost.rspFlags || gHost.rspSegment)) r = kIOReturnIOError;   // nothing but a plain GOOD
  if (r != kIOReturnSuccess)
    IOLog ("Y700Ufs: %s failed: %#x status %#x sense %06x residual %u flags %02x\n", bytes ? "WRITE(10)" : "SYNCHRONIZE CACHE(10)", r, status,
           gHost.sense, gHost.residual, gHost.rspFlags);
  return r;
}
#endif

// Polls until any bit of mask is set; the same rule as waitRegister (the last check, after the deadline, decides).
bool waitAny (unsigned offset, uint32_t mask, unsigned timeoutMs)
{
  uint64_t deadline;
  clock_interval_to_deadline (timeoutMs, kMillisecondScale, &deadline);
  const uint64_t start = mach_absolute_time ();
  bool ok;
  for (gWait.polls = 1;; ++gWait.polls) {
    const bool expired = mach_absolute_time () >= deadline;
    const uint64_t t = mach_absolute_time ();
    const uint32_t v = hcRead (offset);
    if (gWait.polls <= 8) { gWait.at[gWait.polls - 1] = t - start; gWait.read[gWait.polls - 1] = mach_absolute_time () - t; }
    if ((ok = (v & mask) != 0) || expired) { gWait.late = ok && expired; break; }
    pollPause (gWait.polls, 10, 10);
  }
  gWait.ticks = mach_absolute_time () - start;
  return ok;
}

// The first polls of the last wait, each on a line: when its read began and how long the read took, in counter ticks and microseconds (for the
// timer investigation: the Hibern8 exit took 1.39 s in 2 polls on the tablet).
void logPolls (const char *what)
{
  for (uint32_t i = 0; i < gWait.polls && i < 8; ++i)
    IOLog ("Y700Ufs: %s poll %u: at %llu ticks = %llu us, read took %llu ticks = %llu us\n", what, i + 1, gWait.at[i],
           waitMicros (WaitStats { 0, gWait.at[i], {}, {}, false }), gWait.read[i], waitMicros (WaitStats { 0, gWait.read[i], {}, {}, false }));
}

const char *uicResultName (uint32_t r)
{
  switch (r) {
    case 0: return "SUCCESS"; case 1: return "INVALID_MIB_ATTRIBUTE"; case 2: return "INVALID_MIB_ATTRIBUTE_VALUE"; case 5: return "BAD_INDEX";
    case 8: return "PEER_COMMUNICATION_FAILURE"; case 9: return "BUSY"; case 10: return "DME_FAILURE"; default: return "?";
  }
}

// One UIC command (gateUic: DME_PEER_GET of PA_PWRMode, or DME_HIBERNATE_EXIT), as Linux ufshcd and reference A hostLinkCommand do it, corrected
// after the tablet (ufsgpt2, 2026-12-12): first the stale UIC bits of IS are cleared (write one to clear: UE, UPMS, UHXS, UHES, UCCS; the
// firmware left UCCS set), and logged before and after. DME_PEER_GET completes at UCCS; only then are its result (UICCMDARG2[7:0]) and value
// (UICCMDARG3) read. DME_HIBERNATE_EXIT completes at UHXS (ufshcd_uic_pwr_ctrl: UHXS, UHES or UE end it; UCCS is not waited for), and succeeded
// only with UHXS, without UHES or UE, and HCS.UPMCRS = PWR_LOCAL (1).
bool uicCommand (uint32_t command, uint32_t argument, uint32_t *result, uint32_t *value)
{
  if (!gateUic (command, argument)) panic ("Y700Ufs: UIC command refused by the read-only gate: %#x arg %#x", command, argument);
  *result = 0xff;
  if (value) *value = 0;
  if (!waitRegister (kHcHcs, 8, 8)) { IOLog ("Y700Ufs: UIC %#x: controller not ready for a UIC command, hcs=%08x\n", command, hcRead (kHcHcs)); return false; }
  const uint32_t before = traced ("hc", gHost.hc, kHcIs);
  if (before & kIsUic) hcSet (kHcIs, before & kIsUic, HcUse::Plain);
  const uint32_t cleared = traced ("hc", gHost.hc, kHcIs);
  IOLog ("Y700Ufs: UIC %#x arg %08x: is %08x before, %08x after clearing the UIC bits\n", command, argument, before, cleared);
  hcSet (kHcUcmdarg1, argument, HcUse::Uic);
  hcSet (kHcUcmdarg2, 0, HcUse::Uic);
  hcSet (kHcUcmdarg3, 0, HcUse::Uic);
  hcSet (kHcUiccmd, command, HcUse::Uic);
  bool ok;
  if (command == 0x18) {
    // The state read after the wait decides, not whether the wait saw it in time (ufsgpt3: ended=0 at 500 ms, then UHXS and UPMCRS=1).
    const bool ended = waitAny (kHcIs, kIsUhxs | kIsUhes | kIsUe, 2000);
    settle ();
    const uint32_t is = hcRead (kHcIs), upmcrs = (hcRead (kHcHcs) >> 8) & 7;
    if (is & kIsUccs) *result = hcRead (kHcUcmdarg2) & 0xff;
    ok = (is & kIsUhxs) && !(is & (kIsUhes | kIsUe | kUfsFatalStatus)) && upmcrs == 1;
    IOLog ("Y700Ufs: UIC 0x18 (Hibern8 exit): ended=%d late=%d after %u polls, %llu ticks = %llu us (cntfrq %llu) is=%08x uhxs=%u uhes=%u ue=%u "
           "upmcrs=%u result=%u -> %s\n", ended, gWait.late, gWait.polls, gWait.ticks, waitMicros (gWait), counterFrequency (), is, (is >> 5) & 1,
           (is >> 6) & 1, (is >> 2) & 1, upmcrs, *result, ok ? "ok" : "failed");
    logPolls ("Hibern8 exit");
  } else {
    waitRegister (kHcIs, kIsUccs, kIsUccs, 2000);
    settle ();
    const uint32_t is = hcRead (kHcIs);
    const bool done = is & kIsUccs;                             // the read after the wait decides
    if (done) { *result = hcRead (kHcUcmdarg2) & 0xff; if (value) *value = hcRead (kHcUcmdarg3); }
    ok = done && !(is & (kIsUe | kUfsFatalStatus));
    IOLog ("Y700Ufs: UIC %#x arg %08x: done=%d after %u polls, %llu us, is=%08x result=%u (%s) value=%08x upmcrs=%u\n", command, argument, done,
           gWait.polls, waitMicros (gWait), is, *result, uicResultName (*result), value ? *value : 0, (hcRead (kHcHcs) >> 8) & 7);
    logPolls ("peer get");
  }
  const uint32_t after = hcRead (kHcIs);
  if (after & kIsUic) hcSet (kHcIs, after & kIsUic, HcUse::Plain);
  return ok;
}

// Reference A hostWakeLink, with the decision made from a correct PA_PWRMode peer get: the peer answers (result 0) -> the link is active, no
// Hibern8 exit; it does not (PEER_COMMUNICATION_FAILURE, DME_FAILURE, ...) -> the link is taken to be in Hibern8, which is exited, and the peer
// must answer afterwards. One line says which and why. Auto-hibernate is turned off first, as reference A does.
const char *wakeLink ()
{
  if (traced ("hc", gHost.hc, kHcAhit)) hcSet (kHcAhit, 0, HcUse::Plain);
  if (hcRead (kHcAhit)) return "auto-hibernate could not be turned off";
  uint32_t result = 0, mode = 0;
  if (!uicCommand (0x03, kUicPeerPowerMode, &result, &mode)) return "UIC peer query did not complete";
  if (!result) {
    IOLog ("Y700Ufs: link decision: active, no Hibern8 exit (the peer answered PA_PWRMode=%#x)\n", mode);
    return nullptr;
  }
  IOLog ("Y700Ufs: link decision: Hibern8 exit, because the peer did not answer PA_PWRMode (result %u %s, upmcrs=%u)\n", result,
         uicResultName (result), (hcRead (kHcHcs) >> 8) & 7);
  if (!uicCommand (0x18, 0, &result, nullptr)) return "Hibern8 exit failed";
  // The proof that the link is up: the peer answers PA_PWRMode now.
  const bool answered = uicCommand (0x03, kUicPeerPowerMode, &result, &mode) && !result;
  IOLog ("Y700Ufs: link after Hibern8 exit: the peer %s PA_PWRMode (result %u %s, value %#x)\n", answered ? "answered" : "did NOT answer", result,
         uicResultName (result), mode);
  if (!answered) return "peer silent after Hibern8 exit";
  return nullptr;
}

// Reference A RootLayout.h rootCrc32.
uint32_t crc32 (const uint8_t *p, size_t bytes, bool header = false)
{
  uint32_t crc = 0xffffffffU;
  for (size_t i = 0; i < bytes; ++i) {
    crc ^= header && i >= 16 && i < 20 ? 0 : p[i];
    for (unsigned bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1)));
  }
  return ~crc;
}

void label (const uint8_t *utf16, unsigned chars, char *out)
{
  unsigned i = 0;
  for (; i < chars; ++i) {
    const unsigned ch = utf16[2 * i] | (unsigned (utf16[2 * i + 1]) << 8);
    if (!ch) break;
    out[i] = ch >= 32 && ch <= 126 ? char (ch) : '?';
  }
  out[i] = 0;
}

void ascii (const uint8_t *p, unsigned n, char *out)
{
  for (unsigned i = 0; i < n; ++i) out[i] = p[i] >= 32 && p[i] <= 126 ? char (p[i]) : '.';
  out[n] = 0;
}

// The commands, once the list is ours. Returns the reason it stopped, nullptr when the table was logged.
const char *readTable ()
{
  if (nop () != kIOReturnSuccess) return "NOP OUT failed";
  IOLog ("Y700Ufs: NOP OUT answered\n");
  uint32_t power = 0;
  if (queryAttribute (0x02, &power) != kIOReturnSuccess) return "power mode query failed";
  IOLog ("Y700Ufs: bCurrentPowerMode=%#x\n", power & 0xff);
  uint32_t status = 0, got = 0;
  if ((power & 0xff) != 0x11) {
    // Reference A and tb322fc hostBringUp: START STOP UNIT with POWER CONDITION ACTIVE to the UFS Device W-LU, then IOSleep (50), then TEST UNIT
    // READY. Here only with y700-ufs-wake=1, once, and after it bCurrentPowerMode is polled until ACTIVE (0x11).
    if (!gWake.enabled) return "device not ACTIVE; waking it needs y700-ufs-wake=1 (START STOP UNIT)";
    if (!wakeArm (gWake, power)) return "device not ACTIVE, and not in a power mode the one wake is for (0x33, 0x22)";
    IOLog ("Y700Ufs: wake: START STOP UNIT (POWER CONDITION ACTIVE) to LU 0xD0, bCurrentPowerMode was %#x\n", power & 0xff);
    const IOReturn r = scsi (0xd0, kWakeCdb, 6, 0, 2000000, &status, nullptr);
    IOLog ("Y700Ufs: wake: %#x status %#x sense %06x\n", r, status, gHost.sense);
    if (r != kIOReturnSuccess) return "START STOP UNIT failed (not sent again)";
    IOSleep (50);
    uint64_t deadline;
    clock_interval_to_deadline (2000, kMillisecondScale, &deadline);
    const uint64_t start = mach_absolute_time ();
    for (unsigned polls = 1;; ++polls) {                        // the query after the deadline decides
      const bool expired = mach_absolute_time () >= deadline;
      if (queryAttribute (0x02, &power) != kIOReturnSuccess) return "power mode query after the wake failed";
      if ((power & 0xff) == 0x11 || expired) {
        IOLog ("Y700Ufs: wake: bCurrentPowerMode=%#x after %u queries, %llu us\n", power & 0xff, polls,
               waitMicros (WaitStats { 0, mach_absolute_time () - start, {}, {}, false }));
        break;
      }
      IOSleep (10);
    }
    if ((power & 0xff) != 0x11) return "device not ACTIVE after the wake";
  }
  bool ready = false;
  for (unsigned attempt = 0; attempt < 20 && !ready && !gHost.poisoned; attempt++) {
    const uint8_t tur[6] = { 0, 0, 0, 0, 0, 0 };
    ready = scsi (0, tur, 6, 0, 200000, &status, nullptr) == kIOReturnSuccess;
    if (!ready) { IOLog ("Y700Ufs: TEST UNIT READY: status %#x sense %06x\n", status, gHost.sense); IOSleep (10); }
  }
  if (!ready) return "LUN 0 not ready";
  const uint8_t inquiry[6] = { 0x12, 0, 0, 0, 36, 0 };
  if (scsi (0, inquiry, 6, 36, 200000, &status, &got) == kIOReturnSuccess && got >= 36) {
    char vendor[9], product[17], revision[5];
    ascii (data () + 8, 8, vendor); ascii (data () + 16, 16, product); ascii (data () + 32, 4, revision);
    IOLog ("Y700Ufs: INQUIRY LUN0: type=%#x vendor='%s' product='%s' revision='%s'\n", data ()[0] & 0x1f, vendor, product, revision);
  } else {
    IOLog ("Y700Ufs: INQUIRY LUN0 failed: status %#x sense %06x\n", status, gHost.sense);
  }
  uint64_t lastLba = 0;
  uint32_t blockBytes = 0;
  for (unsigned attempt = 0; attempt < 3 && !gHost.poisoned; ++attempt) {      // tb322fc LunDiscovery.h: retry on unit attention
    const uint8_t cap10[10] = { 0x25 };
    if (scsi (0, cap10, 10, 8, 200000, &status, &got) == kIOReturnSuccess) { lastLba = be32 (data ()); blockBytes = be32 (data () + 4); break; }
    if ((gHost.sense >> 16) != 6) break;
  }
  if (lastLba == 0xffffffffULL) {
    const uint8_t cap16[16] = { 0x9e, 0x10, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 32, 0, 0 };
    if (scsi (0, cap16, 16, 32, 200000, &status, &got) == kIOReturnSuccess && got >= 12) {
      lastLba = (uint64_t (be32 (data ())) << 32) | be32 (data () + 4); blockBytes = be32 (data () + 8);
    }
  }
  IOLog ("Y700Ufs: READ CAPACITY LUN0: last lba %llu, %u-byte blocks, %llu MiB\n", lastLba, blockBytes, (lastLba + 1) * blockBytes >> 20);
  gHost.lastLba = lastLba;
  if (blockBytes != kBlockBytes || !lastLba) return "LUN 0 capacity unusable (not 4096-byte blocks)";
  {
    const uint8_t luns[12] = { 0xa0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0 };         // REPORT LUNS, 256 bytes, to its well-known LU
    if (scsi (0x81, luns, 12, 256, 200000, &status, &got) == kIOReturnSuccess && got >= 8) {
      const uint32_t n = be32 (data ()) / 8;
      IOLog ("Y700Ufs: REPORT LUNS: %u\n", n);
      for (uint32_t i = 0; i < n && 8 + 8 * i + 8 <= got; ++i) IOLog ("Y700Ufs:   lun %02x%02x\n", data ()[8 + 8 * i], data ()[9 + 8 * i]);
    } else {
      IOLog ("Y700Ufs: REPORT LUNS failed: status %#x sense %06x (not needed)\n", status, gHost.sense);
    }
  }
  if (gHost.poisoned) return "transport failed";
  // Protective MBR and the primary GPT (reference A findRootLayout's checks).
  if (read10 (0, 2) != kIOReturnSuccess) return "LBA 0-1 read failed";
  const uint8_t *mbr = data (), *h = data () + kBlockBytes;
  IOLog ("Y700Ufs: LBA0 signature %02x%02x, partition type %02x\n", mbr[510], mbr[511], mbr[450]);
  const uint32_t headerBytes = le32 (h + 12);
  if (le32 (h) != 0x20494645U || le32 (h + 4) != 0x54524150U) return "no GPT header at LBA 1";
  if (le32 (h + 8) != 0x00010000 || headerBytes < 92 || headerBytes > kBlockBytes || le32 (h + 20) || le64 (h + 24) != 1 ||
      crc32 (h, headerBytes, true) != le32 (h + 16)) return "GPT header CRC/revision";
  const uint64_t backup = le64 (h + 32), first = le64 (h + 40), last = le64 (h + 48), entriesLba = le64 (h + 72);
  char diskGuid[37];                                          // the table's label-id, as sfdisk prints it
  snprintf (diskGuid, sizeof (diskGuid), "%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X", le32 (h + 56), h[60] | (h[61] << 8), h[62] | (h[63] << 8),
            h[64], h[65], h[66], h[67], h[68], h[69], h[70], h[71]);
  const uint32_t count = le32 (h + 80), entryBytes = le32 (h + 84), entriesCrc = le32 (h + 88);
  IOLog ("Y700Ufs: GPT LUN0: header ok, usable %llu..%llu, backup %llu, %u entries of %u bytes at lba %llu\n", first, last, backup, count, entryBytes, entriesLba);
  if (entryBytes != 128 || entriesLba < 2 || entriesLba > 64 || !count || count > 128 || backup > lastLba) return "GPT geometry";
  const uint32_t blocks = (count * 128 + kBlockBytes - 1) / kBlockBytes;
  if (read10 (uint32_t (entriesLba), uint16_t (blocks)) != kIOReturnSuccess) return "GPT entries read failed";
  if (crc32 (data (), count * 128) != entriesCrc) return "GPT entries CRC";
  unsigned used = 0;
  for (uint32_t index = 0; index < count; index++) {
    const uint8_t *e = data () + index * 128;
    bool any = false;
    for (unsigned i = 0; i < 16; ++i) any |= e[i] != 0;
    if (!any) continue;
    ++used;
    char name[37];
    label (e + 56, 36, name);
    const uint64_t f = le64 (e + 32), l = le64 (e + 40);
    IOLog ("Y700Ufs: GPT LUN0 entry=%u name=%s type=%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x first=%llu last=%llu mib=%llu attr=%016llx\n",
           index + 1, name, le32 (e), e[4] | (e[5] << 8), e[6] | (e[7] << 8), e[8], e[9], e[10], e[11], e[12], e[13], e[14], e[15], f, l,
           l >= f ? ((l - f + 1) * kBlockBytes) >> 20 : 0, le64 (e + 48));
  }
  IOLog ("Y700Ufs: GPT LUN0: %u partitions, label-id %s\n", used, diskGuid);
  // y700-ufs-expect-gpt=LABELID,COUNT: compare with a backup of the table (sfdisk's label-id and its number of partitions), one verdict line.
  char expect[64];
  if (PE_parse_boot_arg_str ("y700-ufs-expect-gpt", expect, sizeof (expect)) && expect[0]) {   // a string: it may begin with digits
    char wantGuid[37];
    unsigned want = 0;
    const bool valid = parseExpectGpt (expect, wantGuid, &want);   // Y700UfsGate.h, tested in tests/gate_test.cpp
    bool same = valid && want == used;
    for (unsigned i = 0; same && i < 36; ++i) same = wantGuid[i] == diskGuid[i];
    if (!valid) IOLog ("Y700Ufs: GPT check against the backup: y700-ufs-expect-gpt is not LABELID,COUNT (36-character GUID, 0..128); not compared\n");
    else IOLog ("Y700Ufs: GPT check against the backup: label-id %s (want %s), %u partitions (want %u): %s\n", diskGuid, wantGuid, used, want,
                same ? "the same" : "DIFFERENT");
  }
  return nullptr;
}
}

// The block layer's transport (Y700RoBlock.h): READ(10) through submit(), at most kDataMax per command, copied out of slot 0's data area.
// The block layer's lock serializes the calls.
IOReturn ufsTransportRead (void *, uint64_t lba, uint32_t count, void *dst)
{
  for (uint32_t done = 0; done < count;) {
    const uint32_t n = count - done > kDataMax / kBlockBytes ? kDataMax / kBlockBytes : count - done;
    const uint64_t at = lba + done;                              // lba <= lastLba (checked below before any use), so no sum wraps
    if (lba > gHost.lastLba || done > gHost.lastLba - lba || n - 1 > gHost.lastLba - at || gHost.lastLba > 0xffffffffULL) return kIOReturnBadArgument;
    if (const IOReturn r = read10 (uint32_t (at), uint16_t (n))) return r;
    memcpy (static_cast<uint8_t *> (dst) + uint64_t (done) * kBlockBytes, data (), size_t (n) * kBlockBytes);
    done += n;
  }
  return kIOReturnSuccess;
}

#if Y700_UFS_DATA_WRITES
// The store's transport (Y700UfsStore.h), with gLock held: WRITE(10) of 1..32 blocks inside LUN 0 (the gate admits only the sealed window),
// and SYNCHRONIZE CACHE(10).
static IOReturn ufsTransportWrite (void *, uint64_t lba, uint32_t count, const void *src, bool fua)
{
  if (!count || count > kDataMax / kBlockBytes || lba > gHost.lastLba || count - 1 > gHost.lastLba - lba || gHost.lastLba > 0xffffffffULL) return kIOReturnBadArgument;
  if (!clearUcd ()) return kIOReturnNotReady;                // a poisoned host or a busy slot 0: its data area is not ours to touch
  memcpy (data (), src, size_t (count) * kBlockBytes);
  const uint8_t cdb[10] = { 0x2a, uint8_t (fua ? 0x08 : 0), uint8_t (lba >> 24), uint8_t (lba >> 16), uint8_t (lba >> 8), uint8_t (lba), 0, 0, uint8_t (count), 0 };
  return outCommand (cdb, count * kBlockBytes);
}
static IOReturn ufsTransportSync (void *)
{
  const uint8_t cdb[10] = { 0x35 };
  return outCommand (cdb, 0);
}
#endif

bool y700ufsReadTable (const Y700UfsPlace *place, bool wake, const char *publish, IOService *owner)
{
  // Once per boot: the read mode (and with it the one wake) never runs a second time, even if the driver is started again.
  static bool ran = false;
  if (__atomic_exchange_n (&ran, true, __ATOMIC_ACQ_REL)) { IOLog ("Y700Ufs: read mode already ran this boot; not again\n"); return false; }
  IOLog ("Y700Ufs: read mode: LUN 0 partition table (read-only command list)%s\n", wake ? ", y700-ufs-wake=1: one START STOP UNIT allowed" : "");
  bzero (&gHost, sizeof (gHost));
  gWake = WakeLatch { wake, false, false };                   // set this once only (see above), so a used wake stays used
  // 1. Check again what the probe saw, right before anything changes.
  uintptr_t gccVa = 0, smmuVa = 0;
  IOMemoryMap *gccMap = mapRo (place->gcc + (GCC_UFS_PHY_GDSCR & ~0xfffU), 0x1000, &gccVa);
  if (!gccVa) { IOLog ("Y700Ufs: read done: refused: GCC mapping failed\n"); return false; }
  constexpr unsigned page = GCC_UFS_PHY_GDSCR & ~0xfffU;
  const auto g = [gccVa](unsigned off) { return traced ("gcc", gccVa, off - page); };
  const uint32_t gdsc = g (GCC_UFS_PHY_GDSCR), axi = g (GCC_UFS_PHY_AXI_ENABLE), ahb = g (GCC_UFS_PHY_AHB_ENABLE), aggre = g (GCC_AGGRE_UFS_PHY_AXI_ENABLE);
  const bool clocks = ufsBusClocksOn (gdsc, axi, ahb, aggre);
  gccMap->release ();
  IOLog ("Y700Ufs: step: GCC checked again (clocks %d), its mapping released\n", clocks);
  if (!clocks) { IOLog ("Y700Ufs: read done: refused: UFS power or bus clocks off\n"); return false; }
  // 2. Slot 0's region (reference A hostBringUp's one-slot form).
  gHost.dma = IOBufferMemoryDescriptor::inTaskWithOptions (kernel_task,
    static_cast<IOOptionBits> (kIODirectionInOut) | static_cast<IOOptionBits> (kIOMemoryPhysicallyContiguous) | static_cast<IOOptionBits> (kIOMemoryMapperNone),
    kDmaBytes, 4096);
  IOByteCount contiguous = 0;
  if (gHost.dma) {
    gHost.virt = static_cast<uint8_t *> (gHost.dma->getBytesNoCopy ());
    gHost.phys = gHost.dma->getPhysicalSegment (0, &contiguous, kIOMemoryMapperNone);
  }
  if (!gHost.virt || !gHost.phys || (gHost.phys & 4095) || contiguous < kDmaBytes) { IOLog ("Y700Ufs: read done: refused: DMA region\n"); return false; }
  bzero (gHost.virt, kDmaBytes);
  cacheCivac (gHost.virt, kDmaBytes);
  IOLog ("Y700Ufs: DMA region %#llx, %u bytes\n", gHost.phys, kDmaBytes);
  IOMemoryMap *smmuMap = mapRo (place->smmu, Y700_UFS_SMMU_SIZE, &smmuVa);
  if (!smmuVa) { IOLog ("Y700Ufs: read done: refused: SMMU mapping failed\n"); return false; }
  IOLog ("Y700Ufs: step: SMMU mapped read-only at %#lx, cache mode %#x\n", smmuVa, unsigned (smmuMap->getMapOptions () & kIOMapCacheMask));
  // Every SMMU load waits for its completion; the global and context bank ones, and every 32nd stream-match group, are logged.
  const EldenUfsIdentity id = ufsIdentityRoute (uint16_t (place->sid), gHost.phys, kDmaBytes, [smmuVa](unsigned off) {
    if ((off >= 0x800 && off < 0x1000) && (off & 0x7f)) { const uint32_t v = *reinterpret_cast<volatile uint32_t *> (smmuVa + off); settle (); return v; }
    return traced ("smmu", smmuVa, off);
  });
  IOLog ("Y700Ufs: step: identity route: %s\n", id.error ? id.error : "ok");
  smmuMap->release ();
  IOLog ("Y700Ufs: step: SMMU mapping released\n");
  if (id.error) { IOLog ("Y700Ufs: read done: refused: %s (no SMMU write in this driver)\n", id.error); return false; }
  // 3. The controller, writable only through hcSet.
  // The same cache mode as the probe's read-only mappings (Y700_UFS_MAP_CACHE), only writable. Nothing is written until "taking over".
  IODeviceMemory *memory = IODeviceMemory::withRange (place->hc, Y700_UFS_HC_SIZE);
  if (memory) { gHost.hcMap = memory->map (kIOMapAnywhere | Y700_UFS_MAP_CACHE); memory->release (); }
  if (!gHost.hcMap) { IOLog ("Y700Ufs: read done: refused: controller mapping failed\n"); return false; }
  gHost.hc = static_cast<uintptr_t> (gHost.hcMap->getVirtualAddress ());
  IOLog ("Y700Ufs: step: controller mapped writable at %#lx, cache mode %#x (asked %#x), %llu bytes\n", gHost.hc,
         unsigned (gHost.hcMap->getMapOptions () & kIOMapCacheMask), unsigned (Y700_UFS_MAP_CACHE), uint64_t (gHost.hcMap->getLength ()));
  const uint32_t cap = traced ("hc", gHost.hc, kHcCap);
  const uint32_t mcq = (cap & 0x40000000U) ? traced ("hc", gHost.hc, kHcMcqConfig) : 0;
  const uint32_t hce = traced ("hc", gHost.hc, kHcHce), hcs = traced ("hc", gHost.hc, kHcHcs);
  const uint32_t db = traced ("hc", gHost.hc, kHcUtrldbr), tdb = traced ("hc", gHost.hc, kHcUtmrldbr), is = traced ("hc", gHost.hc, kHcIs);
  if (const char *why = ufsTakeoverRefusal (cap, mcq, hce, hcs, db, tdb, is)) {
    IOLog ("Y700Ufs: read done: refused: %s\n", why); return false;
  }
  // The probe's view once more through this mapping, right before the first write.
  IOLog ("Y700Ufs: step: the probe's view again\n");
  const uint32_t hce2 = traced ("hc", gHost.hc, kHcHce), hcs2 = traced ("hc", gHost.hc, kHcHcs), is2 = traced ("hc", gHost.hc, kHcIs);
  IOLog ("Y700Ufs: step: hce=%08x hcs=%08x is=%08x (probe: hce, hcs, is as above)\n", hce2, hcs2, is2);
  // 4. Take the request list over (reference A hostStopQueue, hostStartQueue).
  const uint32_t oldList = traced ("hc", gHost.hc, kHcUtrlba), oldListHigh = traced ("hc", gHost.hc, kHcUtrlbau);
  const uint32_t oldAhit = traced ("hc", gHost.hc, kHcAhit), oldIe = traced ("hc", gHost.hc, kHcIe);
  IOLog ("Y700Ufs: firmware's list %08x%08x ahit %08x ie %08x; taking over\n", oldListHigh, oldList, oldAhit, oldIe);
  hcSet (kHcIe, 0, HcUse::Plain);
  hcSet (kHcUtrlrsr, 0, HcUse::Plain);
  if (!waitRegister (kHcUtrlrsr, 1, 0)) { diagnose ("list stop"); IOLog ("Y700Ufs: read done: refused: request list did not stop\n"); return false; }
  if (const char *why = wakeLink ()) { diagnose ("link"); IOLog ("Y700Ufs: read done: stopped: %s\n", why); return false; }
  hcSet (kHcUtriacr, 0, HcUse::Plain);
  hcSet (kHcUtrlba, uint32_t (gHost.phys), HcUse::Plain);
  hcSet (kHcUtrlbau, uint32_t (gHost.phys >> 32), HcUse::Plain);
  if (hcRead (kHcUtrlba) != uint32_t (gHost.phys) || hcRead (kHcUtrlbau) != uint32_t (gHost.phys >> 32)) { IOLog ("Y700Ufs: read done: stopped: list address readback\n"); return false; }
  hcSet (kHcIs, hcRead (kHcIs) & kIsClearable, HcUse::Plain);
  hcSet (kHcUtrlrsr, 1, HcUse::Plain);
  if (!waitRegister (kHcUtrlrsr, 1, 1) || !waitRegister (kHcHcs, 3, 3)) { diagnose ("list start"); IOLog ("Y700Ufs: read done: stopped: request list not ready\n"); return false; }
  // 5. The commands.
  const char *why = readTable ();
  IOLog ("Y700Ufs: read done: %s%s\n", why ? "stopped: " : "partition table logged", why ? why : "");
  // W1: one lock for slot 0 from here on, kept for good: the root's read-only devices and the store share it (docs 1.4).
  if (!why && !(gLock = IOLockAlloc ())) why = "no lock";
#if Y700_UFS_STORE
  if (!why) {
#if Y700_UFS_DATA_WRITES
    y700storeAttach ({ "UFS LUN0", gLock, gHost.lastLba, nullptr, ufsTransportRead, ufsTransportWrite, ufsTransportSync });
#else
    y700storeAttach ({ "UFS LUN0", gLock, gHost.lastLba, nullptr, ufsTransportRead });
#endif
  } else {
    y700storeGone (why);
  }
  // The store builds publish macos_root only: macos_data is never an IOMedia (docs 2).
  if (publish && publish[0] && strcmp (publish, "macos_root")) { IOLog ("Y700Ufs: y700-ufs-publish=%s refused: the store build publishes macos_root only\n", publish); publish = nullptr; }
#endif
  // y700-ufs-publish=NAME: that LUN 0 partition as a read-only block device (Y700RoBlock.h), read through this same command path.
  bool published = false;
  if (!why && publish && publish[0]) {
    static Y700RoTransport ufs;                                 // must stay valid for good
    ufs = { "UFS LUN0", kBlockBytes, gHost.lastLba + 1, kDataMax / kBlockBytes, nullptr, ufsTransportRead, gLock };
    uint8_t *scratch = static_cast<uint8_t *> (IOMallocData (32 * kBlockBytes));
    uint64_t first = 0, last = 0;
    IOLockLock (gLock);                                         // the store may already read through slot 0 (W1): the lock, as everywhere
    const bool found = scratch && y700roFindPartition (ufs, publish, scratch, &first, &last) && last <= 0xffffffffULL;
    IOLockUnlock (gLock);
    published = found && y700roPublish (owner, ufs, first, last, publish);
    if (scratch) IOFreeData (scratch, 32 * kBlockBytes);
    IOLog ("Y700Ufs: publish '%s': %s\n", publish, published ? "done" : "not published");
  }
#if Y700_UFS_STORE
  if (published) y700storePublished ();
  else y700storeGone ("nothing published: the request list stops");
#endif
  if (!published && !gHost.poisoned) hcSet (kHcUtrlrsr, 0, HcUse::Plain);  // nothing to read any more: leave the list stopped
  return published;
}
