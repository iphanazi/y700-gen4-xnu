// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task W1): host test of reference A's persistent Data store ordering under a volatile device write cache and a reset at any
// point. It compiles reference A's PersistOverlay.h unchanged (onepluspad-2pro-macos@403128f:drivers/common/ramblock/PersistOverlay.h,
// included from the read-only checkout; tests/w1/overlay-crash.sh checks its SHA-256 first) and drives it the way NativeRamBlock does:
//   deferred   data written cached (no FUA), bits set in memory (markRangeDirty), syncDeferred at every flush
//              (NativeRamBlock.cpp:596-615 directMarkPresent/flushDirectStore, DirectConcurrent.h)
//   fua        data and bitmap written with FUA (writeRun over native_ufs_store_write, NativeUfs.cpp:1172-1176; DirectDisk.h:51-69)
//   broken     writeRun over cached writes: a bitmap bit can reach the medium before its page (a negative control: must fail)
// The medium model: a write lands in a cache; SYNCHRONIZE CACHE or FUA makes it durable; a reset keeps, for every block, either its
// durable content or one of the writes still in the cache for it (any of them: the device may have committed any prefix), chosen at
// random. The blank partition holds random garbage in the page slots and zeros in the header and bitmap blocks.
// The property checked after each reset, per page (what a disk with a volatile write cache promises, and so what APFS can rely on): every
// page reads either what it held at the last completed flush, or one of the values written to it after that flush. Seed pages read through
// clear bits. It is not "the whole disk as at the last flush": writes after the flush may survive in any combination.
#include "PersistOverlay.h"
#include <cstdio>
#include <cstdlib>
#include <map>
#include <cstring>
#include <random>
#include <set>
#include <vector>

namespace {
constexpr uint64_t kPages = 70000;                      // three bitmap blocks: runs cross a bitmap block boundary
struct Crash {};

uint64_t tagOf (const uint8_t *p, bool *uniform)
{
  uint64_t t;
  memcpy (&t, p, 8);
  *uniform = true;
  for (unsigned i = 8; i < persist::kBlock; i += 8) *uniform &= !memcmp (p, p + i, 8);
  return t;
}
void fill (uint8_t *p, uint64_t tag) { for (unsigned i = 0; i < persist::kBlock; i += 8) memcpy (p + i, &tag, 8); }

struct Medium {
  std::mt19937_64 &rng;
  std::map<uint64_t, uint64_t> durable;                 // block -> tag (whole-block patterns; header/bitmap blocks kept raw below)
  std::map<uint64_t, std::vector<uint8_t>> durableRaw;  // header and bitmap blocks: raw bytes
  std::vector<std::pair<uint64_t, std::vector<uint8_t>>> pending;
  long budget = -1;                                     // medium operations before the reset; -1: none
  uint64_t garbageSalt;
  explicit Medium (std::mt19937_64 &r) : rng (r), garbageSalt (r ()) {}
  uint64_t metaBlocks () const { return 1 + persist::bitmapBlocks (kPages); }
  void tick () { if (budget >= 0 && budget-- == 0) throw Crash {}; }
  void durableRead (uint64_t b, uint8_t *dst) const
  {
    if (b < metaBlocks ()) {
      auto it = durableRaw.find (b);
      if (it == durableRaw.end ()) memset (dst, 0, persist::kBlock); else memcpy (dst, it->second.data (), persist::kBlock);
      return;
    }
    auto it = durable.find (b);
    fill (dst, it == durable.end () ? (0xbad0000000000000ULL ^ (garbageSalt * (b + 1))) : it->second);
  }
  void durableWrite (uint64_t b, const uint8_t *src)
  {
    if (b < metaBlocks ()) { durableRaw[b].assign (src, src + persist::kBlock); return; }
    bool uniform;
    const uint64_t t = tagOf (src, &uniform);
    if (!uniform) { fprintf (stderr, "test bug: a non-uniform page written\n"); exit (2); }
    durable[b] = t;
  }
  bool read (uint64_t b, uint32_t n, void *dst)
  {
    for (uint32_t k = 0; k < n; ++k) {
      uint8_t *d = static_cast<uint8_t *> (dst) + uint64_t (k) * persist::kBlock;
      bool found = false;
      for (auto it = pending.rbegin (); it != pending.rend (); ++it)
        if (it->first == b + k) { memcpy (d, it->second.data (), persist::kBlock); found = true; break; }
      if (!found) durableRead (b + k, d);
    }
    return true;
  }
  bool write (uint64_t b, uint32_t n, const void *src, bool fua)
  {
    tick ();
    for (uint32_t k = 0; k < n; ++k) {
      const uint8_t *s = static_cast<const uint8_t *> (src) + uint64_t (k) * persist::kBlock;
      if (fua) {
        for (auto it = pending.begin (); it != pending.end ();) it = it->first == b + k ? pending.erase (it) : it + 1;
        durableWrite (b + k, s);
      } else {
        pending.emplace_back (b + k, std::vector<uint8_t> (s, s + persist::kBlock));
      }
    }
    return true;
  }
  bool sync ()
  {
    tick ();
    for (auto &p : pending) durableWrite (p.first, p.second.data ());
    pending.clear ();
    return true;
  }
  // The reset: per block, the durable content or any one of its cached writes.
  void reset ()
  {
    std::map<uint64_t, std::vector<const std::vector<uint8_t> *>> per;
    for (auto &p : pending) per[p.first].push_back (&p.second);
    for (auto &e : per) {
      const size_t pick = rng () % (e.second.size () + 1);
      if (pick) durableWrite (e.first, e.second[pick - 1]->data ());
    }
    pending.clear ();
  }
};

struct CachedOps { Medium *m; bool read (uint64_t b, uint32_t n, void *d) { return m->read (b, n, d); }
                   bool write (uint64_t b, uint32_t n, const void *s) { return m->write (b, n, s, false); } bool sync () { return m->sync (); } };
struct FuaOps { Medium *m; bool read (uint64_t b, uint32_t n, void *d) { return m->read (b, n, d); }
                bool write (uint64_t b, uint32_t n, const void *s) { return m->write (b, n, s, true); } bool sync () { return m->sync (); } };

enum class Mode { Deferred, Fua, Broken };

// One run: open a blank window, write and flush at random, reset after `budget` medium operations, reopen, check every page.
// Returns the number of pages that violate the property (0 is a pass); *opened: the store's set-up had completed before the reset.
uint64_t runOnce (Mode mode, uint64_t seedValue, bool *opened, bool *resumed)
{
  std::mt19937_64 rng (seedValue);
  Medium m (rng);
  const uint64_t windowOps = 400 + rng () % 4000;
  m.budget = long (rng () % windowOps);
  std::vector<uint64_t> seed (kPages);                  // page -> tag of the seed's nonzero pages (0: a zero page)
  for (unsigned k = 0; k < 2000; ++k) seed[rng () % kPages] = 0x5eed000000000000ULL | rng () % 0xffffffffffULL;
  uint8_t digest[32];
  for (auto &b : digest) b = uint8_t (rng ());
  auto seedTag = [&](uint64_t i) { return seed[i]; };
  std::vector<uint64_t> flushed (seed), now (seed);
  std::vector<std::set<uint64_t>> since (kPages);
  std::vector<uint64_t> touched;                         // pages written since the last completed flush
  std::vector<uint8_t> bits (persist::bitmapBlocks (kPages) * persist::kBlock), dirty (persist::dirtyBitmapBytes (kPages));
  persist::Overlay ov;
  ov.setDirtyBitmap (dirty.data ());
  CachedOps cached { &m };
  FuaOps fua { &m };
  std::vector<uint8_t> buf (8 * persist::kBlock);
  uint64_t next = 1;
  *opened = false;
  try {
    // The set-up writes through StoreOps::write, which is native_ufs_store_write (FUA), in every mode (NativeRamBlock.cpp:661-666, 768).
    const persist::Open r = mode == Mode::Broken ? ov.open (cached, kPages, digest, false, bits.data ()) : ov.open (fua, kPages, digest, false, bits.data ());
    if (r != persist::Open::Fresh) { fprintf (stderr, "blank window did not open Fresh\n"); exit (2); }
    *opened = true;
    for (;;) {
      if (rng () % 10) {                                   // a write of 1..8 pages
        const uint32_t n = 1 + rng () % 8;
        const uint64_t i = rng () % (kPages - n + 1);      // the last page too
        for (uint32_t k = 0; k < n; ++k) { const uint64_t t = (next++ << 8) | 0x77; fill (buf.data () + uint64_t (k) * persist::kBlock, t); now[i + k] = t; if (since[i + k].empty ()) touched.push_back (i + k); since[i + k].insert (t); }
        bool ok;
        if (mode == Mode::Deferred) ok = cached.write (persist::pageBlock (kPages, i), n, buf.data ()) && ov.markRangeDirty (i, n);
        else if (mode == Mode::Fua) ok = ov.writeRun (fua, i, n, buf.data ());
        else ok = ov.writeRun (cached, i, n, buf.data ());
        if (!ok) { fprintf (stderr, "write refused\n"); exit (2); }
      } else {                                             // a flush (APFS's DKIOCSYNCHRONIZE -> NativeRamBlock doSynchronizeCache)
        const bool ok = mode == Mode::Fua ? fua.sync () : mode == Mode::Deferred ? ov.syncDeferred (cached) : cached.sync ();
        if (!ok) { fprintf (stderr, "flush failed\n"); exit (2); }
        for (uint64_t i : touched) { flushed[i] = now[i]; since[i].clear (); }
        touched.clear ();
      }
    }
  } catch (Crash &) {
  }
  m.reset ();
  m.budget = -1;
  // The next boot: open read-only (a probe; it writes nothing) and read every page as DirectDisk.h does.
  persist::Overlay again;
  std::vector<uint8_t> bits2 (bits.size ());
  const persist::Open r = again.open (cached, kPages, digest, true, bits2.data ());
  *resumed = r == persist::Open::Resumed;
  if (*opened && !*resumed) return kPages;                   // a store that was made must be found again
  uint64_t bad = 0;
  std::vector<uint8_t> page (persist::kBlock);
  for (uint64_t i = 0; i < kPages; ++i) {
    uint64_t v = seedTag (i);
    if (*resumed && again.has (i)) {
      bool uniform;
      m.read (persist::pageBlock (kPages, i), 1, page.data ());
      v = tagOf (page.data (), &uniform);
      if (!uniform) { ++bad; continue; }
    }
    if (v != flushed[i] && !since[i].count (v)) ++bad;
  }
  return bad;
}
}

int main (int argc, char **argv)
{
  const unsigned runs = argc > 1 ? unsigned (strtoul (argv[1], nullptr, 10)) : 3000;
  int status = 0;
  for (Mode mode : { Mode::Deferred, Mode::Fua, Mode::Broken }) {
    const char *name = mode == Mode::Deferred ? "deferred" : mode == Mode::Fua ? "fua" : "broken";
    uint64_t failedRuns = 0, badPages = 0, opened = 0, resumed = 0;
    for (unsigned k = 0; k < runs; ++k) {
      bool o, r;
      const uint64_t bad = runOnce (mode, 0x9e3779b97f4a7c15ULL * (k + 1) + unsigned (mode), &o, &r);
      opened += o; resumed += r;
      if (bad) { ++failedRuns; badPages += bad; }
    }
    const bool expectFail = mode == Mode::Broken;
    const bool pass = expectFail ? failedRuns > 0 : failedRuns == 0;
    printf ("%-8s %u runs (%llu with the store made before the reset, %llu resumed after it): %llu runs with violations, %llu bad pages -> %s\n",
            name, runs, (unsigned long long) opened, (unsigned long long) resumed, (unsigned long long) failedRuns, (unsigned long long) badPages,
            pass ? (expectFail ? "PASS (the negative control is caught)" : "PASS") : "FAIL");
    if (!pass) status = 1;
  }
  return status;
}
