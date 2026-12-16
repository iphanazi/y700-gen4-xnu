// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task C1): Y700CpuPerf, a fixed CPU performance level for the Legion Y700 Gen4 (SM8750) through the SCMI performance protocol of the
// CPUCP firmware (docs/cpu-dvfs.md). No governor: one level per cluster, set once, with a thermal guard that only ever steps down.
//   y700-cpu-perf absent or 0  nothing: no mapping, no read, no message (one log line)
//   y700-cpu-perf=1            report: TSENS read; SCMI discovery and LEVEL_GET only (no LEVEL_SET); temperatures and levels every 10 s
//   y700-cpu-perf=2            boost: as 1, then at y700-cpu-perf-at seconds of uptime each cluster at the fastest level at or under
//                              3000 MHz (cpu0-5) / 3500 MHz (cpu6-7), the build's ceilings (Y700CpuPerfHw.h kCeilingKhz), never above sustained;
//                              the thermal guard on top; back to the level ABL left after y700-cpu-perf-secs, at 90 C, or when blind
//   y700-cpu-perf-mhz0=M, -mhz1=M  a lower boost level for that cluster (above the ceiling: refused, nothing set)
//   y700-cpu-perf-at=S         0..600 s of uptime before LEVEL_SET (default 0: at once)
//   y700-cpu-perf-secs=S       0..86400 s of boost, then back to the boot level (default 0: until the guard ends it or the reset)
//   y700-cpu-perf-hot=C        60..90: the guard's end temperature (default 90; it steps down from C - 5)
// The hardware is touched only when /chosen/y700-cpuperf is there (tools/mkadt.py --cpuperf, tablet only, from the live device tree) and
// names exactly the addresses of Y700CpuPerfHw.h, and the CPU is Qualcomm's (MIDR implementer 0x51): the emulator has neither. The guards
// and the class shape are Y700Ufs's (drivers/Y700Ufs/Y700Ufs.cpp, task K4). The level logic follows reference A 403128f:
// drivers/soc/thermal/Sm8750Thermal.cpp (initScmi, scaleCpu's mode 1 "fixed") and UniXNU-native@2438556:package/PianoThermal (the boot
// boost and its sticky thermal back-off); the clocks it gives are measured by K4's y700-cpu-mhz (drivers/Y700Ufs/Y700CpuClock.cpp).
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/OSAtomic.h>
#include <libkern/c++/OSData.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include "Y700CpuPerfHw.h"
#include "Y700CpuPerfIo.h"
#include "Y700Scmi.h"

using namespace y700perf;
using namespace y700scmi;

class Y700CpuPerf : public IOService {
  OSDeclareDefaultStructors (Y700CpuPerf)
public:
  bool start (IOService *provider) override;
};
OSDefineMetaClassAndStructors (Y700CpuPerf, IOService)

namespace {

struct Args { unsigned mode; uint32_t mhz[2], atS, secs, hotC, ramp; };
Args gArgs;
volatile SInt32 gStarted;
Channel gChannel;
Domain gDomain[kDomains];
int gBoot[kDomains] = {-1, -1}, gBoost[kDomains] = {-1, -1}, gTarget[kDomains] = {-1, -1};

uint64_t nowUs (void *)
{
  uint64_t ns = 0;
  absolutetime_to_nanoseconds (mach_absolute_time (), &ns);
  return ns / 1000;
}
uint32_t upMs () { return uint32_t (nowUs (nullptr) / 1000); }
void pauseUs (void *, uint32_t us) { IODelay (us); }

unsigned mhz (unsigned d, int i) { return i >= 0 && i < gDomain[d].count ? gDomain[d].levels[i].khz / 1000 : 0; }

// The hottest VALID CPU sensor; valid: both clusters gave one (the guard's "both"), any: at least one did.
struct Heat { bool valid, any; int32_t hottest; TsensScan c[2]; };
Heat readHeat ()
{
  Heat h = {true, false, -2048, {}};
  for (unsigned c = 0; c < 2; ++c) {
    h.c[c] = perfTsensScan (perfTsensBase (c), kTsensMask[c]);
    if (!h.c[c].valid) { h.valid = false; continue; }
    h.any = true;
    if (h.c[c].hottestDeci > h.hottest) h.hottest = h.c[c].hottestDeci;
  }
  return h;
}
const char *deci (int32_t v, char (&buf)[16])
{
  if (v < 0) snprintf (buf, sizeof buf, "-%d.%d", -v / 10, -v % 10);
  else snprintf (buf, sizeof buf, "%d.%d", v / 10, v % 10);
  return buf;
}
// Which sensor gave h.hottest, for the step lines: "cpu6-7 s2".
const char *hotWhere (const Heat &h, char (&buf)[16])
{
  const unsigned c = h.c[1].valid && (!h.c[0].valid || h.c[1].hottestDeci >= h.c[0].hottestDeci) ? 1 : 0;
  snprintf (buf, sizeof buf, "%s s%u", c ? "cpu6-7" : "cpu0-5", h.c[c].sensor);
  return buf;
}
void logHeat (const char *what, const Heat &h)
{
  char a[16], b[16];
  IOLog ("Y700CpuPerf: [%u ms] %s: cpu0-5 %s C (s%u, %u valid), cpu6-7 %s C (s%u, %u valid)\n", upMs (), what,
         h.c[0].valid ? deci (h.c[0].hottestDeci, a) : "none", h.c[0].sensor, h.c[0].valid,
         h.c[1].valid ? deci (h.c[1].hottestDeci, b) : "none", h.c[1].sensor, h.c[1].valid);
}

// LEVEL_GET of both domains, one line.
void logLevels (const char *what)
{
  int now[kDomains] = {-1, -1};
  int32_t r[kDomains] = {};
  for (unsigned d = 0; d < kDomains; ++d) r[d] = levelGet (gChannel, gDomain[d], d, now[d]);
  IOLog ("Y700CpuPerf: [%u ms] %s: LEVEL_GET domain 0 %u MHz (%s), domain 1 %u MHz (%s)\n", upMs (), what, mhz (0, now[0]), statusName (r[0]),
         mhz (1, now[1]), statusName (r[1]));
}

// Discovery: the protocol, both domains' levels, the level each was left at. False: no LEVEL_SET at all.
constexpr unsigned kNotReadyMs = 500, kNotReadyTries = 60;

bool discover ()
{
  Protocol p{};
  int32_t r = queryProtocol (gChannel, p);
  if (r) { IOLog ("Y700CpuPerf: SCMI performance protocol: no answer (%d, %s); nothing set\n", r, statusName (r)); return false; }
  IOLog ("Y700CpuPerf: SCMI performance protocol %u.%u, %u domains\n", p.version >> 16, p.version & 0xffff, p.domains);
  if (p.domains < kDomains) { IOLog ("Y700CpuPerf: fewer than %u domains; nothing set\n", kDomains); return false; }
  for (unsigned d = 0; d < kDomains; ++d) {
    r = describeDomain (gChannel, p.version, d, gDomain[d]);
    if (r) { IOLog ("Y700CpuPerf: domain %u: no levels (%d, %s); nothing set\n", d, r, statusName (r)); return false; }
    const Domain &D = gDomain[d];
    char list[16 * 6 + 8];
    int at = 0;
    for (unsigned i = 0; i < D.count && at < int (sizeof list) - 8; ++i) at += snprintf (list + at, sizeof list - at, "%s%u", i ? " " : "", D.levels[i].khz / 1000);
    IOLog ("Y700CpuPerf: domain %u \"%s\" (cpu%s): %u levels (MHz): %s; sustained %u MHz (level %u); %s; LEVEL_SET %s; rate limit %u us\n", d, D.name,
           d ? "6-7" : "0-5", D.count, list, D.sustainedKhz / 1000, D.sustained, D.indexing ? "level indexing" : "level values",
           D.canSet ? "allowed" : "NOT allowed", D.rateLimitUs);
    for (unsigned i = 1; i < D.count; ++i)
      if (D.levels[i].khz <= D.levels[i - 1].khz || D.levels[i].key == D.levels[i - 1].key) {
        IOLog ("Y700CpuPerf: domain %u: levels %u and %u are not distinct and rising; nothing set\n", d, i - 1, i);
        return false;
      }
    r = levelGet (gChannel, D, d, gBoot[d]);
    // On the tablet (2026-12-13, cores8-cpuperf) domain 1 answered LEVEL_GET with "invalid parameters" at 3.4 s, before cpu6-7 were up
    // (sheng-smp starts them later), and with its level from 14 s on. Only that status is waited out: again every 500 ms for up to 30 s
    // (K4's wait for the secondary cores). Anything else, or still that after 30 s, stops as before: nothing set.
    for (unsigned tries = 0; r == -2 && tries < kNotReadyTries; ++tries) {
      if (!tries) IOLog ("Y700CpuPerf: [%u ms] domain %u: LEVEL_GET invalid parameters (its cores not up yet?); asking again every %u ms for up to %u s\n",
                         upMs (), d, kNotReadyMs, kNotReadyTries * kNotReadyMs / 1000);
      IOSleep (kNotReadyMs);
      r = levelGet (gChannel, D, d, gBoot[d]);
      if (!r) IOLog ("Y700CpuPerf: [%u ms] domain %u: LEVEL_GET answered after %u more tries\n", upMs (), d, tries + 1);
    }
    if (r || gBoot[d] < 0) { IOLog ("Y700CpuPerf: domain %u: LEVEL_GET %s, level %d; nothing set\n", d, statusName (r), gBoot[d]); return false; }
    gTarget[d] = gBoot[d];
    IOLog ("Y700CpuPerf: domain %u: left by the boot stages at %u MHz (level %d of %u)\n", d, mhz (d, gBoot[d]), gBoot[d], D.count);
  }
  return true;
}

// The boost plan: per domain the boost level, or none; opens the gate for exactly the keys from the boot level up to the boost level.
bool plan ()
{
  bool any = false;
  for (unsigned d = 0; d < kDomains; ++d) {
    const Domain &D = gDomain[d];
    const uint32_t asked = gArgs.mhz[d] ? gArgs.mhz[d] * 1000 : kCeilingKhz[d];
    LevelInfo li[kMaxLevels];
    for (unsigned i = 0; i < D.count; ++i) li[i].khz = D.levels[i].khz;
    gBoost[d] = D.canSet && D.exactKhz ? boostIndex (li, D.count, D.sustained, gBoot[d], asked, kCeilingKhz[d]) : -1;
    if (gBoost[d] < 0) {
      IOLog ("Y700CpuPerf: domain %u: left alone (%s)\n", d, !D.canSet ? "LEVEL_SET not allowed" :
             !D.exactKhz ? "the firmware gave no frequency for every level, so the ceiling cannot be applied" : "no level above the boot level at or under the ceiling");
      continue;
    }
    uint32_t keys[kMaxLevels];
    unsigned n = 0;
    for (int i = gBoot[d]; i <= gBoost[d]; ++i) keys[n++] = D.levels[i].key;
    gChannel.gate.allowSet (d, keys, n);
    IOLog ("Y700CpuPerf: domain %u: boost level %u MHz (level %d; ceiling %u MHz, asked %u MHz); LEVEL_SET admitted for levels %d..%d only\n", d,
           mhz (d, gBoost[d]), gBoost[d], kCeilingKhz[d] / 1000, asked / 1000, gBoot[d], gBoost[d]);
    any = true;
  }
  return any;
}

// LEVEL_SET of one domain to index i, then LEVEL_GET until it names that level; true only then. The CPUCP applies a level after it has
// answered LEVEL_SET: on the tablet (2026-12-13, fb-cores8-cpuperf-20261213-124610) the LEVEL_GET right after it still named the old level,
// or answered BUSY (-6), and the next one 300 ms later named the new one; one message took up to about 40 ms. So LEVEL_GET is asked again
// every kConfirmPauseMs for up to kConfirmMs; BUSY or the old level means "ask again", any other failure ends the wait. gTarget is where
// the domain may be: the new level when confirmed; after an unconfirmed raise that reached the firmware, the higher of the two (it may still
// happen, so a restore must still be sent); after an unconfirmed lowering the old one (restore tries again).
constexpr uint32_t kConfirmMs = 300, kConfirmPauseMs = 5;
bool setLevel (unsigned d, int i, const char *why)
{
  const uint64_t t0 = nowUs (nullptr);
  const int32_t r = levelSet (gChannel, gDomain[d], d, unsigned (i));
  int back = -1;
  int32_t g = r;
  unsigned reads = 0;
  uint64_t took = 0;
  if (!r)
    for (;;) {
      g = levelGet (gChannel, gDomain[d], d, back);
      ++reads;
      took = nowUs (nullptr) - t0;
      if ((!g && back == i) || (g && g != -6) || took >= uint64_t (kConfirmMs) * 1000) break;
      IOSleep (kConfirmPauseMs);
    }
  const bool ok = !r && !g && back == i;
  IOLog ("Y700CpuPerf: [%u ms] domain %u: %s: LEVEL_SET %u MHz %s; LEVEL_GET %u MHz (%s)%s after %llu ms, %u reads\n", upMs (), d, why, mhz (d, i),
         r ? statusName (r) : "accepted", mhz (d, back), statusName (g), ok ? " confirmed" : " NOT CONFIRMED", took / 1000, reads);
  const bool unsent = r == kErrGate || r == kErrDead || r == kErrNoChannel || r == kErrBusy;   // nothing reached the firmware
  if (ok || (i > gTarget[d] && !unsent)) gTarget[d] = i;
  return ok;
}

// Back to the boot level on every domain that may not be there; true when all are, confirmed. After a transport failure the channel is
// used again only when it shows free within 500 ms (Channel::resync, at most kMaxResyncs times a boot).
bool restore (const char *why)
{
  if (gChannel.lastError && !gChannel.resync (500000)) return false;
  bool ok = true;
  for (unsigned d = 0; d < kDomains; ++d)
    if (gTarget[d] != gBoot[d]) ok = setLevel (d, gBoot[d], why) && ok;
  return ok;
}
bool raised () { return gTarget[0] != gBoot[0] || gTarget[1] != gBoot[1]; }

void perfThread (void *, wait_result_t)
{
  // TSENS first (read only): without readings there is no boost.
  if (!perfMapTsens ()) IOLog ("Y700CpuPerf: a TSENS window could not be mapped\n");
  Heat h = readHeat ();
  logHeat ("TSENS", h);
  if (!perfMapChannel ()) { IOLog ("Y700CpuPerf: the SCMI channel could not be mapped; nothing sent\n"); thread_terminate (current_thread ()); return; }
  gChannel.io = {nullptr, perfShmRead, perfShmWrite, perfRing, nowUs, pauseUs};
  const uint32_t st = perfShmRead (nullptr, kChanStatus), hd = perfShmRead (nullptr, kHeader);
  IOLog ("Y700CpuPerf: SCMI tx channel @%#llx (read only so far): status %#x (%s%s), flags %#x, length %u, last header %#x\n", kShmemTx, st,
         st & kStatusFree ? "free" : "BUSY", st & kStatusError ? ", error" : "", perfShmRead (nullptr, kChanFlags), perfShmRead (nullptr, kLength), hd);
  bool boosting = false, over = true;
  unsigned mode = gArgs.mode;
  if (!(st & kStatusFree)) IOLog ("Y700CpuPerf: the channel is not free (a message of the boot stages in flight?); nothing sent\n");
  else if (discover ()) {
    if (mode == 2 && !h.valid) IOLog ("Y700CpuPerf: no CPU temperature: no boost (report only)\n");
    else if (mode == 2 && plan ()) over = false;
  }
  if (gChannel.lastError) IOLog ("Y700CpuPerf: SCMI channel given up after %d (%s)\n", gChannel.lastError, statusName (gChannel.lastError));
  Guard guard;
  guard.endDeci = int32_t (gArgs.hotC) * 10;
  const uint64_t startMs = uint64_t (gArgs.atS) * 1000;
  uint64_t boostAtMs = 0, lastLogMs = 0, lastChangeMs = 0;
  unsigned retries = 0;                                           // restore attempts left after a failed one (one per poll)
  uint64_t lastTryMs = 0;
  const char *endWhy = nullptr;
  for (uint64_t poll = 0;; ++poll) {
    const uint64_t ms = nowUs (nullptr) / 1000;
    h = readHeat ();
    if (!over && !boosting && ms >= startMs) {                    // the one start of the boost
      if (!h.valid || !guard.mayStart (h.hottest)) {
        char a[16];
        IOLog ("Y700CpuPerf: [%u ms] boost not started: hottest CPU sensor %s C (start only below %d C)\n", upMs (), h.valid ? deci (h.hottest, a) : "none",
               (guard.endDeci - kStartBelowEnd) / 10);
        over = true;
      } else {
        logHeat ("before the boost", h);
        bool any = false, unconfirmed = false;
        for (unsigned d = 0; d < kDomains; ++d) {
          if (gBoost[d] < 0) continue;
          if (d && (h = readHeat (), !h.valid || !guard.mayStart (h.hottest))) { logHeat ("domain 1 not raised", h); break; }   // again between domains
          // y700-cpu-perf-ramp=1: one level above the boot level now, the rest by the step-ups (one per kUpHoldMs while below 75 C)
          if (setLevel (d, gArgs.ramp ? gBoot[d] + 1 : gBoost[d], gArgs.ramp ? "boost (ramp)" : "boost")) any = true;
          else unconfirmed = true;
        }
        boosting = raised (); over = !boosting; boostAtMs = ms; lastChangeMs = nowUs (nullptr) / 1000;   // the dwell counts from the confirmation
        if (boosting && unconfirmed) endWhy = any ? "a boost level not confirmed" : "no boost level confirmed";
        if (any) IOLog ("Y700CpuPerf: [%u ms] boost on; guard: step down from %d C, up again after %llu s below %d C, end at %d C or after %u polls without "
                        "a reading%s\n", upMs (), (guard.endDeci - kStepBelowEnd) / 10, kUpHoldMs / 1000, (guard.endDeci - kUpBelowEnd) / 10, guard.endDeci / 10,
                        kBlindPolls, gArgs.secs ? "" : "; no time limit");
        if (any && gArgs.secs) IOLog ("Y700CpuPerf: boost time limit %u s\n", gArgs.secs);
      }
    }
    if (boosting && !endWhy && gChannel.lastError) endWhy = "an SCMI transport failure";   // recover (resync) and restore at once
    if (boosting && !endWhy) {
      const Act a = guard.update (h.valid, h.any, h.hottest, gArgs.secs && ms >= boostAtMs + uint64_t (gArgs.secs) * 1000);
      char t[16], w[16], why[48];
      if (a != Act::none) guard.calm = false;                    // the 2 s below 75 C start again after any warm poll
      if (a == Act::step) {                                       // every raised domain one level down; at the boot level the boost waits (no end)
        snprintf (why, sizeof why, "step down at %s C (%s)", deci (h.hottest, t), hotWhere (h, w));
        for (unsigned d = 0; d < kDomains && !endWhy; ++d) {
          if (gTarget[d] <= gBoot[d]) continue;
          if (!setLevel (d, gTarget[d] - 1, why)) endWhy = "a step down not confirmed";   // up to about 0.4 s: read again before the next
          lastChangeMs = nowUs (nullptr) / 1000;
          h = readHeat ();
          if (!endWhy && h.any && h.hottest >= guard.endDeci) endWhy = "the end temperature";
        }
      } else if (a != Act::none) {
        endWhy = a == Act::endHot ? "the end temperature" : a == Act::endBlind ? "no temperature reading" : "the time limit";
      } else if ((gTarget[0] < gBoost[0] || gTarget[1] < gBoost[1]) && guard.raiseDue (h.valid, h.hottest, ms, lastChangeMs)) {
        snprintf (why, sizeof why, "step up at %s C (%s)", deci (h.hottest, t), hotWhere (h, w));   // every domain below its boost level one up
        for (unsigned d = 0; d < kDomains && !endWhy; ++d) {
          if (gBoost[d] < 0 || gTarget[d] >= gBoost[d]) continue;
          if (!setLevel (d, gTarget[d] + 1, why)) endWhy = "a step up not confirmed";
          lastChangeMs = nowUs (nullptr) / 1000;
          h = readHeat ();
          if (h.any && h.hottest >= guard.endDeci) { endWhy = "the end temperature"; break; }
          if (!h.valid || h.hottest >= guard.endDeci - kUpBelowEnd) { guard.calm = false; break; }   // not calm any more: no second step up
        }
      }
    }
    if (boosting && endWhy) {                                     // the one end of the boost
      logHeat (endWhy, h);
      const bool ok = restore ("boost over");
      IOLog ("Y700CpuPerf: [%u ms] boost over (%s)%s\n", upMs (), endWhy, ok ? ", every domain at its boot level" : "; a domain could NOT be restored yet");
      boosting = false; over = true; retries = ok ? 0 : 20;
      lastTryMs = ms;
    } else if (raised () && over && (retries || ms >= lastTryMs + 10000)) {   // a restore that failed: every poll 20 times, then every 10 s
      lastTryMs = ms;
      if (restore ("restore again")) { IOLog ("Y700CpuPerf: [%u ms] every domain at its boot level now\n", upMs ()); retries = 0; }
      else if (retries && !--retries) IOLog ("Y700CpuPerf: [%u ms] a domain could NOT be restored to its boot level (20 more tries failed; again every 10 s)\n", upMs ());
    }
    if (ms >= lastLogMs + 10000 || poll == 0) {                   // every 10 s: temperatures and levels (after the guard's own work)
      lastLogMs = ms;
      logHeat (boosting ? "boost" : "status", h);
      if (!gChannel.lastError && gBoot[0] >= 0) logLevels (boosting ? "boost" : "status");
      IOLog ("Y700CpuPerf: SCMI: %u messages, %u failed, slowest %u us\n", gChannel.messages, gChannel.failures, gChannel.maxUs);
      if (gChannel.refused || perfShmRefusals ()) IOLog ("Y700CpuPerf: refused: %u by the gate, %u channel stores\n", gChannel.refused, perfShmRefusals ());
    }
    IOSleep (kPollMs);
  }
}

}   // namespace

static bool readPlace (Place *place)
{
  IORegistryEntry *chosen = IORegistryEntry::fromPath ("/chosen", gIODTPlane);
  if (!chosen) return false;
  OSData *data = OSDynamicCast (OSData, chosen->getProperty ("y700-cpuperf"));
  const bool ok = data && data->getLength () == sizeof (*place);
  if (ok) memcpy (place, data->getBytesNoCopy (), sizeof (*place));
  chosen->release ();
  return ok;
}

// 64 bits, so that a wide number cannot wrap into range before the checks; anything over 2^32 - 1 becomes a value every check refuses.
static uint32_t argU (const char *name, uint32_t fallback)
{
  uint64_t v = 0;
  if (!PE_parse_boot_argn (name, &v, sizeof (v))) return fallback;
  return v > 0xffffffffull ? 0xffffffffu : uint32_t (v);
}

bool Y700CpuPerf::start (IOService *provider)
{
  // A string, exactly "1" or "2" (Y700GpuProbe's rule): PE_parse_boot_argn would cut a wide number and take a bare name as 1.
  char mode[8] = "";
  if (!PE_parse_boot_arg_str ("y700-cpu-perf", mode, sizeof (mode)) || !mode[0] || !strcmp (mode, "0")) {
    IOLog ("Y700CpuPerf: y700-cpu-perf not set, nothing touched\n");
    return false;
  }
  if (strcmp (mode, "1") && strcmp (mode, "2")) {
    IOLog ("Y700CpuPerf: y700-cpu-perf=%s is not 1 (report) or 2 (boost); nothing touched\n", mode);
    return false;
  }
  // Checked unscaled (no product can wrap), into a local; published only once this start has won the one start of the boot.
  const Args args = {unsigned (mode[0] - '0'), {argU ("y700-cpu-perf-mhz0", 0), argU ("y700-cpu-perf-mhz1", 0)}, argU ("y700-cpu-perf-at", 0),
                     argU ("y700-cpu-perf-secs", 0), argU ("y700-cpu-perf-hot", kEndDeci / 10), argU ("y700-cpu-perf-ramp", 0)};
  for (unsigned d = 0; d < 2; ++d)
    if (args.mhz[d] && (args.mhz[d] < 300 || args.mhz[d] > kCeilingKhz[d] / 1000)) {
      IOLog ("Y700CpuPerf: y700-cpu-perf-mhz%u=%u refused: 300..%u; nothing touched\n", d, args.mhz[d], kCeilingKhz[d] / 1000);
      return false;
    }
  if (args.atS > 600 || args.secs > 86400 || args.ramp > 1 || args.hotC < unsigned (kMinEndDeci / 10) || args.hotC > unsigned (kEndDeci / 10)) {
    IOLog ("Y700CpuPerf: refused: y700-cpu-perf-at 0..600 (%u), -secs 0..86400 (%u), -hot %d..%d (%u), -ramp 0/1 (%u); nothing touched\n", args.atS,
           args.secs, kMinEndDeci / 10, kEndDeci / 10, args.hotC, args.ramp);
    return false;
  }
  Place place;
  if (!readPlace (&place)) {
    IOLog ("Y700CpuPerf: no SCMI hardware, skipped (no /chosen/y700-cpuperf in the device tree)\n");
    return false;
  }
  if (place.shmem != kShmemTx || place.doorbell != kMboxTx + kDoorbell || place.tsens0 != kTsens[0] || place.tsens1 != kTsens[1] ||
      place.masks != kMasks || place.flags) {
    IOLog ("Y700CpuPerf: no SCMI hardware, skipped (/chosen/y700-cpuperf shmem=%llx doorbell=%llx tsens=%llx,%llx is not this driver's SM8750 layout)\n",
           place.shmem, place.doorbell, place.tsens0, place.tsens1);
    return false;
  }
  uint64_t midr;
  __asm__ volatile ("mrs %0, midr_el1" : "=r" (midr));
  if (((midr >> 24) & 0xff) != 0x51) {
    IOLog ("Y700CpuPerf: no SCMI hardware, skipped (CPU implementer %#llx is not Qualcomm, MIDR %#llx)\n", (midr >> 24) & 0xff, midr);
    return false;
  }
  if (!OSCompareAndSwap (0, 1, &gStarted)) return false;
  gArgs = args;
  IOLog ("Y700CpuPerf: y700-cpu-perf=%u on SM8750 (MIDR %#llx), /chosen/y700-cpuperf matches; at %u s, time limit %u s, hot %u C, asked %u/%u MHz, ramp %u\n",
         gArgs.mode, midr, gArgs.atS, gArgs.secs, gArgs.hotC, gArgs.mhz[0], gArgs.mhz[1], gArgs.ramp);
  thread_t thread = nullptr;
  if (kernel_thread_start (perfThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate (thread);
  else IOLog ("Y700CpuPerf: no thread\n");
  return false;
}
