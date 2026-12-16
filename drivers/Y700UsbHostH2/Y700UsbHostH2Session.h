// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task U4, H2): the host session from the released controller to the reclaim, one code for the kext (Y700UsbHostH2.cpp: KernelHal,
// KernelEnv) and for tests/h2_test.cpp (the register model with faults at chosen times): Codex round 2 P2-10. Portable. The steps are
// docs/status/u4.md's "session order"; every decision of the watch and of the cleanup is here, the kext only prints.
//   Hal    Y700UsbHostXhci.h's, plus setBases(H2Bases), xhciStores (how many stores went into the xHCI's 32 KiB) and refusals() (how many
//          the write list refused); wrapped in ClockLatch
//   Env    uint64_t nowMs(); bool dmaAlloc(uint32_t bytes) (then h.dmaBus()); const char *reclaim() ("device" when Y700Usb runs again);
//          and the log: text, switched, caps, reset, init, run, noop, port, stopped, back, pinned
#ifndef Y700_USB_HOST_H2_SESSION_H
#define Y700_USB_HOST_H2_SESSION_H
#include "Y700UsbHostH2Policy.h"

namespace y700usbhost {

// Codex round 2 P0-3: the first time the USB30 power domain or a clock reads off ends every access to the core, the glue and the xHCI for
// the rest of the boot, also when a later look would read them on: loads answer all ones, stores are dropped (both counted). The clocks are
// looked at again after every wait, so whatever follows one is either checked or not made. GCC itself is always on: still read.
// Codex round 6 P0-2: a store the write list refused ends them in the same way: what follows it would rest on a store that was not made.
// Round 7: and so does a core register that reads all ones (none of those H2 loads can): no store may be built from such a read.
template <class Inner> struct ClockLatch : Inner {
  bool clocksLost = false, storeRefused = false, deadRead = false;
  unsigned blocked = 0;
  bool glueClocked()   // false also after a refused store: every step then fails as with the clocks off
  {
    if (storeRefused || deadRead) return false;
    if (!clocksLost && !Inner::glueClocked()) clocksLost = true;
    return !clocksLost;
  }
  uint32_t rd(uint64_t pa)
  {
    if (clocksLost || storeRefused || deadRead) {
      ++blocked;
      return 0xffffffffu;
    }
    const uint32_t v = Inner::rd(pa);
    if (v == 0xffffffffu) deadRead = true;
    return v;
  }
  void wr(uint64_t pa, uint32_t v)
  {
    if (clocksLost || storeRefused || deadRead) {
      ++blocked;
      return;
    }
    const unsigned before = Inner::refusals();
    Inner::wr(pa, v);
    if (Inner::refusals() != before) storeRefused = true;
  }
  void delayUs(uint32_t us)
  {
    Inner::delayUs(us);
    (void)glueClocked();
  }
  void sleepMs(uint32_t ms)
  {
    Inner::sleepMs(ms);
    (void)glueClocked();
  }
};

constexpr uint32_t kDmaBytes = 0x10000;   // the rings and up to 12 scratchpad pages (this xHCI asks for 2)
constexpr uint32_t kWatchMs = 500;

struct Outcome {
  const char *release = "-", *sw = "-", *noop = "-", *watch = "-", *stop = "-", *back = "-", *reclaim = "-";
  unsigned ports = 0, usb2Port = 0, changes = 0;
  uint32_t seen = 0;   // bit n: port n read connected at some point
  bool pinned = false;
};

// Codex round 2 P0-5: an xHCI with port power control is not this tablet's (H1: PPC 0): H2 would have to switch ports on. Not run.
inline const char *capsRefused(const XhciCaps &x)
{
  if (!x.sane) return "the capability words are not an xHCI's";
  if (!h2LayoutApproved(x)) return "CAPLENGTH, RTSOFF, DBOFF, the port count or AC64 is not the one the approved write list was made for";
  if (x.ppc) return "HCCPARAMS1.PPC is set: the ports would need PORTSC.PP, which H2 never writes";
  return nullptr;
}

// Why the watch must end, nullptr while the controller runs and is ready (Codex round 2 P1-6). The clocks come first: nothing of the core is
// loaded once they read off.
template <class Hal> const char *watchFault(Hal &h, const Xhci &x, uint32_t *usbsts)
{
  *usbsts = 0xffffffffu;
  if (!h.glueClocked()) return h.storeRefused ? "store-refused" : h.deadRead ? "all-ones" : "clocks-off";
  const uint32_t s = *usbsts = h.rd(xhciAt(x).op + kOpUsbSts);
  if (s == 0xffffffffu) return "all-ones";
  if (s & kUsbStsHce) return "HCE";
  if (s & kUsbStsHse) return "HSE";
  if (s & kUsbStsCnr) return "not-ready";
  if (s & kUsbStsHalted) return "halted";
  return nullptr;
}

// From the capability words to the end of the watch. False: stopped at a step (logged); endSession stops the controller if it was written.
template <class Hal, class Env> bool xhciSession(Hal &h, Env &e, Outcome &o, XhciCaps &x, uint64_t backAt)
{
  x = readCaps(h);
  walkProtocols(h, x);
  const RingLayout l = ringLayout(x, 8);
  e.caps(x, l);
  o.ports = x.maxPorts;
  for (unsigned i = 1; i <= x.maxPorts && i <= 16; ++i)
    if (portMajor(x, i) == 2 && !o.usb2Port) o.usb2Port = i;
  if (const char *why = capsRefused(x)) {
    e.text("STOP at the capabilities (no xHCI store): ", why);
    return false;
  }
  if (l.error || l.bytes > kDmaBytes) {
    e.text("STOP at the layout: ", l.error ? l.error : "the rings do not fit the DMA region");
    return false;
  }
  if (!e.dmaAlloc(kDmaBytes)) {
    e.text("STOP: ", "no 64 KiB aligned contiguous DMA region");
    return false;
  }
  if (!h.glueClocked()) return false;
  h.setBases(h2Bases(x));   // the write list lets xHCI stores through from here
  Rings rings;
  rings.l = l;
  rings.bus = h.dmaBus();
  const ResetResult rs = xhciReset(h, x);
  e.reset(rs);
  if (!rs.ok) return false;
  const InitResult in = xhciInit(h, x, rings);
  e.init(in);
  if (!in.ok) return false;
  const RunResult run = xhciRun(h, x);
  e.run(run);
  if (!run.ok) return false;
  const NoopResult n = noop(h, x, rings);
  e.noop(n);
  o.noop = n.ok ? "PASS" : "FAIL";
  if (!n.ok) return false;
  // The ports now, then every kWatchMs until the back time, a line per change. Each look: the clocks, USBSTS, then the events and the ports;
  // the last look is after the back time, so "ok" always rests on a controller read running and ready at the end.
  const unsigned count = x.maxPorts < 16 ? x.maxPorts : 16;
  uint32_t last[16] = {}, evPorts = 0, usbsts = 0;
  const uint64_t start = e.nowMs();
  o.watch = "running";
  for (bool first = true;; first = false) {
    const bool final = !first && e.nowMs() >= backAt;
    if (const char *fault = watchFault(h, x, &usbsts)) {
      o.watch = fault;
      e.watched(fault, usbsts, o);
      return false;
    }
    drainEvents(h, x, rings, &evPorts);
    for (unsigned i = 1; i <= count; ++i) {
      const uint32_t v = h.rd(portscAt(x, i));
      if (v == 0xffffffffu) continue;   // the next look says why
      // Port 1: a latched change counts even if the state came back, and is acknowledged. Port 2 is not written: its change bits stay, so they
      // are part of what is compared.
      const uint32_t seen = i == kH2AckPort ? v & ~kPortChangeBits : v;
      const bool changed = seen != last[i - 1] || (i == kH2AckPort && (v & kPortChangeBits));
      if (first || changed) e.port(x, i, v, first, e.nowMs() - start);
      if (!first && changed) ++o.changes;
      if (v & kPortCcs) o.seen |= 1u << i;
      last[i - 1] = seen;
      if (i == kH2AckPort) portAck(h, x, i, v);
    }
    if (first) e.text("port watch until the way back: ", "plug the powered dock into the long-edge port now");
    if (final) break;
    h.sleepMs(kWatchMs);
  }
  if (const char *fault = watchFault(h, x, &usbsts)) {
    o.watch = fault;
    e.watched(fault, usbsts, o);
    return false;
  }
  o.watch = "ok";
  e.watched("ok", usbsts, o);
  return true;
}

// The way back: the controller halted and reset first (it forgets the rings), then the core to device mode, then Y700Usb. Pinned (nothing
// more touched, the DMA region kept, no reclaim, until the reboot): the clocks read off at any time of the session, a refused store, an all-ones read, a
// device soft reset that does not end, the device role lost again on the way back, or an xHCI this session
// stored into that does not confirm its stop. An xHCI never stored into is left as it is.
template <class Hal, class Env> void endSession(Hal &h, Env &e, Outcome &o, const SwitchResult &sw, const XhciCaps &x)
{
  auto clocksGone = [&]() {
    if (!sw.clocksOff && h.glueClocked()) return false;
    o.pinned = true;
    e.pinned(h.storeRefused ? "the write list refused a store (not made)" : h.deadRead ? "a register of the core read all ones" : "the core's power domain or clocks read off during the session");
    return true;
  };
  if (clocksGone()) return;
  if (sw.resetStuck) {
    o.pinned = true;
    e.pinned("the device soft reset (DCTL.CSFTRST) did not end: the core is left as it is");
    return;
  }
  if (h.xhciStores) {
    const StopResult st = xhciStop(h, x);
    e.stopped(st);
    o.stop = st.ok ? "ok" : "FAIL";
    if (clocksGone()) return;
    if (!st.ok) {
      o.pinned = true;
      e.pinned("the xHCI did not confirm its stop: the controller and its DMA stay with the host side");
      return;
    }
  }
  if (!sw.stores) {   // the switch stopped before its first store (an unknown IP, not the device role): nothing to undo
    o.back = "not-needed";
    e.text("back to device: ", "the switch stored nothing: nothing to undo");
  } else {
    const BackResult b = backToDevice(h, sw, HostPolicy{});
    e.back(b);
    o.back = b.ok ? "ok" : "FAIL";
    if (clocksGone()) return;
    if (b.roleLost) {
      o.pinned = true;
      e.pinned("GCTL stopped reading the device role on the way back");
      return;
    }
    if (!b.ok) {
      e.text("the core is not back in the device role: ", "no reclaim (Y700Usb stays parked)");
      return;
    }
  }
  o.reclaim = e.reclaim();
}

// The controller released to us: the whole session.
template <class Hal, class Env> void hostSession(Hal &h, Env &e, Outcome &o, uint32_t backSeconds)
{
  const uint64_t backAt = e.nowMs() + uint64_t(backSeconds) * 1000;
  HostPolicy policy;
  policy.tabletStart = true;
  const SwitchResult sw = hostSwitch(h, policy);
  e.switched(sw);
  o.sw = sw.ok ? "ok" : "FAIL";
  XhciCaps x{};
  if (sw.ok && !xhciSession(h, e, o, x, backAt)) e.text("the session stopped early: ", "the way back now");
  endSession(h, e, o, sw, x);
}

}  // namespace y700usbhost
#endif
