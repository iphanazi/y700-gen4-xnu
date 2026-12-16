// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task U4, H2): the controller hand-off between Y700Usb (device mode, the live console) and Y700UsbHostH2 (the host session of
// docs/usb-host-plan.md section 5 H2). Default off: only with y700-usb-handoff=1 does Y700Usb answer the platform function below;
// without it the controller is Y700Usb's for the whole boot, as before. Shared by both kexts (Y700UsbHostH2 includes it from
// drivers/Y700Usb); no link dependency: Y700UsbHostH2 finds the registered Y700Usb service by class and calls
//     callPlatformFunction("y700-usb-handoff", false, (void *)ask, (uint32_t *)state, (void *)timeoutMs, nullptr)
// ask: release (Y700Usb takes gUsbBusy for the whole session, so its panic drain is out; stops the device controller and waits for the
// halt; drops the console session; parks its worker), reclaim (Y700Usb re-reads the core's power domain and clocks and GCTL, and only
// with them on and the device role back (PRTCAPDIR and CURMOD) runs its whole bring-up again, then replays the log from where the release
// left it), cancel (withdraws a release not yet taken) or state (reads only).
// It returns kIOReturnSuccess with *state once the worker has done it (or the state as it is after timeoutMs, at most 5 s),
// kIOReturnUnsupported when the switch is off. The caller returns the core to device mode before it asks for the reclaim.
// Ported from yzddmr6/onepluspad-2pro-macos@403128f:drivers/soc/usb/host/PianoDwc3/UsbHandoff.h (names, states, decisions); the
// sleep handling is left out (Y700Usb has no system sleep path); the one-word state and ask, the latch and the cancel are ours. Portable: host-tested by
// drivers/Y700UsbHostH2/tests/h2_test.cpp.
#ifndef Y700_USB_HANDOFF_H
#define Y700_USB_HANDOFF_H
#include <stdint.h>

namespace y700usb {

constexpr const char *kHandoffFunction = "y700-usb-handoff";
// How far before the first unsent byte the console resumes after a reclaim, on top of the queued TX bytes (Y700Usb.cpp handoffRelease).
constexpr uint64_t kReplaySlack = 4096;
enum HandoffAsk : uint32_t {
  kAskState = 0,     // read only
  kAskRelease = 1,
  kAskReclaim = 2,   // accepted in every state after the release was taken; while "releasing" it is latched
  kAskCancel = 3,    // withdraws a release the worker has not taken: "device" back means it never will
};
enum HandoffState : uint32_t {
  kHoOff = 0,         // y700-usb-handoff not 1: never released
  kHoStarting = 1,    // before (or during) Y700Usb's bring-up: ask again later
  kHoDevice = 2,      // the device controller runs: Y700Usb's
  kHoReleased = 3,    // stopped, parked, gUsbBusy held: the core is free for the host session
  kHoFailed = 4,      // a reclaim did not bring the device back: parked, gUsbBusy held
  kHoUnsafe = 5,      // the device halt was not confirmed: never lent; only a reclaim is accepted
  kHoReclaiming = 6,  // a reclaim was accepted; the worker runs it
  kHoNoAnswer = 8,    // never a state of the word: the ask did not reach Y700Usb (the borrower's side only)
  kHoReleasing = 7,   // the worker took a release: released or unsafe next
};
inline const char *handoffStateName(uint32_t s)
{
  switch (s) {
    case kHoOff: return "off (y700-usb-handoff is not 1)";
    case kHoStarting: return "starting";
    case kHoDevice: return "device (Y700Usb runs the controller)";
    case kHoReleased: return "released";
    case kHoFailed: return "failed (Y700Usb parked)";
    case kHoUnsafe: return "unsafe (device halt unconfirmed)";
    case kHoReclaiming: return "reclaiming";
    case kHoReleasing: return "releasing";
    case kHoNoAnswer: return "no answer from Y700Usb";
    default: return "?";
  }
}

// The state and the pending ask in one 32-bit word (state | ask << 8), changed only by compare-and-swap (Codex round 2 P0-1, P0-2): an ask is
// withdrawn or taken by the worker, never both; a reclaim asked for while the worker still releases stays latched in the word, and the
// worker's end of the release turns it into "reclaiming" in the same step.
constexpr uint32_t handoffWord(uint32_t state, uint32_t ask) { return state | ask << 8; }
constexpr uint32_t handoffStateOf(uint32_t word) { return word & 0xffu; }
constexpr uint32_t handoffAskOf(uint32_t word) { return word >> 8; }
// The word after an ask (the same word: nothing to do, or not possible in this state).
inline uint32_t handoffPosted(uint32_t word, uint32_t ask)
{
  const uint32_t state = handoffStateOf(word);
  switch (ask) {
    case kAskRelease: return state == kHoDevice ? handoffWord(state, kAskRelease) : word;
    case kAskCancel: return state == kHoDevice ? handoffWord(state, kAskState) : word;   // releasing or later: too late, the state says so
    case kAskReclaim:
      if (state == kHoDevice) return handoffWord(state, kAskState);          // not taken yet: withdrawn, the device never stopped
      if (state == kHoReleasing) return handoffWord(state, kAskReclaim);     // latched until the release ends
      if (state == kHoReleased || state == kHoFailed || state == kHoUnsafe) return handoffWord(kHoReclaiming, kAskReclaim);
      return word;
    default: return word;
  }
}
struct HandoffCell {
  uint32_t word = kHoOff;
  uint32_t load() const { return __atomic_load_n(&word, __ATOMIC_ACQUIRE); }
  uint32_t state() const { return handoffStateOf(load()); }
  bool swap(uint32_t &from, uint32_t to) { return __atomic_compare_exchange_n(&word, &from, to, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE); }
  // The asker: the word as the ask left it.
  uint32_t post(uint32_t ask)
  {
    uint32_t w = load();
    for (;;) {
      const uint32_t to = handoffPosted(w, ask);
      if (to == w || swap(w, to)) return to;
    }
  }
  // The worker: takes a pending release; true: the state is "releasing" and no cancel can succeed any more.
  bool takeRelease()
  {
    uint32_t w = handoffWord(kHoDevice, kAskRelease);
    return swap(w, handoffWord(kHoReleasing, kAskState));
  }
  // The worker, the release done: released or unsafe, or straight to "reclaiming" (the ask kept) when a reclaim was latched meanwhile.
  uint32_t finishRelease(bool halted)
  {
    uint32_t w = load();
    for (;;) {
      const uint32_t to = handoffAskOf(w) == kAskReclaim ? handoffWord(kHoReclaiming, kAskReclaim) : handoffWord(halted ? kHoReleased : kHoUnsafe, kAskState);
      if (swap(w, to)) return handoffStateOf(to);
    }
  }
  bool takeReclaim()
  {
    uint32_t w = handoffWord(kHoReclaiming, kAskReclaim);
    return swap(w, handoffWord(kHoReclaiming, kAskState));
  }
  // The worker only, in states where no ask is accepted (starting, reclaiming) or when it stops for good.
  void set(uint32_t state) { __atomic_store_n(&word, handoffWord(state, kAskState), __ATOMIC_RELEASE); }
};
// The state the caller waits for after an ask: release -> released, unsafe (or off); reclaim -> device, failed (or off).
inline bool handoffSettled(uint32_t ask, uint32_t state)
{
  if (ask == kAskRelease) return state == kHoReleased || state == kHoUnsafe || state == kHoOff;
  if (ask == kAskReclaim) return state == kHoDevice || state == kHoFailed || state == kHoOff;
  return true;
}
// Whether the caller has something to wait for, given the word its ask left.
inline bool handoffPending(uint32_t ask, uint32_t word)
{
  if (ask == kAskRelease) return handoffStateOf(word) == kHoReleasing || handoffAskOf(word) == kAskRelease;
  if (ask == kAskReclaim) return handoffStateOf(word) == kHoReclaiming || handoffAskOf(word) == kAskReclaim;
  return false;
}
// The borrower's side (Y700UsbHostH2): a release; not settled in waitMs: withdrawn in one step, or, when the worker already took it, a reclaim
// latched at once. ask(ask, waitMs) returns the state.
struct HandoffBorrow {
  uint32_t state = kHoOff;        // the last state read
  bool released = false;          // the controller is the caller's
  bool unsafe = false;            // the device halt was not confirmed
  bool reclaimAsked = false;      // not released in time, or unsafe: given back (state: how that went; "releasing": latched, the worker ends it)
};
// A reclaim, asked again when it did not reach Y700Usb (Codex round 5 P1-1): it also withdraws a release not yet taken.
template <class Ask> uint32_t handoffReclaim(Ask ask, uint32_t waitMs)
{
  uint32_t state = kHoNoAnswer;
  for (unsigned i = 0; i < 5 && state == kHoNoAnswer; ++i) state = ask(kAskReclaim, waitMs);
  return state;
}
template <class Ask> HandoffBorrow handoffBorrow(Ask ask, uint32_t waitMs)
{
  HandoffBorrow b;
  b.state = ask(kAskRelease, waitMs);
  if (!handoffSettled(kAskRelease, b.state) && b.state != kHoNoAnswer) b.state = ask(kAskCancel, 0);
  b.released = b.state == kHoReleased;
  b.unsafe = b.state == kHoUnsafe;
  if (b.unsafe || b.state == kHoReleasing || b.state == kHoNoAnswer) {   // no answer: whatever became of the release, it is undone
    b.reclaimAsked = true;
    b.state = handoffReclaim(ask, waitMs);
  }
  return b;
}
// Codex round 3 P0-3: in a boot that may lend the controller Y700Usb keeps to what the firmware set up: no clock, RCG or PHY bring-up
// (cold), no SMMU programming, no port select (TLMM GPIO 29), no PMIC query or write (SPMI). These arguments are forced off, whatever was
// asked for, before the worker starts. a: Y700Usb's Args. True when something was changed.
template <class A> bool handoffRestrict(A &a)
{
  const bool same = a.cold == 0 && a.smmu == 0 && a.port == -1 && a.pmicProbe == 0 && a.pmicReset == 0;
  a.cold = a.smmu = a.pmicProbe = a.pmicReset = 0;
  a.port = -1;
  return !same;
}
// The core is the device side's: GCTL.PRTCAPDIR device and GSTS.CURMOD device (Codex round 2 P1-7: the role asked for is not the role reached).
constexpr bool handoffDeviceMode(uint32_t gctl, uint32_t gsts) { return ((gctl >> 12) & 3u) == 2u && (gsts & 3u) == 0u; }
// The DWC3's registers the shared steps here use.
constexpr uint32_t kHoGctl = 0xc110, kHoGsts = 0xc118, kHoGevntSiz = 0xc408, kHoDctl = 0xc704, kHoDsts = 0xc70c;
// Codex round 9 P0-1: what the bring-up's snapshot may call the device role. In a hand-off boot PRTCAPDIR and CURMOD together, in the snapshot's own
// loads; without the hand-off as before (PRTCAPDIR only). False: no device register is read for the snapshot and it is not brought up.
constexpr bool handoffSnapshotDevice(bool handoff, uint32_t gctl, uint32_t gsts)
{
  return handoff ? handoffDeviceMode(gctl, gsts) : ((gctl >> 12) & 3u) == 2u;
}
// Codex round 9 P0-2: the bring-up's role step. In a hand-off boot (the first bring-up and every reclaim) a look only: device mode, or false; recover
// (the GCC block reset, the xHCI halt, the GCTL store) runs only without the hand-off. h: rd(off).
template <class Hal, class Recover> bool handoffEnsureRole(Hal &h, bool handoff, Recover recover)
{
  if (!handoff) return recover();
  const uint32_t gctl = h.rd(kHoGctl);
  return handoffDeviceMode(gctl, h.rd(kHoGsts));
}
// Codex round 4 P0-1: the release's stores are DCTL (RUN_STOP and the link state request off) and GEVNTSIZ (the event interrupt masked), the two
// on the approved list: no GEVNTCOUNT, which the gadget's own halt() writes. Databook: the halt may wait for events to be acknowledged; the
// caller polls them away first, and a core that still does not halt is not lent ("unsafe"). Outside device mode: nothing stored, no device register read.
// h: rd(off), wr(off, v), udelay(us) on the DWC3's registers.
// Round 6 P0-1: what it answers is all the caller may print: DCTL and DSTS are read here, after the role was confirmed, or not at all.
struct HandoffHalt {
  bool device = false, halted = false;   // device: device mode confirmed (else no device register was touched)
  uint32_t gctl = 0, gsts = 0, dctl = 0, dsts = 0;
};
template <class Hal> HandoffHalt handoffHalt(Hal &h, uint32_t eventBytes, unsigned waitMs)
{
  HandoffHalt r;
  r.gctl = h.rd(kHoGctl);
  r.gsts = h.rd(kHoGsts);
  r.device = handoffDeviceMode(r.gctl, r.gsts);
  if (!r.device) return r;   // round 5 P0-2: the role reached as well
  // Round 7 P0-1: an all-ones read is no register: no store is built from it, and it confirms nothing.
  r.dctl = h.rd(kHoDctl);
  if (r.dctl == 0xffffffffu) return r;
  h.wr(kHoGevntSiz, 1u << 31 | eventBytes);
  h.wr(kHoDctl, r.dctl & ~(1u << 31 | 0xfu << 5));
  for (unsigned i = 0;; ++i) {
    r.dsts = h.rd(kHoDsts);
    r.halted = r.dsts != 0xffffffffu && (r.dsts & 1u << 22) != 0;
    if (r.halted || i >= waitMs * 10) break;
    h.udelay(100);
  }
  r.dctl = h.rd(kHoDctl);
  r.halted = r.halted && r.dctl != 0xffffffffu && !(r.dctl >> 31);   // RUN_STOP reads clear too
  return r;
}
// Where the console resumes after a reclaim: the cursor at the release, less the bytes already taken from the kernel ring that the
// host never got (the TX ring is dropped at the release). Never below 0.
inline uint64_t handoffReplayFrom(uint64_t cursor, uint64_t unsent) { return unsent < cursor ? cursor - unsent : 0; }

}  // namespace y700usb
#endif
