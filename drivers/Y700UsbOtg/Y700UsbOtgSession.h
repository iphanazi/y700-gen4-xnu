// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task U5): the OTG session, every decision of it; the kernel and tests/otg_test.cpp run this same code (docs/usb-otg-plan.md section 4).
//   look:   the blocks are the expected ones, the port is sink-only, the booster is at rest.
//   empty:  nothing powers either port for 1 s (the computer's cable must be out).
//   role:   Type-C sink-only -> source-only. Without a partner's Rd nothing else happens.
//   power:  (level 3) Rd seen, no voltage on VBUS, no charger in the other port: the booster on; 5 V within 500 ms or off again.
//   hold:   looked at every 50 ms; a detach, a fault, the voltage gone, a charger, a failed read or the end of the window: off at once.
//   guard:  against current flowing back into us, while the booster is on: the partner no longer a sink (its Rd gone, an Rp, our source bit off), an input
//           of the charger coming up or the power path moving after our own 5 V settled, VBUS still at 5 V one second after "off". No register known to
//           us gives the current's direction, so these signs stand for it. Booster off, sink-only, one BACKFEED GUARD line.
//   end:    booster off and read back, then the registers and sink-only as found. While "off" is not confirmed it is asked for again and again.
// Hal: bool read (periph, reg, bytes, uint64_t &), bool write (saved, periph, reg, value) (policy, store, read back), void sleep (ms),
//      uint64_t ms (), void log (fmt, ...), bool giveUp () (the kernel: never; the test must end).
#ifndef Y700_USB_OTG_SESSION_H
#define Y700_USB_OTG_SESSION_H
#include "Y700UsbOtgPolicy.h"

namespace y700otg {
enum Fault : uint32_t { kNone = 0, kBlocks, kNotSinkOnly, kNotAtRest, kNotEmpty, kRoleWrite, kPowerWrite, kNo5V, kOtgFault, kVbusFault, kVbusLost, kCharger, kReadFailed, kPartnerSource, kOutsideVbus };
inline const char *faultName (uint32_t f)
{
  static const char *const n[] = { "none", "blocks", "not-sink-only", "not-at-rest", "port-not-empty", "role-write", "power-write", "no-5v", "otg-fault", "vbus-error", "vbus-lost", "charger", "read-failed", "partner-source", "outside-vbus" };
  return f <= kOutsideVbus ? n[f] : "?";
}
struct Result {
  uint32_t fault = kNone, enables = 0, attaches = 0, holdMs = 0, powered = 0;
  uint8_t partner = 0;                   // every source-status bit seen while we were a source
  bool rd = false, itself = false, roleBack = true, off = true, cfgBack = true, reachedRole = false;
};
struct View { uint8_t snk, src, sm, misc, usbin, dcin, dcdc, path; bool ok; };
inline const char *partnerName (const Result &r)
{
  return r.rd ? ((r.partner & kRdRa) ? "rd+ra" : "rd") : (r.partner & 0x10) ? "debug" : (r.partner & 1) ? "audio" : (r.partner & 2) ? "ra-only" : "none";
}
constexpr uint32_t kSettleMs = 200, kDrainMs = 1000, kTick = 50, kEmptyMs = 1000, kRampMs = 500;

template <class Hal> struct Session {
  Hal &h; uint32_t level; Saved saved { false, 0, 0, kDefaultCode }; Result r;
  Session (Hal &hal, uint32_t l, uint8_t code = kDefaultCode) : h (hal), level (l) { saved.code = code; }

  bool byte (uint16_t p, uint8_t reg, uint8_t &v) { uint64_t x = 0; if (!h.read (p, reg, 1, x)) return false; v = uint8_t (x); return true; }
  View look ()
  {
    View v {}; uint64_t t = 0;
    v.ok = h.read (kTypec, kStatus, 8, t) && byte (kUsbin, kRt, v.usbin) && byte (kDcin, kRt, v.dcin) && byte (kDcdc, kRt, v.dcdc) && byte (kDcdc, kPowerPath, v.path);
    v.snk = uint8_t (t); v.src = uint8_t (t >> 16); v.sm = uint8_t (t >> 32); v.misc = uint8_t (t >> 40);
    return v;
  }
  void show (const char *what, const View &v)
  {
    h.log ("%s: +%u ms: attached %u we-source %u rd %02x rp %02x vbus %s%s sm %02x misc %02x usbin %02x dcin %02x dcdc %02x path %02x%s", what, unsigned (h.ms ()), v.misc & 1u, v.misc >> 6 & 1u, v.src, v.snk,
           (v.sm & kV5) ? "5V" : (v.sm & kV0) ? "0V" : "between", (v.misc & kVbusError) ? " ERROR" : "", v.sm, v.misc, v.usbin, v.dcin, v.dcdc, v.path, v.ok ? "" : " UNREAD");
  }
  static bool dead (const View &v) { return !(v.misc & (kVbusSeen | kVbusError)) && !(v.sm & kV5); }       // no voltage on the port
  static bool device (const View &v) { return (v.misc & (kAttached | kSourcing | kDebounced)) == (kAttached | kSourcing | kDebounced) && (v.src & (kRdOpen | kRdRa)); }

  bool blocks ()
  {
    const struct { uint16_t p; uint16_t id; } want[] = { { kDcdc, 0xbf02 }, { kUsbin, 0xc102 }, { kDcin, 0xc202 }, { kTypec, 0xc302 } };       // SUBTYPE, TYPE: P1's log
    for (auto &w : want) { uint64_t id = 0; if (!h.read (w.p, kId, 2, id) || uint16_t (id) != w.id) { h.log ("look: block %04x is %04x, not %04x", w.p, unsigned (id), w.id); return false; } }
    return true;
  }
  void dump ()
  {
    const uint16_t blocks[] = { kDcdc, kUsbin, kDcin, kTypec, kMisc };
    for (uint16_t p : blocks)
      for (unsigned half = 0; half < 2; ++half) {
        uint64_t a[4] = {}; bool ok = true;
        for (unsigned i = 0; i < 4; ++i) ok = h.read (p, uint8_t (0x40 + 32 * half + 8 * i), 8, a[i]) && ok;
        h.log ("dump %04x +%02x (low byte first): %016llx %016llx %016llx %016llx%s", p, 0x40 + 32 * half, (unsigned long long) a[0], (unsigned long long) a[1], (unsigned long long) a[2], (unsigned long long) a[3], ok ? "" : " SOME UNREAD");
      }
    uint64_t id = 0; const bool ok = h.read (kPdphy, kId, 2, id);
    h.log ("dump %04x (the PD PHY's place in the family, for route B): type/subtype %04x%s", kPdphy, unsigned (id), ok ? "" : " not readable");
  }

  // Off until it is read back as off: 20 tries 50 ms apart, then every second without end (the timed reset ends it). Asking again is harmless.
  bool powerOff ()
  {
    for (unsigned i = 0; !h.giveUp (); ++i) {
      if (h.write (saved, kDcdc, kOtgCmd, 0)) { if (i) h.log ("power: off confirmed after %u tries", i + 1); return true; }
      if (i == 19) h.log ("power: OFF NOT CONFIRMED: PULL THE ADAPTER OUT NOW; trying on");
      h.sleep (i < 20 ? kTick : 1000);
    }
    return false;
  }
  // The same for the role: while the port is a source, hardware may power it by itself.
  bool sinkOnly ()
  {
    for (unsigned i = 0; !h.giveUp (); ++i) {
      if (h.write (saved, kTypec, kMode, kSinkOnly)) return true;
      if (i == 19) h.log ("role: SINK-ONLY NOT CONFIRMED: PULL THE ADAPTER OUT NOW; trying on");
      h.sleep (i < 20 ? kTick : 1000);
    }
    return false;
  }
  bool again (uint16_t p, uint8_t reg, uint8_t v) { for (unsigned i = 0; i < 20; ++i) { if (h.write (saved, p, reg, v)) return true; h.sleep (kTick); } return false; }

  // Powers the port until something ends it. True: go on and wait for the next device (a clean detach).
  bool power (uint64_t end)
  {
    r.off = false;
    ++r.enables;
    const uint64_t t0 = h.ms ();
    uint32_t why = kNone; bool up = false, settled = false, detached = false; unsigned low = 0; uint64_t t5 = 0; View own {}, v {};
    if (!h.write (saved, kDcdc, kOtgCmd, kOtgEnable)) why = kPowerWrite;
    while (!why) {
      h.sleep (up ? kTick : 10);
      v = look ();
      if (!v.ok) why = kReadFailed;
      else if (v.dcin & kRtPlug) why = kCharger;
      else if (v.dcdc & kRtOtgFaults) why = kOtgFault;
      else if (v.misc & kVbusError) why = kVbusFault;
      else if (!(v.misc & kAttached)) { detached = true; break; }
      else if (!(v.misc & kSourcing) || !(v.src & (kRdOpen | kRdRa)) || (v.snk & kRpMask)) why = kPartnerSource;
      else if (settled && ((v.usbin & ~own.usbin & kRtPlug) || ((v.path ^ own.path) & kPathBit))) why = kOutsideVbus;
      else if (!up) {
        if (v.sm & kV5) { up = true; t5 = h.ms (); ++r.powered; show ("power: 5 V is there", v); }
        else if (h.ms () - t0 >= kRampMs) { show ("power: no 5 V after 500 ms", v); why = kNo5V; }
      } else if (!(v.sm & kV5)) { if (++low >= 2) why = kVbusLost; }
      else { low = 0; if (!settled && h.ms () - t5 >= kSettleMs) { settled = true; own = v; } }
      if (h.ms () >= end) break;
    }
    r.off = powerOff ();
    if (up) r.holdMs += uint32_t (h.ms () - t0);
    h.log ("power: off (%s) after %u ms: %s", r.off ? "read back" : "NOT CONFIRMED", unsigned (h.ms () - t0), why ? faultName (why) : detached ? "detached" : "window over");
    if (r.off && up && !why) {                      // our 5 V must go now; what stays is somebody else's
      const uint64_t t = h.ms ();
      do { v = look (); if (v.ok && !(v.sm & kV5)) break; h.sleep (kTick); } while (h.ms () - t < kDrainMs);
      if (v.ok && (v.sm & kV5)) why = kOutsideVbus;
    }
    if (why == kPartnerSource || why == kOutsideVbus || why == kCharger) show (why == kPartnerSource ? "BACKFEED GUARD: the partner is no sink any more: booster off, back to sink-only" : "BACKFEED GUARD: power from outside: booster off, back to sink-only", v);
    if (why) r.fault = why;
    return r.off && !why && detached;
  }

  bool waitEmpty (uint64_t end)
  {
    uint64_t since = 0; bool counting = false, told = false;
    while (h.ms () < end) {
      const View v = look ();
      const bool empty = v.ok && dead (v) && !(v.misc & kAttached) && !(v.usbin & kRtPlug) && !(v.dcin & kRtPlug);
      if (!empty) { counting = false; if (!told) { show ("empty: waiting for both ports to be empty: take the cables out", v); told = true; } }
      else if (!counting) { counting = true; since = h.ms (); }
      else if (h.ms () - since >= kEmptyMs) { show ("empty: both ports are", v); return true; }
      h.sleep (kTick);
    }
    return false;
  }

  void serve (uint64_t end)
  {
    View last {}; bool shown = false; unsigned steady = 0, bad = 0;
    while (h.ms () < end) {
      const View v = look ();
      if (!v.ok) { if (++bad >= 3) { r.fault = kReadFailed; return; } h.sleep (kTick); continue; }
      bad = 0;
      if (!shown || ((v.misc ^ last.misc) & 0x79) || ((v.sm ^ last.sm) & 0x60) || v.src != last.src) { show ("port", v); shown = true; }
      if (v.misc & kAttached) r.partner = uint8_t (r.partner | v.src);
      if (device (v) && !device (last)) { r.rd = true; ++r.attaches; }
      if (v.dcin & kRtPlug) { r.fault = kCharger; return; }
      if (v.dcdc & kRtOtgFaults) { r.fault = kOtgFault; return; }
      if (level == kLevelPower) {
        // only on a port read as 0 V, with no source's Rp and no input up
        steady = device (v) && dead (v) && (v.sm & kV0) && !(v.snk & kRpMask) && !(v.usbin & kRtPlug) ? steady + 1 : 0;
        if (steady >= 4) {                       // 150 ms of the same: past the port's own debounce
          steady = 0;
          if (!power (end) || r.attaches >= 5) return;
          if (!waitEmpty (end)) return;          // the voltage we made is gone before the next device gets any
          last = View {}; continue;
        }
      } else if (device (v) && (v.sm & kV5) && !r.itself) { r.itself = true; h.log ("port: 5 V with a device attached and no booster write from us: the PMIC powers the port by itself"); }
      last = v;
      h.sleep (kTick);
    }
  }

  Result run (uint32_t windowMs)
  {
    const uint64_t end = h.ms () + windowMs;
    uint8_t mode = 0, cmd = 0, rt = 0;
    dump ();
    if (!blocks ()) { r.fault = kBlocks; return r; }
    if (!byte (kTypec, kMode, mode) || mode != kSinkOnly) { h.log ("look: port mode %02x, not 02 (sink-only)", mode); r.fault = kNotSinkOnly; return r; }
    if (!byte (kDcdc, kOtgCmd, cmd) || !byte (kDcdc, kOtgLimit, saved.limit) || !byte (kDcdc, kOtgCfg, saved.cfg) || !byte (kDcdc, kRt, rt)) { r.fault = kReadFailed; return r; }
    h.log ("look: booster +40 %02x, +52 %02x, +53 %02x (bit 1: by hardware), rt %02x", cmd, saved.limit, saved.cfg, rt);
    if (level == kLevelPower && (cmd || (rt & kRtOtgFaults))) { r.fault = kNotAtRest; return r; }
    saved.valid = true;
    if (level < kLevelRole) { for (View v = look (), w; h.ms () < end; v = w) { h.sleep (500); w = look (); if (w.misc != v.misc || w.sm != v.sm || w.dcin != v.dcin) show ("port", w); } return r; }
    if (!waitEmpty (end)) { r.fault = kNotEmpty; return r; }

    const bool config = level == kLevelPower;
    bool ready = true;
    if (config && !(h.write (saved, kDcdc, kOtgCfg, uint8_t (saved.cfg & ~kOtgByHardware)) && h.write (saved, kDcdc, kOtgLimit, uint8_t ((saved.limit & ~kLimitMask) | saved.code)))) { r.fault = kPowerWrite; ready = false; }
    if (ready) {
      if (h.write (saved, kTypec, kMode, kSourceOnly)) { r.reachedRole = true; h.log ("role: source-only: PUT THE ADAPTER IN (long edge, nothing in its PD socket), %u s left", unsigned ((end - h.ms ()) / 1000)); serve (end); }
      else r.fault = kRoleWrite;
    }
    // The way back, in every case. With the booster not confirmed off the port stays as it is: nothing is changed under a live supply.
    if (config && r.off) r.off = powerOff ();
    if (!r.off) { r.roleBack = r.cfgBack = false; h.log ("end: the booster is NOT CONFIRMED OFF: the registers stay"); return r; }
    r.roleBack = sinkOnly ();
    if (config) { const bool a = again (kDcdc, kOtgLimit, saved.limit), b = r.roleBack && again (kDcdc, kOtgCfg, saved.cfg); r.cfgBack = a && b; }
    show ("end", look ());
    return r;
  }
};
}
#endif
