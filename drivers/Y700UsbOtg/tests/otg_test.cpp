// SPDX-License-Identifier: BSD-2-Clause-Patent
// Task U5: host test of the OTG session and its write list against a model of the port (a model of the family's layout: it proves the order and
// the way back of our code, not that PMIH0108 behaves so). Built and run by compile.py.
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>
#include "Y700UsbOtgSession.h"
using namespace y700otg;
static int failures = 0; static long checks = 0;
#define CHECK(c) do { ++checks; if (!(c)) { if (++failures < 20) std::printf ("FAIL %s:%d: %s (%s)\n", __FILE__, __LINE__, #c, gCase.c_str ()); } } while (0)
static std::string gCase;

struct Port {
  uint32_t level; uint64_t t = 0;
  uint8_t mode = kSinkOnly, cmd = 0, limit = 0x03, cfg = 0x02, rtFault = 0;
  bool device = false, computer = false, charger = false, boostDead = false, shorted = false, refuseCmdOn = false, outside = false, partnerSource = false;
  uint8_t src = kRdOpen; uint64_t deviceAt = 0, deviceTo = 0, boostSince = 0, boostTill = 0;
  long op = 0, failReadFrom = -1, failReadTo = -1, failWriteFrom = -1, failWriteTo = -1;
  std::vector<uint32_t> writes; unsigned refused = 0; uint64_t badSince = 0, worstOff = 0; bool unsafe = false;
  std::function<void (Port &)> script;
  std::vector<std::string> lines;

  bool present () const { return device && t >= deviceAt && t < deviceTo; }
  bool hardware () const { return (cfg & kOtgByHardware) && present () && mode == kSourceOnly; }
  bool boosting () const { return (cmd & 1) || hardware (); }
  bool volts () const { return computer || outside || (boosting () && !boostDead && !shorted && t >= boostSince + 40) || (!boosting () && t < boostTill); }
  void step (uint32_t n)
  {
    for (uint32_t i = 0; i < n; ++i) {
      ++t;
      if (script) script (*this);
      if (shorted && boosting () && t > boostSince + 5) rtFault = 1;
      // the booster must not be on against another supply, a fault or nobody; how long did it take to end?
      const bool bad = (cmd & 1) && (charger || computer || outside || partnerSource || rtFault || !present ());
      if (bad) { if (!badSince) badSince = t; worstOff = t - badSince > worstOff ? t - badSince : worstOff; } else badSince = 0;
    }
  }
  uint8_t reg (uint16_t p, uint8_t r)
  {
    const bool attached = (mode == kSourceOnly && present ()) || (mode == kSinkOnly && computer);
    if (p == kTypec) switch (r) {
      case 4: return 0x02; case 5: return 0xc3; case kMode: return mode;
      case 6: return rp || (mode == kSinkOnly && computer) ? 2 : 0; case 8: return mode == kSourceOnly && present () ? src : 0;
      case 0x0a: return volts () ? kV5 : between ? 0 : kV0;
      case 0x0b: return uint8_t ((attached ? kAttached | kDebounced : 0) | (attached && mode == kSourceOnly && !partnerSource ? kSourcing : 0) | (volts () ? kVbusSeen : 0));
    }
    if (p == kDcdc) switch (r) { case 4: return 0x02; case 5: return 0xbf; case kOtgCmd: return cmd; case kOtgLimit: return limit; case kOtgCfg: return cfg; case kRt: return rtFault; }
    if (p == kUsbin) return r == 4 ? 0x02 : r == 5 ? 0xc1 : r == kRt ? (computer || outside ? 0x11 : 0) : 0;
    if (p == kDcin) return r == 4 ? 0x02 : r == 5 ? 0xc2 : r == kRt ? (charger ? 0x11 : 0x04) : 0;
    return 0;
  }
  bool read (uint16_t p, uint8_t r, unsigned n, uint64_t &v)
  {
    const long o = op++;
    CHECK (otgReadable (p, r, n));
    if (failReadFrom >= 0 && o >= failReadFrom && o < failReadTo) return false;
    v = 0; for (unsigned i = 0; i < n; ++i) v |= uint64_t (reg (p, uint8_t (r + i))) << (8 * i);
    return true;
  }
  bool write (const Saved &s, uint16_t p, uint8_t r, uint8_t v)
  {
    const long o = op++;
    const uint8_t before = reg (p, r);
    if (otgWriteRefused (level, s, p, r, before, v)) { ++refused; return false; }
    if (before == v) return true;
    if (failWriteFrom >= 0 && o >= failWriteFrom && o < failWriteTo) return false;
    if (p == kDcdc && r == kOtgCmd && v == 1 && refuseCmdOn) return false;
    writes.push_back (uint32_t (p + r) << 8 | v);
    const bool was = boosting ();
    if (p == kTypec) mode = v; else if (r == kOtgCmd) { if (v && (volts () || charger || !present () || mode != kSourceOnly || (cfg & 2) || (limit & 7) > 2)) unsafe = true; cmd = v; }
    else if (r == kOtgLimit) limit = v; else cfg = v;
    if (!was && boosting ()) boostSince = t;
    if (was && !boosting ()) boostTill = t + 60;
    return true;
  }
  void sleep (uint32_t n) { step (n); }
  uint64_t ms () { return t; }
  uint64_t patience = 2000000; bool between = false, rp = false;
  bool giveUp () { return t > patience; }
  void log (const char *f, ...) __attribute__ ((format (printf, 2, 3))) { char b[400]; va_list a; va_start (a, f); std::vsnprintf (b, sizeof b, f, a); va_end (a); lines.push_back (b); if (lines.size () > 400) lines.erase (lines.begin ()); }
};
static bool asFound (const Port &p) { return p.mode == kSinkOnly && p.cmd == 0 && p.limit == 0x03 && p.cfg == 0x02; }
static Port stick (uint32_t level, uint64_t from = 5000, uint64_t to = 20000) { Port p; p.level = level; p.device = true; p.deviceAt = from; p.deviceTo = to; return p; }
static Result go (Port &p, uint32_t window = 30000) { Session<Port> s (p, p.level); return s.run (window); }

int main (int argc, char **argv)
{
  // the write list, every value of every register
  const Saved saved { true, 0x13, 0x42, 1 }, none { false, 0, 0, 1 }, wild { true, 0x13, 0x42, 5 };
  CHECK (otgWriteRefused (3, wild, kDcdc, kOtgLimit, 0x13, 0x15));
  unsigned allowed[4] = {};
  for (uint32_t l = 0; l < 5; ++l) for (uint16_t p : { uint16_t (0x2600), kDcdc, uint16_t (0x2800), kUsbin, kDcin, kTypec, kMisc, kPdphy }) for (unsigned r = 0; r < 256; ++r) for (unsigned b = 0; b < 256; ++b) for (unsigned v = 0; v < 256; ++v)
    if (!otgWriteRefused (l, saved, p, uint8_t (r), uint8_t (b), uint8_t (v))) {
      if (l == 2) ++allowed[2]; else if (l == 3) ++allowed[3]; else ++allowed[0];
      CHECK ((p == kTypec && r == 0x44 && (v == 2 || (v == 4 && b == 2))) || (l == 3 && p == kDcdc && ((r == 0x40 && (v == 0 || (v == 1 && b == 0))) || (r == 0x52 && (v == 0x13 || v == 0x11)) || (r == 0x53 && (v == 0x42 || v == 0x40)))));
    }
  CHECK (allowed[0] == 0 && allowed[2] == 257 && allowed[3] == 257 + 257 + 512 + 512);
  for (uint8_t r : { kOtgCmd, kOtgLimit, kOtgCfg }) CHECK (otgWriteRefused (3, none, kDcdc, r, 0, 0));
  CHECK (otgReadCommand (0x44, 1) == 0x08000440 && otgWriteCommand (0x44) == 0x440 && !otgReadable (0x2600, 4, 2) && !otgReadable (kTypec, 0x7f, 2) && !otgReadable (kPdphy, 6, 1));

  gCase = "stick, power"; { Port p = stick (3); const Result r = go (p);
    CHECK (r.fault == kNone && r.rd && r.attaches == 1 && r.powered == 1 && r.holdMs > 14000 && r.off && r.roleBack && r.cfgBack && asFound (p) && !p.unsafe && !p.refused && p.worstOff <= 60);
    const uint32_t want[] = { 0x275300, 0x275201, 0x2b4404, 0x274001, 0x274000, 0x2b4402, 0x275203, 0x275302 };
    CHECK (p.writes.size () == 8 && !std::memcmp (p.writes.data (), want, sizeof want));
    if (argc > 1 && !std::strcmp (argv[1], "--stores")) { for (uint32_t w : p.writes) std::printf ("0x%04x = %02x\n", w >> 8, w & 0xff); for (auto &l : p.lines) std::puts (l.c_str ()); } }
  gCase = "stick, role only"; { Port p = stick (2); p.cfg = 0; const Result r = go (p); CHECK (r.fault == kNone && r.rd && !r.powered && !r.itself && p.mode == kSinkOnly && p.writes.size () == 2 && p.cmd == 0); }
  gCase = "role only, hardware supplies"; { Port p = stick (2); const Result r = go (p); CHECK (r.fault == kNone && r.itself && asFound (p) && p.writes.size () == 2); }
  gCase = "look"; { Port p = stick (1); const Result r = go (p); CHECK (r.fault == kNone && p.writes.empty ()); }
  gCase = "nothing plugged in"; { Port p; p.level = 3; const Result r = go (p); CHECK (r.fault == kNone && !r.rd && asFound (p) && !p.unsafe); }
  gCase = "computer stays"; { Port p; p.level = 3; p.computer = true; const Result r = go (p); CHECK (r.fault == kNotEmpty && p.writes.empty ()); }
  gCase = "charger in the other port"; { Port p = stick (3); p.charger = true; const Result r = go (p); CHECK (r.fault == kNotEmpty && p.writes.empty ()); }
  gCase = "charger while powered"; { Port p = stick (3); p.script = [] (Port &q) { if (q.t == 9000) q.charger = true; }; const Result r = go (p); CHECK (r.fault == kCharger && asFound (p) && p.worstOff <= 60); }
  gCase = "computer voltage while waiting"; { Port p = stick (3); p.script = [] (Port &q) { if (q.t == 4000) q.computer = true; }; const Result r = go (p); CHECK (!r.powered && asFound (p) && !p.unsafe); }
  gCase = "dead booster"; { Port p = stick (3); p.boostDead = true; const Result r = go (p); CHECK (r.fault == kNo5V && asFound (p) && !r.powered); }
  gCase = "short"; { Port p = stick (3); p.shorted = true; const Result r = go (p); CHECK (r.fault == kOtgFault && asFound (p) && p.worstOff <= 60); }
  gCase = "short later"; { Port p = stick (3); p.script = [] (Port &q) { if (q.t == 9000) q.shorted = true; }; const Result r = go (p); CHECK ((r.fault == kOtgFault || r.fault == kVbusLost) && asFound (p) && p.worstOff <= 110); }
  gCase = "partner turns source"; { Port p = stick (3); p.script = [] (Port &q) { if (q.t == 9000) q.partnerSource = true; }; const Result r = go (p); CHECK (r.fault == kPartnerSource && asFound (p) && p.worstOff <= 60 && p.t < 9300);
    unsigned said = 0; for (auto &l : p.lines) said += l.find ("BACKFEED GUARD") != std::string::npos; CHECK (said == 1); }
  gCase = "power from outside"; { Port p = stick (3); p.script = [] (Port &q) { if (q.t == 9000) q.outside = true; }; const Result r = go (p); CHECK (r.fault == kOutsideVbus && asFound (p) && p.worstOff <= 60 && p.t < 9300);
    unsigned said = 0; for (auto &l : p.lines) said += l.find ("BACKFEED GUARD") != std::string::npos; CHECK (said == 1); }
  gCase = "voltage stays after the detach"; { Port p = stick (3); p.script = [] (Port &q) { if (q.t == 20000) q.outside = true; }; const Result r = go (p); CHECK (r.fault == kOutsideVbus && asFound (p) && !p.unsafe); }
  gCase = "a voltage between 0 and 5 V"; { Port p = stick (3); p.script = [] (Port &q) { if (q.t == 4000) q.between = true; }; const Result r = go (p); CHECK (r.rd && !r.enables && asFound (p)); }
  gCase = "an Rp beside the Rd"; { Port p = stick (3); p.script = [] (Port &q) { if (q.t == 4000) q.rp = true; }; const Result r = go (p); CHECK (r.rd && !r.enables && asFound (p)); }
  gCase = "a short touch"; { Port p = stick (3, 5000, 5100); const Result r = go (p); CHECK (r.rd && !r.enables && r.fault == kNone && asFound (p)); }
  gCase = "writes come back after an hour"; { Port p = stick (3, 5000, 900000000); p.patience = 900000000; p.script = [] (Port &q) { if (q.t == 9000) { q.failWriteFrom = 0; q.failWriteTo = 1L << 40; } if (q.t == 3600000) q.failWriteTo = 0; }; const Result r = go (p); CHECK (r.off && asFound (p)); }
  gCase = "role restore fails for a minute, hardware supplies"; { Port p = stick (2, 5000, 900000); p.script = [] (Port &q) { if (q.t == 9000) { q.failWriteFrom = 0; q.failWriteTo = 1L << 40; } if (q.t == 90000) q.failWriteTo = 0; }; const Result r = go (p); CHECK (r.roleBack && asFound (p)); }
  gCase = "partner names"; { Result r; CHECK (!std::strcmp (partnerName (r), "none")); r.partner = 2; CHECK (!std::strcmp (partnerName (r), "ra-only")); r.rd = true; r.partner = 8; CHECK (!std::strcmp (partnerName (r), "rd")); }
  gCase = "still in at the end"; { Port p = stick (3, 5000, 900000); const Result r = go (p); CHECK (r.fault == kNone && r.off && asFound (p) && p.t < 31000); }
  gCase = "command register refuses"; { Port p = stick (3); p.refuseCmdOn = true; const Result r = go (p); CHECK (r.fault == kPowerWrite && asFound (p)); }
  gCase = "three plugs"; { Port p = stick (3); p.script = [] (Port &q) { if (q.t == 8000) { q.deviceAt = 10000; } if (q.t == 12000) q.deviceAt = 14000; }; const Result r = go (p); CHECK (r.fault == kNone && r.attaches == 3 && r.powered == 3 && asFound (p) && !p.unsafe); }
  for (uint8_t src : { uint8_t (0), uint8_t (1), uint8_t (2), uint8_t (0x10) }) { gCase = "no Rd"; Port p = stick (3); p.src = src; const Result r = go (p); CHECK (!r.rd && !r.powered && asFound (p)); }
  gCase = "wrong mode"; { Port p = stick (3); p.mode = 0; const Result r = go (p); CHECK (r.fault == kNotSinkOnly && p.writes.empty ()); }
  gCase = "not at rest"; { Port p = stick (3); p.cmd = 1; const Result r = go (p); CHECK (r.fault == kNotAtRest && p.writes.empty ()); }

  // every read and every write of the whole session fails, for 1, 4 and 100 operations: always back as found, the booster never left on
  Port base = stick (3); go (base); const long ops = base.op;
  for (long width : { 1L, 4L, 100L }) for (long at = 0; at < ops; ++at) for (int kind = 0; kind < 3; ++kind) {
    if (width != 1 && at % 3) continue;
    Port p = stick (3); gCase = "failure at " + std::to_string (at) + " for " + std::to_string (width) + " kind " + std::to_string (kind);
    if (kind != 1) { p.failReadFrom = at; p.failReadTo = at + width; }
    if (kind != 0) { p.failWriteFrom = at; p.failWriteTo = at + width; }
    const Result r = go (p);
    CHECK (p.cmd == 0 && r.off && !p.unsafe && !p.refused);
    if (width < 20) CHECK (asFound (p) && r.roleBack && r.cfgBack); else CHECK ((p.mode == kSinkOnly) == r.roleBack && (r.cfgBack ? asFound (p) : true));
  }
  // writes die for good once the booster is on: the session says so and changes nothing else
  gCase = "writes die"; { Port p = stick (3, 5000, 900000); p.script = [] (Port &q) { if (q.t == 9000) { q.failWriteFrom = 0; q.failWriteTo = 1L << 40; } }; const Result r = go (p); CHECK (!r.off && !r.roleBack && p.mode == kSourceOnly);
    bool said = false; for (auto &l : p.lines) said = said || l.find ("PULL THE ADAPTER OUT NOW") != std::string::npos; CHECK (said); }
  std::printf ("%s otg_test: %ld checks, %d failed (%ld operations in the plain session)\n", failures ? "FAIL" : "ok  ", checks, failures, ops);
  return failures != 0;
}
