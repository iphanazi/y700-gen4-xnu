// SPDX-License-Identifier: BSD-2-Clause-Patent
// Task C1: host test of Y700CpuPerf's pure parts (drivers/Y700CpuPerf/compile.py builds and runs it before every driver build).
//   - Gate: exactly the write list's messages pass; LEVEL_SET only after allowSet, only for its keys and domains 0/1.
//   - Channel against a model of the CPUCP firmware (SCMI perf 4.0, level indexing, two domains like K90's/piano's NCC0/NCC1, DESCRIBE_LEVELS
//     paged 4 at a time): discovery, LEVEL_GET/SET, every store at an offset perfShmWrite admits, a refused message stores nothing and does not
//     ring, a transport failure is sticky and stores nothing afterwards.
//   - boostIndex (ceiling, sustained, boot level), tsensDecode (the three-read rule), Guard (step, end, blind, time, start).
#include <cstdio>
#include <cstring>
#include <set>
#include <vector>
#include "../Y700Scmi.h"
#include "../Y700CpuPerfHw.h"

using namespace y700scmi;
using namespace y700perf;

static unsigned gPass, gFail;
#define CHECK(c) do { if (c) ++gPass; else { ++gFail; std::printf ("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

// ------------------------------------------------------------------------------------------------------------- the firmware model
struct Fw {
  uint32_t shm[kShmemBytes / 4] = {};
  std::vector<uint32_t> table[2];
  uint32_t sustainedKhz[2] = {3532800, 4089600};
  uint32_t current[2] = {8, 0};          // level index: ABL left domain 0 at 1996.8 MHz, domain 1 at its slowest
  unsigned writes = 0, rings = 0, sets = 0;
  std::set<uint32_t> offsets;
  bool dead = false;                     // never answers and never frees the channel after the next ring
  bool stuckBusy = false;                // the channel is not free from the start
  bool v3 = false;                       // protocol 3.0: no indicative frequency
  int dupKey = -1;                       // this level of domain 0 reports level 0's key
  bool badPage = false;                  // the second page of domain 0 is malformed
  uint32_t badLength = 0;                // a reply length to give instead of the right one
  unsigned hangAfter = ~0u;              // stop answering after this many rings (then free the channel again on unhang())
  Fw ()
  {
    table[0] = {384000, 556800, 748800, 960000, 1152000, 1324800, 1555200, 1785600, 1996800, 2227200, 2400000, 2592000, 2803200, 2995200, 3302400, 3532800};
    table[1] = {1017600, 1209600, 1401600, 1689600, 1958400, 2246400, 2438400, 2649600, 2899200, 3072000, 3283200, 3513600, 3840000, 3955200, 4089600, 4320000};
    shm[kChanStatus / 4] = kStatusFree;
  }
  void answer (int32_t status, const std::vector<uint32_t> &words)
  {
    shm[kPayload / 4] = uint32_t (status);
    for (size_t i = 0; i < words.size (); ++i) shm[kPayload / 4 + 1 + i] = words[i];
    shm[kLength / 4] = uint32_t (8 + 4 * words.size ());
    shm[kChanStatus / 4] = kStatusFree;
  }
  void serve ()
  {
    ++rings;
    if (dead || rings > hangAfter) return;
    const uint32_t h = shm[kHeader / 4], msg = h & 0xff, proto = (h >> 10) & 0xff;
    const uint32_t *p = &shm[kPayload / 4];
    if (proto != kProtocolPerf) return answer (-1, {});
    switch (msg) {
      case kVersion: return answer (0, {v3 ? 0x30000u : 0x40000u});
      case kAttributes: return answer (0, {2});
      case kDomainAttributes: {
        if (p[0] > 1) return answer (-4, {});
        const char *name = p[0] ? "NCC1" : "NCC0";
        uint32_t n0 = 0;
        std::memcpy (&n0, name, 4);
        return answer (0, {kDomSetLevel | kDomLevelIndexing | (1u << 27), 1000, sustainedKhz[p[0]], p[0] ? 14u : 15u, n0, 0, 0, 0});
      }
      case kDescribeLevels: {
        if (p[0] > 1) return answer (-4, {});
        const auto &t = table[p[0]];
        std::vector<uint32_t> w;
        const uint32_t from = p[1], n = from < t.size () ? std::min<uint32_t> (4, uint32_t (t.size ()) - from) : 0;
        w.push_back (n | (uint32_t (t.size ()) - from - n) << 16);
        for (uint32_t i = from; i < from + n; ++i) {
          w.push_back (v3 ? t[i] / 1000 : i + 1); w.push_back (100); w.push_back (30);
          if (!v3) { w.push_back (t[i]); w.push_back (p[0] == 0 && int (i) == dupKey ? 0 : i); }
        }
        if (badPage && p[0] == 0 && from) w.resize (3);
        answer (0, w);
        if (badLength) shm[kLength / 4] = badLength;
        return;
      }
      case kLevelGet: return p[0] > 1 ? answer (-4, {}) : answer (0, {current[p[0]]});
      case kLevelSet:
        if (p[0] > 1 || p[1] >= table[p[0]].size ()) return answer (-5, {});
        current[p[0]] = p[1]; ++sets;
        return answer (0, {});
    }
    answer (-1, {});
  }
};

struct Clock { uint64_t us = 0; };
static Fw *gFw;
static Clock gClock;
static uint32_t rd (void *, uint32_t o) { return gFw->shm[o / 4]; }
static void wr (void *, uint32_t o, uint32_t v)
{
  ++gFw->writes; gFw->offsets.insert (o); gFw->shm[o / 4] = v;
  if (gFw->stuckBusy && o == kChanStatus) gFw->shm[o / 4] = 0;
}
static void ring (void *) { gFw->serve (); }
static uint64_t now (void *) { return gClock.us; }
static void pause (void *, uint32_t us) { gClock.us += us; }

static Channel channel (Fw &fw)
{
  gFw = &fw;
  Channel ch;
  ch.io = {nullptr, rd, wr, ring, now, pause};
  return ch;
}

// ------------------------------------------------------------------------------------------------------------- tests
static void testGate ()
{
  Gate g;
  const uint32_t in[4] = {0, 0, 0, 0}, d2[2] = {2, 0}, d1[2] = {1, 31}, d1x[2] = {1, 32};
  unsigned admitted = 0;
  for (unsigned proto = 0; proto < 256; ++proto)
    for (unsigned msg = 0; msg < 256; ++msg)
      for (unsigned w = 0; w <= 3; ++w)
        if (g.admits (uint8_t (proto), uint8_t (msg), in, w)) {
          ++admitted;
          CHECK (proto == kProtocolPerf);
          CHECK ((msg == kVersion && w == 0) || (msg == kAttributes && w == 0) || (msg == kDomainAttributes && w == 1) || (msg == kLevelGet && w == 1) ||
                 (msg == kDescribeLevels && w == 2));
        }
  CHECK (admitted == 5);
  CHECK (!g.admits (kProtocolPerf, kLevelSet, in, 2));                       // closed until allowSet
  CHECK (!g.admits (kProtocolPerf, kDomainAttributes, d2, 1));                // domain 2
  CHECK (!g.admits (kProtocolPerf, kDescribeLevels, d2, 2));
  CHECK (g.admits (kProtocolPerf, kDescribeLevels, d1, 2));
  CHECK (!g.admits (kProtocolPerf, kDescribeLevels, d1x, 2));
  CHECK (!g.admits (kProtocolPerf, kVersion, nullptr, 1));
  for (unsigned msg : {0x2u, 0x5u, 0x6u, 0x9u, 0xau, 0xbu, 0x10u})                // message attributes, limits set/get, notify, fast channels
    for (unsigned w = 0; w <= 3; ++w) CHECK (!g.admits (kProtocolPerf, uint8_t (msg), in, w));
  const uint32_t keys[3] = {8, 9, 10};
  g.allowSet (0, keys, 3);
  for (uint32_t d = 0; d < 4; ++d)
    for (uint32_t k = 0; k < 64; ++k) {
      const uint32_t m[2] = {d, k};
      CHECK (g.admits (kProtocolPerf, kLevelSet, m, 2) == (d == 0 && k >= 8 && k <= 10));
      CHECK (!g.admits (kProtocolPerf, kLevelSet, m, 1));
      CHECK (!g.admits (kProtocolPerf, kLevelSet, m, 3));
      CHECK (!g.admits (0x14, kLevelSet, m, 2));
    }
}

static void testChannel ()
{
  Fw fw;
  Channel ch = channel (fw);
  Protocol p{};
  CHECK (queryProtocol (ch, p) == 0 && p.version == 0x40000 && p.domains == 2);
  Domain d[2];
  for (unsigned i = 0; i < 2; ++i) {
    CHECK (describeDomain (ch, p.version, i, d[i]) == 0);
    CHECK (d[i].count == 16 && d[i].indexing && d[i].canSet);
    CHECK (std::strcmp (d[i].name, i ? "NCC1" : "NCC0") == 0);
    for (unsigned l = 0; l < 16; ++l) CHECK (d[i].levels[l].khz == fw.table[i][l] && d[i].levels[l].key == l);
  }
  CHECK (d[0].sustained == 15 && d[1].sustained == 14);
  int boot[2];
  CHECK (levelGet (ch, d[0], 0, boot[0]) == 0 && boot[0] == 8);
  CHECK (levelGet (ch, d[1], 1, boot[1]) == 0 && boot[1] == 0);
  // the boost levels of this build
  LevelInfo li[2][kMaxLevels];
  for (unsigned i = 0; i < 2; ++i) for (unsigned l = 0; l < d[i].count; ++l) li[i][l].khz = d[i].levels[l].khz;
  const int b0 = boostIndex (li[0], d[0].count, d[0].sustained, boot[0], kCeilingKhz[0], kCeilingKhz[0]);
  const int b1 = boostIndex (li[1], d[1].count, d[1].sustained, boot[1], kCeilingKhz[1], kCeilingKhz[1]);
  CHECK (b0 == 13 && d[0].levels[b0].khz == 2995200);
  CHECK (b1 == 10 && d[1].levels[b1].khz == 3283200);
  // refused before the gate opens: nothing stored, nothing rung
  unsigned w = fw.writes, r = fw.rings;
  CHECK (levelSet (ch, d[0], 0, unsigned (b0)) == kErrGate && fw.writes == w && fw.rings == r && fw.current[0] == 8);
  uint32_t keys[kMaxLevels];
  unsigned n = 0;
  for (int l = boot[0]; l <= b0; ++l) keys[n++] = d[0].levels[l].key;
  ch.gate.allowSet (0, keys, n);
  CHECK (levelSet (ch, d[0], 0, unsigned (b0)) == 0 && fw.current[0] == 13);
  int back = -1;
  CHECK (levelGet (ch, d[0], 0, back) == 0 && back == 13);
  w = fw.writes; r = fw.rings;
  CHECK (levelSet (ch, d[0], 0, 14) == kErrGate && fw.writes == w && fw.rings == r);   // above the boost level
  CHECK (levelSet (ch, d[1], 1, unsigned (b1)) == kErrGate && fw.writes == w);         // domain 1 not opened
  CHECK (levelSet (ch, d[0], 0, 7) == kErrGate);                                       // below the boot level
  CHECK (levelSet (ch, d[0], 0, unsigned (boot[0])) == 0 && fw.current[0] == 8);        // back to boot
  for (uint32_t o : fw.offsets) CHECK (o == kChanStatus || o == kChanFlags || o == kLength || o == kHeader || o == kPayload || o == kPayload + 4);
  CHECK (fw.offsets.count (kPayload + 4) == 1);
  CHECK (ch.refused == 4 && ch.lastError == 0);
}

static void testFailures ()
{
  {
    Fw fw; fw.dead = true;
    Channel ch = channel (fw);
    Protocol p{};
    CHECK (queryProtocol (ch, p) == kErrTimeout && ch.lastError == kErrTimeout);
    const unsigned w = fw.writes, r = fw.rings;
    CHECK (queryProtocol (ch, p) == kErrDead && fw.writes == w && fw.rings == r);
  }
  {
    Fw fw; fw.shm[kChanStatus / 4] = 0;                  // busy from the start: never written
    Channel ch = channel (fw);
    Protocol p{};
    CHECK (queryProtocol (ch, p) == kErrBusy && fw.writes == 0 && fw.rings == 0);
  }
}

static void testTables ()
{
  Protocol p{};
  Domain d;
  { Fw fw; fw.v3 = true; Channel ch = channel (fw);
    CHECK (queryProtocol (ch, p) == 0 && describeDomain (ch, p.version, 0, d) == 0 && !d.exactKhz); }   // no frequencies: plan() leaves it alone
  { Fw fw; Channel ch = channel (fw);
    CHECK (queryProtocol (ch, p) == 0 && describeDomain (ch, p.version, 0, d) == 0 && d.exactKhz); }
  { Fw fw; fw.dupKey = 9; Channel ch = channel (fw);
    CHECK (queryProtocol (ch, p) == 0 && describeDomain (ch, p.version, 0, d) == kErrShort); }
  { Fw fw; fw.badPage = true; Channel ch = channel (fw);
    CHECK (queryProtocol (ch, p) == 0 && describeDomain (ch, p.version, 0, d) == kErrShort); }
  { Fw fw; fw.table[0].resize (40, 0); for (unsigned i = 16; i < 40; ++i) fw.table[0][i] = 4000000 + i;   // more than kMaxLevels
    Channel ch = channel (fw);
    CHECK (queryProtocol (ch, p) == 0 && describeDomain (ch, p.version, 0, d) == kErrShort); }
  for (uint32_t bad : {4u, 9u, 490u, 0x1000u}) {               // reply lengths outside 8..488 or not whole words
    Fw fw; Channel ch = channel (fw);
    CHECK (queryProtocol (ch, p) == 0);
    fw.badLength = bad;
    CHECK (describeDomain (ch, p.version, 0, d) == kErrShort);
  }
}

// A LEVEL_SET whose answer never comes (the firmware may have applied it): the channel is given up, then resync() lets the restore through
// once the channel shows free again; never more than kMaxResyncs times.
static void testResync ()
{
  Fw fw; Channel ch = channel (fw);
  Protocol p{}; Domain d;
  CHECK (queryProtocol (ch, p) == 0 && describeDomain (ch, p.version, 0, d) == 0);
  const uint32_t keys[2] = {8, 13};
  ch.gate.allowSet (0, keys, 2);
  fw.hangAfter = fw.rings;
  CHECK (levelSet (ch, d, 0, 13) == kErrTimeout && ch.lastError == kErrTimeout);
  CHECK (levelSet (ch, d, 0, 8) == kErrDead);
  CHECK (!ch.resync (1000));                                  // still not free
  fw.hangAfter = ~0u; fw.shm[kChanStatus / 4] = kStatusFree;  // the firmware finishes
  CHECK (ch.resync (1000) && ch.lastError == 0);
  CHECK (levelSet (ch, d, 0, 8) == 0 && fw.current[0] == 8);
  for (unsigned i = 1; i < Channel::kMaxResyncs; ++i) { ch.lastError = kErrTimeout; CHECK (ch.resync (1000)); }
  ch.lastError = kErrTimeout;
  CHECK (!ch.resync (1000) && ch.resyncs == Channel::kMaxResyncs);
}

static void testPure ()
{
  LevelInfo l[5] = {{1000000}, {2000000}, {3000000}, {3400000}, {3600000}};
  CHECK (boostIndex (l, 5, 4, 0, 3000000, 3000000) == 2);
  CHECK (boostIndex (l, 5, 4, 0, 3500000, 3000000) == 2);    // asked above the ceiling: the ceiling
  CHECK (boostIndex (l, 5, 4, 0, 2500000, 3000000) == 1);
  CHECK (boostIndex (l, 5, 1, 0, 3000000, 3000000) == 1);    // never above sustained
  CHECK (boostIndex (l, 5, 4, 2, 3000000, 3000000) == -1);   // boot already there: left alone
  CHECK (boostIndex (l, 5, 4, 3, 3000000, 3000000) == -1);   // boot above the ceiling: left alone, never lowered
  CHECK (boostIndex (l, 5, 4, 0, 900000, 3000000) == -1);
  int32_t t;
  uint32_t r1[3] = {kValid | 452, 0, 0};
  CHECK (tsensDecode (r1, 1, t) && t == 452);
  uint32_t r2[3] = {0x123, 0x123, 0x555};                     // equal reads without VALID: not a reading (stricter than Linux)
  CHECK (!tsensDecode (r2, 3, t));
  uint32_t r3[3] = {0, 0, 0};                                 // a dead sensor's zeros are not 0 C
  CHECK (!tsensDecode (r3, 3, t));
  uint32_t r8[3] = {0x100, 0x200, kValid | 0x210};            // VALID on the third read
  CHECK (tsensDecode (r8, 3, t) && t == 0x210);
  uint32_t r4[3] = {0x100, 0x200, 0x300};
  CHECK (!tsensDecode (r4, 3, t));
  uint32_t r5[3] = {kValid | 0xfec, 0, 0};                    // -2.0 C
  CHECK (tsensDecode (r5, 1, t) && t == -20);
  uint32_t r6[3] = {kValid | 0x7ff, 0, 0};                    // 204.7 C: implausible
  CHECK (!tsensDecode (r6, 1, t));
  uint32_t r7[3] = {0x100, 0x100, 0};                         // fewer than three reads without VALID: none
  CHECK (!tsensDecode (r7, 2, t));
  Guard g;
  CHECK (g.mayStart (799) && !g.mayStart (800));
  CHECK (g.update (true, true, 849, false) == Act::none);
  CHECK (g.update (true, true, 850, false) == Act::step);
  CHECK (g.update (true, true, 899, false) == Act::step);
  CHECK (g.update (true, true, 900, false) == Act::endHot);
  CHECK (g.update (true, true, 700, true) == Act::endTime);
  CHECK (g.update (true, true, 950, true) == Act::endHot);
  for (unsigned i = 1; i < kBlindPolls; ++i) CHECK (g.update (false, false, 0, false) == Act::none);
  CHECK (g.update (false, false, 0, false) == Act::endBlind);
  CHECK (g.update (true, true, 700, false) == Act::none && g.blind == 0);
  CHECK (g.update (false, true, 905, false) == Act::endHot);  // one cluster blind, the other hot: the end
  CHECK (g.update (false, true, 860, false) == Act::step);    // ... or a step
  Guard b;                                                    // one controller blind for good: blind after kBlindPolls, though the other reads
  for (unsigned i = 1; i < kBlindPolls; ++i) CHECK (b.update (false, true, 500, false) == Act::none);
  CHECK (b.update (false, true, 500, false) == Act::endBlind);
  Guard e;                                                    // the time limit while blind
  CHECK (e.update (false, false, 0, true) == Act::endTime);
  Guard u;                                                    // step up: 2 s below 75 C, counted from the last change, both clusters reading
  CHECK (!u.raiseDue (true, 740, 1000, 0));                   // calm from 1000 ms
  CHECK (!u.raiseDue (true, 740, 2999, 0) && u.raiseDue (true, 740, 3000, 0));
  CHECK (!u.raiseDue (true, 740, 3500, 3000) && u.raiseDue (true, 740, 5000, 3000));   // a change at 3000 restarts the count
  CHECK (!u.raiseDue (true, 750, 9000, 3000));                // 75.0 C: not calm, the count starts again
  CHECK (!u.raiseDue (true, 700, 9100, 3000) && !u.raiseDue (true, 700, 11099, 3000) && u.raiseDue (true, 700, 11100, 3000));
  CHECK (!u.raiseDue (false, 500, 20000, 3000));              // one cluster blind: no step up, and calm starts over
  CHECK (!u.raiseDue (true, 500, 21000, 3000) && u.raiseDue (true, 500, 23000, 3000));
  Guard u2; u2.endDeci = 800;                                 // y700-cpu-perf-hot=80: up only below 65 C
  CHECK (!u2.raiseDue (true, 650, 0, 0) && !u2.raiseDue (true, 649, 1000, 0) && u2.raiseDue (true, 649, 3000, 0));
  Guard h; h.endDeci = 700;
  CHECK (h.update (true, true, 650, false) == Act::step && h.update (true, true, 700, false) == Act::endHot && !h.mayStart (600) && h.mayStart (599));
}

int main ()
{
  testGate ();
  testChannel ();
  testFailures ();
  testTables ();
  testResync ();
  testPure ();
  std::printf ("%s scmi_test: %u checks passed, %u failed\n", gFail ? "FAIL" : "ok  ", gPass, gFail);
  return gFail ? 1 : 0;
}
