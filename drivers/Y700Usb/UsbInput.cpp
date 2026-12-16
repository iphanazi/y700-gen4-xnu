// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700UsbKeyboardHID (IOHIDDevice) and asynchronous keyboard HID dispatch worker for Y700Usb.
//
// Ported in design from:
//   - onepluspad-2pro-macos@403128f:drivers/soc/usb/PianoDwc3/PianoDwc3.cpp (PianoUsbHID, hidThread)
//   - drivers/Y700Touch/Y700Touch.cpp (IOHIDDevice subclass & 334-slot vtable contract, atomic stop join)
//
// Privacy & safety invariants:
//   - Default OFF; only started by Y700Usb when y700-usb-console=1 AND y700-usb-input=1 AND DWC3 is up.
//   - Typed text is NEVER logged to IOLog or echoed back over CDC; only counts are logged/replied.
//   - Zero PMIC, zero MMIO, zero storage references, zero locks touched on panic path.
#include "UsbInput.h"
#include "UsbInputMouse.h"
#include "UsbInputParser.h"

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IOService.h>
#include <IOKit/hid/IOHIDDevice.h>
#include <IOKit/hid/IOHIDKeys.h>
#include <kern/clock.h>
#include <kern/debug.h>
#include <kern/thread.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <libkern/libkern.h>
#include <stdarg.h>
#include <stdint.h>
#include <string.h>

class Y700UsbKeyboardHID : public IOHIDDevice {
  OSDeclareDefaultStructors(Y700UsbKeyboardHID)
public:
  IOReturn newReportDescriptor(IOMemoryDescriptor **descriptor) const override
  {
    if (!descriptor) return kIOReturnBadArgument;
    *descriptor = IOBufferMemoryDescriptor::withBytes(
        y700usb::kBootKeyboardDescriptor, sizeof y700usb::kBootKeyboardDescriptor, kIODirectionNone);
    return *descriptor ? kIOReturnSuccess : kIOReturnNoMemory;
  }
  OSString *newTransportString() const override       { return OSString::withCString("USB"); }
  OSString *newManufacturerString() const override    { return OSString::withCString("UniXNU"); }
  OSString *newProductString() const override         { return OSString::withCString("Y700 USB Keyboard"); }
  OSString *newSerialNumberString() const override    { return OSString::withCString("Y700UsbKbd0"); }
  OSNumber *newVendorIDNumber() const override        { return OSNumber::withNumber(y700usb::kUsbKbdVendorId, 32); }
  OSNumber *newProductIDNumber() const override       { return OSNumber::withNumber(y700usb::kUsbKbdProductId, 32); }
  OSNumber *newLocationIDNumber() const override      { return OSNumber::withNumber(0x50550000U, 32); }
  OSNumber *newPrimaryUsagePageNumber() const override { return OSNumber::withNumber(0x01U, 32); }
  OSNumber *newPrimaryUsageNumber() const override    { return OSNumber::withNumber(0x06U, 32); }
  // Accept keyboard LED output reports (Report ID 5: Caps Lock / Num Lock / etc.) cleanly.
  IOReturn setReport(IOMemoryDescriptor *report, IOHIDReportType reportType, IOOptionBits) override
  {
    return (report && reportType == kIOHIDReportTypeOutput) ? kIOReturnSuccess : kIOReturnUnsupported;
  }
};

OSDefineMetaClassAndStructors(Y700UsbKeyboardHID, IOHIDDevice)

// K5g: relative mouse (5 buttons, 16-bit X/Y, wheel, AC Pan) fed by the console's `m` command (UsbInputMouse.h).
// A separate IOHIDDevice (VID 0x1af4 PID 0x5056) next to the keyboard; not a USB function.
class Y700UsbMouseHID : public IOHIDDevice {
  OSDeclareDefaultStructors(Y700UsbMouseHID)
public:
  IOReturn newReportDescriptor(IOMemoryDescriptor **descriptor) const override
  {
    if (!descriptor) return kIOReturnBadArgument;
    *descriptor = IOBufferMemoryDescriptor::withBytes(
        y700usb::kMouseDescriptor, sizeof y700usb::kMouseDescriptor, kIODirectionNone);
    return *descriptor ? kIOReturnSuccess : kIOReturnNoMemory;
  }
  OSString *newTransportString() const override       { return OSString::withCString("USB"); }
  OSString *newManufacturerString() const override    { return OSString::withCString("UniXNU"); }
  OSString *newProductString() const override         { return OSString::withCString("Y700 USB Mouse"); }
  OSString *newSerialNumberString() const override    { return OSString::withCString("Y700UsbMouse0"); }
  OSNumber *newVendorIDNumber() const override        { return OSNumber::withNumber(y700usb::kUsbMouseVendorId, 32); }
  OSNumber *newProductIDNumber() const override       { return OSNumber::withNumber(y700usb::kUsbMouseProductId, 32); }
  OSNumber *newLocationIDNumber() const override      { return OSNumber::withNumber(0x50560000U, 32); }
  OSNumber *newPrimaryUsagePageNumber() const override { return OSNumber::withNumber(0x01U, 32); }
  OSNumber *newPrimaryUsageNumber() const override    { return OSNumber::withNumber(0x02U, 32); }
  IOReturn setReport(IOMemoryDescriptor *, IOHIDReportType, IOOptionBits) override { return kIOReturnUnsupported; }
};

OSDefineMetaClassAndStructors(Y700UsbMouseHID, IOHIDDevice)

namespace y700usb {
namespace {

enum InputState : int32_t {
  kInputIdle     = 0,
  kInputStarting = 1,
  kInputRunning  = 2,
  kInputStopping = 3,
};

constexpr unsigned kQueueSlots     = 8U;
constexpr unsigned kReplyRingBytes = 4096U;

struct QueuedJob {
  uint32_t           seq;
  uint32_t           connGen;
  unsigned           count;
  BootKeyboardReport reports[kMaxReportsPerCmd];
};

volatile int32_t          gState           = kInputIdle;
IOService                *gActiveOwner     = nullptr;
IOLock                   *gInputLock       = nullptr;
Y700UsbKeyboardHID       *gKbdHid          = nullptr;
IONotifier               *gEventNotifier   = nullptr;
bool                      gDebug           = false;
uint32_t                  gHandleErrLogs   = 0;
QueuedJob                *gQueue           = nullptr;  // kQueueSlots entries (heap allocated only when enabled)
unsigned                  gQHead           = 0;
unsigned                  gQTail           = 0;
unsigned                  gQCount          = 0;
bool                      gReleaseWanted   = false;
bool                      gFaulted         = false;
uint32_t                  gReleaseAckSeqs[kQueueSlots] = {};
uint32_t                  gReleaseAckGens[kQueueSlots] = {};
unsigned                  gReleaseAckCount = 0;
uint32_t                  gConnGen         = 0;
uint32_t                  gNextSeq         = 0;
uint32_t                  gCommandsDone    = 0;
uint64_t                  gReportsSent     = 0;
uint32_t                  gParseErrors     = 0;
uint32_t                  gSendErrors      = 0;

// K5g mouse: its own lock and thread, so typing (20 ms pacing on gInputLock) never delays the pointer and vice versa.
// Lock order: gInputLock and gMouseLock are never held together.
IOLock                   *gMouseLock       = nullptr;
Y700UsbMouseHID          *gMouseHid        = nullptr;
MouseCoalescer           *gMouse           = nullptr;  // heap, guarded by gMouseLock
volatile int32_t          gMouseActive     = 0;        // 1 while the mouse thread runs and accepts `m`
volatile int32_t          gMouseThreadAlive = 0;
int32_t                   gMouseWake       = 0;        // wait channel
bool                      gMouseReleaseWanted = false;
bool                      gMouseFaulted    = false;
uint32_t                  gMouseLines      = 0;
uint64_t                  gMouseReports    = 0;
uint32_t                  gMouseParseErrors = 0;
uint32_t                  gMouseSendErrors = 0;
uint32_t                  gMouseHandleErrLogs = 0;

uint8_t                  *gReplyBuf        = nullptr;
uint32_t                  gReplyHead       = 0;
uint32_t                  gReplyTail       = 0;

// Scratch parser & worker job workspaces (heap allocated in inputStart so worker never allocates).
ParsedInputCmd           *gParseScratch    = nullptr;
QueuedJob                *gWorkJob         = nullptr;
volatile int32_t          gInFlight        = 0;

struct InFlightGuard {
  bool entered = false;
  InFlightGuard()
  {
    if (__atomic_load_n(&gState, __ATOMIC_ACQUIRE) != kInputRunning) return;
    __atomic_add_fetch(&gInFlight, 1, __ATOMIC_ACQ_REL);
    if (__atomic_load_n(&gState, __ATOMIC_ACQUIRE) == kInputRunning &&
        __atomic_load_n(&gInputLock, __ATOMIC_ACQUIRE) != nullptr) {
      entered = true;
    } else {
      __atomic_sub_fetch(&gInFlight, 1, __ATOMIC_ACQ_REL);
    }
  }
  ~InFlightGuard()
  {
    if (entered) __atomic_sub_fetch(&gInFlight, 1, __ATOMIC_ACQ_REL);
  }
};

bool stopRequested()
{
  return __atomic_load_n(&gState, __ATOMIC_ACQUIRE) == kInputStopping;
}

void pushReplyLocked(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void pushReplyLocked(const char *fmt, ...)
{
  if (!gReplyBuf) return;
  char tmp[160];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
  va_end(ap);
  if (n <= 0) return;
  const uint32_t len = uint32_t(n < int(sizeof tmp) ? n : int(sizeof tmp) - 1);
  const uint32_t used = gReplyHead - gReplyTail;
  const uint32_t space = kReplyRingBytes - used;
  const uint32_t take = len < space ? len : space;
  for (uint32_t i = 0; i < take; ++i) {
    gReplyBuf[(gReplyHead + i) % kReplyRingBytes] = uint8_t(tmp[i]);
  }
  gReplyHead += take;
}

bool sendBootReport(const BootKeyboardReport &r)
{
  if (!gKbdHid) return false;
  // Allocate a fresh immutable report descriptor per handleReport() call (matching Ref A
  // PianoDwc3.cpp:2527) so asynchronous IOHIDEventDriver consumption can never observe a
  // mutated buffer from the subsequent release report.
  IOBufferMemoryDescriptor *report =
      IOBufferMemoryDescriptor::withBytes(r.bytes, kBootReportBytes, kIODirectionNone);
  const IOReturn rc = report ? gKbdHid->handleReport(report) : kIOReturnNoMemory;
  OSSafeReleaseNULL(report);
  if (gDebug) {
    // Debug mode (y700-usb-input-debug=1) logs ONLY raw HID report bytes (Report ID, modifier
    // mask, HID usage codes) and handleReport() IOReturn — NEVER logs `type` command plaintext.
    IOLog("Y700UsbInput: dbg report[9]=%02x %02x %02x %02x %02x %02x %02x %02x %02x handleReport=0x%x\n",
          r.bytes[0], r.bytes[1], r.bytes[2], r.bytes[3], r.bytes[4],
          r.bytes[5], r.bytes[6], r.bytes[7], r.bytes[8], unsigned(rc));
  } else if (rc != kIOReturnSuccess && ++gHandleErrLogs <= 5U) {
    IOLog("Y700UsbInput: handleReport failed rc=0x%x\n", unsigned(rc));
  }
  return rc == kIOReturnSuccess;
}

bool sendMouseReport(const MouseReport &r)
{
  if (!gMouseHid) return false;
  // Fresh immutable buffer per report, as the keyboard (IOHIDEventDriver may read it asynchronously).
  IOBufferMemoryDescriptor *report =
      IOBufferMemoryDescriptor::withBytes(r.bytes, kMouseReportBytes, kIODirectionNone);
  const IOReturn rc = report ? gMouseHid->handleReport(report) : kIOReturnNoMemory;
  OSSafeReleaseNULL(report);
  if (rc != kIOReturnSuccess && ++gMouseHandleErrLogs <= 5U) {
    IOLog("Y700UsbInput: mouse handleReport failed rc=0x%x\n", unsigned(rc));
  }
  return rc == kIOReturnSuccess;
}

bool sendMouseAllUp()
{
  const MouseReport up = makeMouseAllUpReport();
  for (unsigned attempt = 0; attempt < 3U; ++attempt) {
    if (sendMouseReport(up)) return true;
    if (attempt + 1U < 3U) IOSleep(2);
  }
  return false;
}

bool hidEventServicePublished(void *, void *, IOService *service, IONotifier *)
{
  if (!service) return true;
  // Walk ancestors using retained copyParentEntry() references (never borrowed getProvider()
  // pointers) so concurrent detachment of unrelated services cannot cause a UAF.
  IORegistryEntry *cur = service->copyParentEntry(gIOServicePlane);
  for (unsigned depth = 0; cur && depth < 8U; ++depth) {
    if (OSDynamicCast(Y700UsbKeyboardHID, cur) || OSDynamicCast(Y700UsbMouseHID, cur)) {
      IOLog("Y700UsbInput: event service %s published on Y700 USB %s\n",
            service->getMetaClass()->getClassName(), OSDynamicCast(Y700UsbMouseHID, cur) ? "Mouse" : "Keyboard");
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

bool sendAllUpRelease()
{
  const bool ok = sendAllUpReleaseWithRetries(sendBootReport, [](unsigned ms) { IOSleep(ms); }, 3U);
  if (!ok) {
    IOLog("Y700UsbInput: FAULT: failed to send all-up release report after 3 attempts\n");
  }
  return ok;
}

void enterFaultedLocked()
{
  gFaulted = true;
  gQHead = gQTail = gQCount = 0;
  gReleaseWanted = false;
  gReleaseAckCount = 0;
}

// Interruptible, deadline-based pacing wait on gInputLock/&gQCount.
// Wakes immediately via IOLockWakeup on stop, emergency release, or disconnect,
// while spurious wakeups (such as another normal command enqueuing) resume sleeping
// until the original deadline expires.
bool waitInterruptibleMs(unsigned ms, bool checkJobCancel, uint32_t jobGen)
{
  uint64_t intervalAbs = 0;
  if (ms > 0U) {
    clock_interval_to_absolutetime_interval(ms, kMillisecondScale, &intervalAbs);
  }
  IOLockLock(gInputLock);
  auto shouldAbort = [&]() -> bool {
    if (stopRequested() || gReleaseWanted) return true;
    if (checkJobCancel && gConnGen != jobGen) return true;
    return false;
  };
  const bool completed = waitInterruptibleDeadline(
      intervalAbs,
      []() -> uint64_t {
        uint64_t now = 0;
        clock_get_uptime(&now);
        return now;
      },
      [](uint64_t deadline) {
        (void)IOLockSleepDeadline(gInputLock, &gQCount, AbsoluteTime(deadline), THREAD_UNINT);
      },
      shouldAbort);
  IOLockUnlock(gInputLock);
  return completed;
}

void teardownMouseHid(IOService *owner)
{
  if (gMouseHid) {
    gMouseHid->terminate();
    if (owner) gMouseHid->detach(owner);
    OSSafeReleaseNULL(gMouseHid);
  }
}

// The keyboard only: the keyboard fault paths call this while the mouse thread may still be sending (Codex P0).
void teardownHid(IOService *owner)
{
  if (gKbdHid) {
    gKbdHid->terminate();
    if (owner) gKbdHid->detach(owner);
    OSSafeReleaseNULL(gKbdHid);
  }
}

// Everything, notifier included: only once the mouse thread has exited (or never started), so nothing else touches gMouseHid.
void teardownAllHid(IOService *owner)
{
  if (gEventNotifier) {
    gEventNotifier->remove();
    gEventNotifier = nullptr;
  }
  teardownMouseHid(owner);
  teardownHid(owner);
}

void freeResources()
{
  if (gQueue) {
    IOFreeData(gQueue, sizeof(QueuedJob) * kQueueSlots);
    gQueue = nullptr;
  }
  if (gReplyBuf) {
    IOFreeData(gReplyBuf, kReplyRingBytes);
    gReplyBuf = nullptr;
  }
  if (gParseScratch) {
    IOFreeData(gParseScratch, sizeof(ParsedInputCmd));
    gParseScratch = nullptr;
  }
  if (gWorkJob) {
    IOFreeData(gWorkJob, sizeof(QueuedJob));
    gWorkJob = nullptr;
  }
  if (gMouse) {
    IOFreeData(gMouse, sizeof(MouseCoalescer));
    gMouse = nullptr;
  }
  gMouseReleaseWanted = false;
  gMouseFaulted = false;
  IOLock *mlock = __atomic_exchange_n(&gMouseLock, static_cast<IOLock *>(nullptr), __ATOMIC_ACQ_REL);
  if (mlock) {
    IOLockFree(mlock);
  }
  gQHead = gQTail = gQCount = 0;
  gReplyHead = gReplyTail = 0;
  gReleaseWanted = false;
  gFaulted = false;
  gReleaseAckCount = 0;
  IOLock *lock = __atomic_exchange_n(&gInputLock, static_cast<IOLock *>(nullptr), __ATOMIC_ACQ_REL);
  if (lock) {
    IOLockFree(lock);
  }
}

void wakeMouse()
{
  IOLock *lock = __atomic_load_n(&gMouseLock, __ATOMIC_ACQUIRE);
  if (!lock) return;
  IOLockLock(lock);
  IOLockWakeup(lock, &gMouseWake, false);
  IOLockUnlock(lock);
}

// Ask the mouse thread for an all-buttons-up report and drop waiting motion (release command, disconnect).
void requestMouseRelease()
{
  if (!__atomic_load_n(&gMouseActive, __ATOMIC_ACQUIRE) || !gMouseLock || !gMouse) return;
  IOLockLock(gMouseLock);
  gMouse->clear();
  if (!gMouseFaulted) {
    // The all-up goes out before any later frame, so later lines compare against "no buttons".
    gMouse->sentButtons = 0;
    gMouseReleaseWanted = true;
    IOLockWakeup(gMouseLock, &gMouseWake, false);
  }
  IOLockUnlock(gMouseLock);
}

// The mouse thread: sends the coalesced frames, at most one frame per kMouseMinGapMs. The first report after a quiet
// spell goes out at once (no added latency); during a burst, motion arriving inside the gap is summed into one report.
void mouseWorkerThread(void *arg, wait_result_t)
{
  IOService *owner = static_cast<IOService *>(arg);
  uint64_t gapAbs = 0;
  clock_interval_to_absolutetime_interval(kMouseMinGapMs, kMillisecondScale, &gapAbs);
  uint64_t lastSend = 0;
  bool everSent = false;
  IOLog("Y700UsbInput: virtual mouse HID ready (VID 0x%04x PID 0x%04x, %u-byte desc, id=0x%llx, gap %u ms)\n",
        kUsbMouseVendorId, kUsbMouseProductId, unsigned(sizeof kMouseDescriptor),
        gMouseHid ? (unsigned long long)gMouseHid->getRegistryEntryID() : 0ULL, kMouseMinGapMs);

  while (__atomic_load_n(&gState, __ATOMIC_ACQUIRE) == kInputRunning) {
    MouseFrame frame{};
    bool haveFrame = false;
    bool doRelease = false;
    IOLockLock(gMouseLock);
    for (;;) {
      if (stopRequested()) break;
      if (gMouseReleaseWanted) {
        gMouseReleaseWanted = false;
        doRelease = true;
        break;
      }
      if (gMouseFaulted || gMouse->count == 0U) {
        IOLockSleep(gMouseLock, &gMouseWake, THREAD_UNINT);
        continue;
      }
      uint64_t now = 0;
      clock_get_uptime(&now);
      if (!mouseGapElapsed(now, lastSend, gapAbs, everSent)) {
        (void)IOLockSleepDeadline(gMouseLock, &gMouseWake, AbsoluteTime(lastSend + gapAbs), THREAD_UNINT);
        continue;
      }
      haveFrame = gMouse->pop(frame);
      break;
    }
    IOLockUnlock(gMouseLock);
    if (stopRequested()) break;

    if (doRelease) {
      const bool ok = sendMouseAllUp();
      clock_get_uptime(&lastSend);
      everSent = true;
      IOLockLock(gMouseLock);
      if (ok) {
        ++gMouseReports;
      } else {
        ++gMouseSendErrors;
        gMouseFaulted = true;
        gMouse->clear();
      }
      IOLockUnlock(gMouseLock);
      if (!ok) {
        // A button might stay down in macOS: drop the device so the HID stack releases everything.
        IOLog("Y700UsbInput: FAULT: mouse all-up report failed after 3 attempts; detaching the mouse HID\n");
        __atomic_store_n(&gMouseActive, 0, __ATOMIC_RELEASE);
        teardownMouseHid(owner);
        break;
      }
      continue;
    }

    if (haveFrame) {
      unsigned sent = 0, failed = 0;
      for (unsigned i = 0; i < kMouseMaxReportsPerFrame; ++i) {
        MouseReport r{};
        const bool more = takeMouseReport(frame, r);
        if (sendMouseReport(r)) ++sent; else ++failed;
        if (!more) break;
      }
      clock_get_uptime(&lastSend);
      everSent = true;
      IOLockLock(gMouseLock);
      gMouseReports += sent;
      gMouseSendErrors += failed;
      if (failed) {
        // pop() already took this frame's buttons as sent: a lost button-up would then be deduplicated away (Codex P1).
        // Recover with an all-up (3 tries, detach on failure) before the next frame; later lines re-press what is held.
        gMouse->sentButtons = 0;
        gMouseReleaseWanted = true;
      }
      IOLockUnlock(gMouseLock);
    }
  }

  // Leave no button pressed: one last all-up while the device still exists.
  if (gMouseHid && !gMouseFaulted && sendMouseAllUp()) {
    IOLockLock(gMouseLock);
    ++gMouseReports;
    IOLockUnlock(gMouseLock);
  }
  __atomic_store_n(&gMouseActive, 0, __ATOMIC_RELEASE);
  __atomic_store_n(&gMouseThreadAlive, 0, __ATOMIC_RELEASE);
  thread_terminate(current_thread());
}

void inputWorkerThread(void *arg, wait_result_t)
{
  IOService *owner = static_cast<IOService *>(arg);

  // IOHIDDevice::start() already published the HID service (IOHIDDevice.h:362); transition
  // kInputStarting -> kInputRunning here so inputStop() can never race teardownHid().
  if (!stopRequested() && gKbdHid) {
    int32_t expected = kInputStarting;
    if (__atomic_compare_exchange_n(&gState, &expected, kInputRunning,
                                    false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
      IOLog("Y700UsbInput: virtual keyboard HID ready (VID 0x%04x PID 0x%04x, %u-byte desc, id=0x%llx, debug=%u)\n",
            kUsbKbdVendorId, kUsbKbdProductId, unsigned(sizeof kBootKeyboardDescriptor),
            (unsigned long long)gKbdHid->getRegistryEntryID(), gDebug ? 1U : 0U);
      // The mouse thread runs only inside the kInputRunning window; this thread joins it before any teardown.
      if (gMouseHid && gMouseLock && gMouse) {
        __atomic_store_n(&gMouseThreadAlive, 1, __ATOMIC_RELEASE);
        __atomic_store_n(&gMouseActive, 1, __ATOMIC_RELEASE);
        thread_t mth = nullptr;
        if (kernel_thread_start(mouseWorkerThread, owner, &mth) == KERN_SUCCESS) {
          thread_deallocate(mth);
        } else {
          __atomic_store_n(&gMouseActive, 0, __ATOMIC_RELEASE);
          __atomic_store_n(&gMouseThreadAlive, 0, __ATOMIC_RELEASE);
          IOLog("Y700UsbInput: failed to launch the mouse thread; mouse inactive\n");
        }
      }
    }
  }

  while (__atomic_load_n(&gState, __ATOMIC_ACQUIRE) == kInputRunning) {
    bool doRelease = false;
    uint32_t relSeqs[kQueueSlots] = {};
    uint32_t relGens[kQueueSlots] = {};
    unsigned relCount = 0;
    bool hasJob = false;

    IOLockLock(gInputLock);
    while (!stopRequested() && (gFaulted || (gQCount == 0U && !gReleaseWanted))) {
      IOLockSleep(gInputLock, &gQCount, THREAD_UNINT);
    }
    const bool stopping = stopRequested();
    if (!stopping && !gFaulted) {
      if (gReleaseWanted) {
        gReleaseWanted = false;
        doRelease = true;
        relCount = gReleaseAckCount;
        for (unsigned i = 0; i < relCount; ++i) {
          relSeqs[i] = gReleaseAckSeqs[i];
          relGens[i] = gReleaseAckGens[i];
        }
        gReleaseAckCount = 0;
      } else if (gQCount > 0U && gWorkJob) {
        *gWorkJob = gQueue[gQTail];
        gQTail = (gQTail + 1U) % kQueueSlots;
        --gQCount;
        hasJob = true;
      }
    }
    IOLockUnlock(gInputLock);

    if (stopping) break;

    if (doRelease) {
      const bool relOk = sendAllUpRelease();
      IOLockLock(gInputLock);
      if (relOk) {
        gReportsSent += 1U;  // One physical all-up HID report was transmitted for this batch.
        if (!stopRequested()) {
          for (unsigned i = 0; i < relCount; ++i) {
            if (gConnGen != relGens[i]) continue;
            ++gCommandsDone;
            pushReplyLocked("\n[Y700UsbInput] ok seq=%u reports=1\n", relSeqs[i]);
          }
        }
      } else {
        // Always count the release failure (even when triggered by disconnect with relCount == 0),
        // latch gFaulted under lock BEFORE detaching HID, and refuse further input until rebuild.
        ++gSendErrors;
        enterFaultedLocked();
        if (!stopRequested()) {
          for (unsigned i = 0; i < relCount; ++i) {
            if (gConnGen != relGens[i]) continue;
            pushReplyLocked("\n[Y700UsbInput] err: hid faulted (release failed; rebuild required)\n");
          }
        }
      }
      IOLockUnlock(gInputLock);
      if (!relOk) {
        // Tear down the faulted HID device immediately so macOS drops any held key state.
        teardownHid(owner);
      }
      continue;
    }

    if (hasJob) {
      const uint32_t jobGen = gWorkJob->connGen;
      auto isCanceled = [&]() -> bool {
        IOLockLock(gInputLock);
        const bool c = (gConnGen != jobGen) || gReleaseWanted;
        IOLockUnlock(gInputLock);
        return c;
      };
      auto waitInJob = [&](unsigned ms) -> bool {
        return waitInterruptibleMs(ms, true, jobGen);
      };
      const KeyboardDispatchOutcome out = dispatchKeyboardJobReports(
          gWorkJob->reports, gWorkJob->count, kInterReportMs,
          sendBootReport, [](unsigned ms) { IOSleep(ms); }, waitInJob, stopRequested, isCanceled);

      IOLockLock(gInputLock);
      gReportsSent += out.jobSent + out.releaseSent;
      if (out.faulted) {
        ++gSendErrors;
        enterFaultedLocked();
        if (!stopRequested() && gConnGen == jobGen) {
          pushReplyLocked("\n[Y700UsbInput] err: hid faulted (release failed; rebuild required)\n");
        }
      } else if (!stopRequested() && !out.canceled && gConnGen == jobGen) {
        // Never emit a completion/error reply for a cleanly canceled job or disconnected session.
        if (out.ok) {
          ++gCommandsDone;
          pushReplyLocked("\n[Y700UsbInput] ok seq=%u reports=%u\n", gWorkJob->seq, out.jobSent);
        } else {
          ++gSendErrors;
          pushReplyLocked("\n[Y700UsbInput] err: hid send failed\n");
        }
      }
      IOLockUnlock(gInputLock);

      if (out.faulted) {
        // Recovery all-up release failed after 3 attempts (e.g. after a key-down report already
        // succeeded): detach the faulted HID device immediately so macOS releases any stuck keys.
        IOLog("Y700UsbInput: FAULTED after recovery all-up release failed; detaching HID until rebuild\n");
        teardownHid(owner);
      } else if (out.ok && out.jobSent > 0U) {
        // Enforce kInterReportMs spacing across queued/consecutive normal commands using an
        // interruptible deadline wait so stop or emergency `release` wakes immediately.
        (void)paceAfterKeyboardJob(kInterReportMs, [](unsigned ms) {
          return waitInterruptibleMs(ms, false, 0U);
        });
      }
    }
  }

  // Ensure state is kInputStopping before waiting for all in-flight callers (including inputStop)
  // to exit; once gInFlight == 0, no caller can touch gInputLock or any buffer.
  __atomic_store_n(&gState, kInputStopping, __ATOMIC_RELEASE);
  while (__atomic_load_n(&gInFlight, __ATOMIC_ACQUIRE) > 0) {
    IOSleep(1);
  }
  // Join the mouse thread (it sends its own all-up) before the HID devices and the mouse lock go away.
  while (__atomic_load_n(&gMouseThreadAlive, __ATOMIC_ACQUIRE) != 0) {
    wakeMouse();
    IOSleep(1);
  }

  // Always release all keys (if HID not already torn down on fault) and clean up before idle.
  if (gKbdHid && sendAllUpRelease()) ++gReportsSent;
  teardownAllHid(owner);
  freeResources();
  if (owner) owner->release();
  __atomic_store_n(&gActiveOwner, static_cast<IOService *>(nullptr), __ATOMIC_RELEASE);
  __atomic_store_n(&gState, kInputIdle, __ATOMIC_RELEASE);
  thread_terminate(current_thread());
}

void cleanupFailedStart(IOService *owner)
{
  __atomic_store_n(&gState, kInputStopping, __ATOMIC_RELEASE);
  while (__atomic_load_n(&gInFlight, __ATOMIC_ACQUIRE) > 0) {
    IOSleep(1);
  }
  teardownAllHid(owner);
  freeResources();
  __atomic_store_n(&gActiveOwner, static_cast<IOService *>(nullptr), __ATOMIC_RELEASE);
  __atomic_store_n(&gState, kInputIdle, __ATOMIC_RELEASE);
}

}  // namespace

bool inputStart(IOService *owner, bool debug)
{
  if (!owner) return false;

  int32_t expected = kInputIdle;
  if (!__atomic_compare_exchange_n(&gState, &expected, kInputStarting,
                                   false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
    IOLog("Y700UsbInput: already active; ignoring duplicate start\n");
    return false;
  }

  // Allocate and publish gInputLock BEFORE setting gActiveOwner so a concurrent inputStop()
  // that transitions kInputStarting -> kInputStopping always sees a valid lock while holding gInFlight.
  IOLock *lock = IOLockAlloc();
  if (!lock) {
    IOLog("Y700UsbInput: failed to allocate input lock\n");
    __atomic_store_n(&gState, kInputIdle, __ATOMIC_RELEASE);
    return false;
  }
  __atomic_store_n(&gInputLock, lock, __ATOMIC_RELEASE);
  __atomic_store_n(&gActiveOwner, owner, __ATOMIC_RELEASE);

  gQueue        = static_cast<QueuedJob *>(IOMallocData(sizeof(QueuedJob) * kQueueSlots));
  gReplyBuf     = static_cast<uint8_t *>(IOMallocData(kReplyRingBytes));
  gParseScratch = static_cast<ParsedInputCmd *>(IOMallocData(sizeof(ParsedInputCmd)));
  gWorkJob      = static_cast<QueuedJob *>(IOMallocData(sizeof(QueuedJob)));
  // Mouse resources are optional: without them the keyboard still works and `m` answers "mouse inactive".
  gMouse        = static_cast<MouseCoalescer *>(IOMallocData(sizeof(MouseCoalescer)));
  IOLock *mlock = gMouse ? IOLockAlloc() : nullptr;
  __atomic_store_n(&gMouseLock, mlock, __ATOMIC_RELEASE);
  if (gMouse) *gMouse = MouseCoalescer{};
  gMouseReleaseWanted = false;
  gMouseFaulted = false;
  gMouseLines = gMouseParseErrors = gMouseSendErrors = gMouseHandleErrLogs = 0;
  gMouseReports = 0;

  if (!gQueue || !gReplyBuf || !gParseScratch || !gWorkJob || stopRequested()) {
    IOLog("Y700UsbInput: failed to allocate HID input buffers\n");
    cleanupFailedStart(owner);
    return false;
  }
  gQHead = gQTail = gQCount = 0;
  gReplyHead = gReplyTail = 0;
  gReleaseWanted = false;
  gFaulted = false;
  gDebug = debug;
  gHandleErrLogs = 0;
  gReleaseAckCount = 0;
  gConnGen = 0;
  gNextSeq = gCommandsDone = gParseErrors = gSendErrors = 0;
  gReportsSent = 0;

  Y700UsbKeyboardHID *hid = OSTypeAlloc(Y700UsbKeyboardHID);
  if (!hid || !hid->init(nullptr)) {
    OSSafeReleaseNULL(hid);
    IOLog("Y700UsbInput: Y700UsbKeyboardHID init failed\n");
    cleanupFailedStart(owner);
    return false;
  }
  // Built-in ANSI keyboard properties; intentionally leave CountryCode unset (0) so macOS
  // looks up "20565-6900-0" in /Library/Preferences/com.apple.keyboardtype.plist (40 = ANSI,
  // matching tools/desktop/seed_settings.py and Ref A PianoUsbHID) and skips Keyboard Setup Assistant.
  hid->setProperty(kIOHIDBuiltInKey, true);
  hid->setProperty(kIOHIDStandardTypeKey, uint64_t(kIOHIDStandardTypeANSI), 32U);
  hid->setProperty(kIOHIDKeyboardLayoutValueKey, uint64_t(kIOHIDKeyboardPhysicalLayoutType101), 32U);
  if (!hid->attach(owner)) {
    OSSafeReleaseNULL(hid);
    IOLog("Y700UsbInput: Y700UsbKeyboardHID attach failed\n");
    cleanupFailedStart(owner);
    return false;
  }
  if (!hid->start(owner)) {
    hid->detach(owner);
    OSSafeReleaseNULL(hid);
    IOLog("Y700UsbInput: Y700UsbKeyboardHID start failed\n");
    cleanupFailedStart(owner);
    return false;
  }
  gKbdHid = hid;

  if (gMouse && gMouseLock) {
    Y700UsbMouseHID *mouse = OSTypeAlloc(Y700UsbMouseHID);
    if (mouse && mouse->init(nullptr) && mouse->attach(owner)) {
      if (mouse->start(owner)) {
        gMouseHid = mouse;
      } else {
        mouse->detach(owner);
        OSSafeReleaseNULL(mouse);
      }
    } else {
      OSSafeReleaseNULL(mouse);
    }
    if (!gMouseHid) IOLog("Y700UsbInput: Y700UsbMouseHID start failed; keyboard only\n");
  } else {
    IOLog("Y700UsbInput: no memory for the mouse; keyboard only\n");
  }

  if (OSDictionary *matching = IOService::serviceMatching("IOHIDEventService")) {
    gEventNotifier = IOService::addMatchingNotification(
        gIOFirstPublishNotification, matching, hidEventServicePublished, nullptr, nullptr);
    matching->release();
  }

  if (stopRequested()) {
    cleanupFailedStart(owner);
    return false;
  }

  owner->retain();
  thread_t th = nullptr;
  if (kernel_thread_start(inputWorkerThread, owner, &th) != KERN_SUCCESS) {
    IOLog("Y700UsbInput: failed to launch HID input worker thread\n");
    owner->release();
    cleanupFailedStart(owner);
    return false;
  }
  thread_deallocate(th);
  return true;
}

void inputStop(IOService *owner)
{
  if (!owner || __atomic_load_n(&gActiveOwner, __ATOMIC_ACQUIRE) != owner) return;

  // Hold gInFlight BEFORE transitioning gState to kInputStopping so freeResources() in
  // inputWorkerThread / cleanupFailedStart() cannot free gInputLock while we wake it.
  __atomic_add_fetch(&gInFlight, 1, __ATOMIC_ACQ_REL);
  int32_t st = __atomic_load_n(&gState, __ATOMIC_ACQUIRE);
  bool transitioned = false;
  while (st == kInputStarting || st == kInputRunning) {
    if (__atomic_compare_exchange_n(&gState, &st, kInputStopping,
                                    true, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
      transitioned = true;
      break;
    }
  }
  if (transitioned) {
    IOLock *lock = __atomic_load_n(&gInputLock, __ATOMIC_ACQUIRE);
    if (lock) {
      IOLockLock(lock);
      IOLockWakeup(lock, &gQCount, false);
      IOLockUnlock(lock);
    }
    wakeMouse();
  }
  __atomic_sub_fetch(&gInFlight, 1, __ATOMIC_ACQ_REL);

  uint64_t waitedMs = 0;
  while (__atomic_load_n(&gActiveOwner, __ATOMIC_ACQUIRE) == owner) {
    IOSleep(5);
    waitedMs += 5;
    if ((waitedMs % 1000ULL) == 0ULL) {
      IOLog("Y700UsbInput: stop waiting for input worker (%llu ms)\n",
            (unsigned long long)waitedMs);
    }
  }
}

bool inputActive()
{
  return __atomic_load_n(&gState, __ATOMIC_ACQUIRE) == kInputRunning;
}

bool inputHandleLine(const char *line, size_t len, bool hasBadByte,
                     char *immediateReply, size_t immediateReplyCap)
{
  if (immediateReply && immediateReplyCap) immediateReply[0] = 0;
  if (panic_active()) return false;
  InFlightGuard guard;
  if (!guard.entered || !gParseScratch) return false;

  // Quick check whether the verb belongs to USB input before taking lock or reporting bad-byte errors.
  if (!isReservedInputVerb(line, len)) return false;

  if (isMouseVerb(line, len)) {
    // K5g: `m dx dy buttons [wheel [hwheel]]`. Silent on success; errors are rate limited (first 8, then every 256th).
    const char *err = nullptr;
    MouseCmd mc{};
    const MouseParse res = hasBadByte ? MouseParse::Error : parseMouseCommand(line, len, mc, &err);
    if (hasBadByte) err = "invalid character (printable ASCII 0x20..0x7e only)";
    const bool active = __atomic_load_n(&gMouseActive, __ATOMIC_ACQUIRE) != 0 && gMouseLock && gMouse;
    if (!active) err = "mouse inactive";
    uint32_t nerr = 0;
    if (active) {
      IOLockLock(gMouseLock);
      if (res == MouseParse::Ok && !err && gMouseFaulted) err = "mouse faulted (rebuild required)";
      if (res == MouseParse::Ok && !err) {
        gMouse->push(mc);
        ++gMouseLines;
        IOLockWakeup(gMouseLock, &gMouseWake, false);
      } else {
        nerr = ++gMouseParseErrors;
      }
      IOLockUnlock(gMouseLock);
    } else {
      static uint32_t sInactive = 0;
      nerr = ++sInactive;
    }
    if (err && immediateReply && immediateReplyCap && (nerr <= 8U || (nerr % 256U) == 0U)) {
      snprintf(immediateReply, immediateReplyCap, "\n[Y700UsbInput] err: %s\n", err);
    }
    return true;
  }

  // `release` lets go of the mouse buttons as well as the keys (before any keyboard fault check).
  {
    size_t a = 0, b = len;
    while (a < b && line[a] == ' ') ++a;
    while (b > a && line[b - 1] == ' ') --b;
    if (!hasBadByte && b - a == 7U && detail::tokenEqLower(line + a, 7U, "release")) requestMouseRelease();
  }

  IOLockLock(gInputLock);
  if (stopRequested() || !gParseScratch || !gQueue) {
    IOLockUnlock(gInputLock);
    if (immediateReply && immediateReplyCap) {
      snprintf(immediateReply, immediateReplyCap, "\n[Y700UsbInput] err: input inactive\n");
    }
    return true;
  }

  if (hasBadByte) {
    ++gParseErrors;
    IOLockUnlock(gInputLock);
    if (immediateReply && immediateReplyCap) {
      snprintf(immediateReply, immediateReplyCap,
               "\n[Y700UsbInput] err: invalid character (printable ASCII 0x20..0x7e only)\n");
    }
    return true;
  }

  ParsedInputCmd &parsed = *gParseScratch;
  parseInputCommand(line, len, parsed);

  if (parsed.kind == InputCmdKind::Error) {
    ++gParseErrors;
    const char *msg = parsed.error ? parsed.error : "parse error";
    IOLockUnlock(gInputLock);
    if (immediateReply && immediateReplyCap) {
      snprintf(immediateReply, immediateReplyCap, "\n[Y700UsbInput] err: %s\n", msg);
    }
    return true;
  }

  if (parsed.kind == InputCmdKind::Status) {
    const unsigned queued = gQCount;
    const uint32_t seq  = gNextSeq;
    const uint32_t done = gCommandsDone;
    const uint64_t reps = gReportsSent;
    const uint32_t perr = gParseErrors;
    const uint32_t serr = gSendErrors;
    const unsigned faulted = gFaulted ? 1U : 0U;
    const unsigned ready = gFaulted ? 0U : 1U;
    IOLockUnlock(gInputLock);
    unsigned mready = 0, mqueued = 0;
    uint32_t mlines = 0, mmerged = 0, merr = 0, mserr = 0;
    uint64_t mreps = 0;
    if (__atomic_load_n(&gMouseActive, __ATOMIC_ACQUIRE) && gMouseLock && gMouse) {
      IOLockLock(gMouseLock);
      mready = gMouseFaulted ? 0U : 1U;
      mqueued = gMouse->count;
      mlines = gMouseLines;
      mmerged = gMouse->merged + gMouse->overflowed;
      mreps = gMouseReports;
      merr = gMouseParseErrors;
      mserr = gMouseSendErrors;
      IOLockUnlock(gMouseLock);
    }
    if (immediateReply && immediateReplyCap) {
      snprintf(immediateReply, immediateReplyCap,
               "\n[Y700UsbInput] status ready=%u seq=%u queued=%u commands=%u reports=%llu errors=%u send_errors=%u faulted=%u"
               " mouse=%u mlines=%u mmerged=%u mqueued=%u mreports=%llu merrors=%u msend_errors=%u\n",
               ready, seq, queued, done, (unsigned long long)reps, perr, serr, faulted,
               mready, mlines, mmerged, mqueued, (unsigned long long)mreps, merr, mserr);
    }
    return true;
  }

  if (gFaulted) {
    IOLockUnlock(gInputLock);
    if (immediateReply && immediateReplyCap) {
      snprintf(immediateReply, immediateReplyCap,
               "\n[Y700UsbInput] err: hid faulted (rebuild required)\n");
    }
    return true;
  }

  if (parsed.kind == InputCmdKind::Release) {
    // Emergency all-keys-up release ALWAYS flushes queued jobs and interrupts any active typing job.
    gQHead = gQTail = gQCount = 0;
    gReleaseWanted = true;
    if (gReleaseAckCount >= kQueueSlots) {
      // Never overwrite an already-accepted release ack sequence; wake worker and report overflow.
      ++gParseErrors;
      IOLockWakeup(gInputLock, &gQCount, false);
      IOLockUnlock(gInputLock);
      if (immediateReply && immediateReplyCap) {
        snprintf(immediateReply, immediateReplyCap, "\n[Y700UsbInput] err: release queue busy\n");
      }
      return true;
    }
    const uint32_t seq = ++gNextSeq;
    gReleaseAckSeqs[gReleaseAckCount] = seq;
    gReleaseAckGens[gReleaseAckCount] = gConnGen;
    ++gReleaseAckCount;
    IOLockWakeup(gInputLock, &gQCount, false);
    IOLockUnlock(gInputLock);
    return true;
  }

  if (gQCount >= kQueueSlots) {
    ++gParseErrors;
    IOLockUnlock(gInputLock);
    if (immediateReply && immediateReplyCap) {
      snprintf(immediateReply, immediateReplyCap, "\n[Y700UsbInput] err: queue busy\n");
    }
    return true;
  }

  QueuedJob &slot = gQueue[gQHead];
  slot.seq     = ++gNextSeq;
  slot.connGen = gConnGen;
  slot.count   = parsed.count;
  for (unsigned i = 0; i < parsed.count; ++i) {
    slot.reports[i] = parsed.reports[i];
  }
  gQHead = (gQHead + 1U) % kQueueSlots;
  ++gQCount;
  IOLockWakeup(gInputLock, &gQCount, false);
  IOLockUnlock(gInputLock);
  return true;
}

void inputOnDisconnect()
{
  if (panic_active()) return;
  InFlightGuard guard;
  if (!guard.entered) return;
  IOLockLock(gInputLock);
  ++gConnGen;
  gReleaseAckCount = 0;
  gQHead = gQTail = gQCount = 0;
  gReplyHead = gReplyTail = 0;
  if (!gFaulted) {
    gReleaseWanted = true;
    IOLockWakeup(gInputLock, &gQCount, false);
  }
  IOLockUnlock(gInputLock);
  requestMouseRelease();
}

uint32_t inputDrainReply(uint8_t *dst, uint32_t cap)
{
  if (!dst || !cap || panic_active()) return 0;
  InFlightGuard guard;
  if (!guard.entered || !gReplyBuf) return 0;
  IOLockLock(gInputLock);
  const uint32_t used = gReplyHead - gReplyTail;
  const uint32_t take = used < cap ? used : cap;
  for (uint32_t i = 0; i < take; ++i) {
    dst[i] = gReplyBuf[(gReplyTail + i) % kReplyRingBytes];
  }
  gReplyTail += take;
  IOLockUnlock(gInputLock);
  return take;
}

}  // namespace y700usb
