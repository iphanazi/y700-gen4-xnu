// SPDX-License-Identifier: BSD-2-Clause-Patent
// display_host.cpp: task D1 (docs/status/d1.md), the copy display's dirty segments, stats histogram and row bands on a host. Built by
// tests/display-host.sh from the patched NativeGopDisplay folder (reference A's sources with drivers/NativeGopDisplay.patch applied):
//   c++ -std=c++17 -O2 -I <patched>/NativeGopDisplay tests/display_host.cpp
// Checks: a panel kept by writeRowDirty always equals the composed rows (random small changes, full-screen changes, a pixel at every
// position of a segment, a forgotten cursor rectangle, cut-short passes); what it writes is no more than what changed (by segment);
// the hash differs for every single-pixel change tried; percentiles by nearest rank; the bands cover every row exactly once.
#include "Y700Display.h"
#include "CopyRows.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

static int failures;
#define CHECK(c, ...) do { if (!(c)) { failures++; std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

static uint64_t rng = 0x243f6a8885a308d3ull;
static uint32_t next32() { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return uint32_t(rng >> 11); }

struct Panel {
  uint32_t w, h, segs;
  std::vector<uint32_t> fb, src;
  std::vector<uint64_t> table;
  uint64_t written = 0;
  Panel(uint32_t w_, uint32_t h_) : w(w_), h(h_), segs(y700disp::segments(w_)), fb(size_t(w_) * h_), src(size_t(w_) * h_), table(size_t(segs) * h_) {}
  // One whole composition, rows [y0, y1) (a cut pass stops early), force: mode 2
  void pass(bool force, uint32_t y0 = 0, uint32_t y1 = ~0u) {
    if (y1 > h) y1 = h;
    for (uint32_t y = y0; y < y1; y++) {
      uint32_t *row = &fb[size_t(y) * w];
      auto store = [&](uint64_t at, const uint32_t *from, uint64_t bytes) {
        CHECK(at % 4 == 0 && bytes % 4 == 0 && at + bytes <= uint64_t(w) * 4, "store out of the row: %llu+%llu", (unsigned long long)at, (unsigned long long)bytes);
        std::memcpy(reinterpret_cast<uint8_t *>(row) + at, from, bytes);
      };
      written += y700disp::writeRowDirty(&src[size_t(y) * w], &table[size_t(y) * segs], w, force, store);
    }
  }
  bool same() const { return fb == src; }
};

static void testPanel(uint32_t w, uint32_t h)
{
  Panel p(w, h);
  for (auto &v : p.src) v = next32();
  for (auto &v : p.fb) v = next32();   // whatever the boot left on the screen: a zero table writes everything
  p.pass(false);
  CHECK(p.same(), "%ux%u: the first pass (zero table) did not write the whole panel", w, h);
  CHECK(p.written == uint64_t(w) * h * 4, "%ux%u: first pass wrote %llu", w, h, (unsigned long long)p.written);
  // nothing changed: nothing written
  p.written = 0;
  p.pass(false);
  CHECK(p.written == 0, "%ux%u: an unchanged picture wrote %llu bytes", w, h, (unsigned long long)p.written);
  // a single pixel at every x of a few rows: exactly its segment written, the panel equal
  for (uint32_t x = 0; x < w; x++) {
    const uint32_t y = (x * 7) % h;
    p.src[size_t(y) * w + x] ^= 1u << (x % 32);
    p.written = 0;
    p.pass(false);
    const uint32_t s = x / y700disp::kSegment, n = (s + 1) * y700disp::kSegment > w ? w - s * y700disp::kSegment : y700disp::kSegment;
    CHECK(p.same(), "%ux%u: pixel (%u,%u) changed, the panel differs", w, h, x, y);
    CHECK(p.written == uint64_t(n) * 4, "%ux%u: pixel (%u,%u): wrote %llu, expected one segment %u", w, h, x, y, (unsigned long long)p.written, n * 4);
  }
  // random sparse changes, several rounds
  for (int round = 0; round < 50; round++) {
    const int k = next32() % 40;
    for (int i = 0; i < k; i++) p.src[next32() % p.src.size()] = next32();
    p.pass(false);
    CHECK(p.same(), "%ux%u: round %d: the panel differs after %d changes", w, h, round, k);
  }
  // a full-screen change (every pixel's lowest bit, as the bench): everything written
  for (auto &v : p.src) v ^= 1;
  p.written = 0;
  p.pass(false);
  CHECK(p.same() && p.written == uint64_t(w) * h * 4, "%ux%u: a full-screen change wrote %llu", w, h, (unsigned long long)p.written);
  // a cut pass: rows below the cut keep the old picture and their old hashes; the next pass completes it
  for (auto &v : p.src) v = next32();
  p.pass(false, 0, h / 3);
  p.pass(false);
  CHECK(p.same(), "%ux%u: after a cut pass and a whole one the panel differs", w, h);
  // something else wrote the panel (a cursor rectangle) and forgot its segments: the next pass restores it
  for (uint32_t y = h / 4; y < h / 4 + 20 && y < h; y++) {
    for (uint32_t x = 100; x < 228 && x < w; x++) p.fb[size_t(y) * w + x] = 0xdeadbeef;
    y700disp::forgetSegments(&p.table[size_t(y) * p.segs], 100, 228, w);
  }
  p.pass(false);
  CHECK(p.same(), "%ux%u: a forgotten cursor rectangle was not rewritten", w, h);
  // the forced pass writes everything
  p.written = 0;
  p.pass(true);
  CHECK(p.same() && p.written == uint64_t(w) * h * 4, "%ux%u: the forced pass wrote %llu", w, h, (unsigned long long)p.written);
}

static void testHash()
{
  std::vector<uint32_t> a(1904);
  for (auto &v : a) v = next32();
  for (uint32_t n : {1u, 2u, 3u, 7u, 8u, 9u, 112u, 256u}) {
    const uint64_t h0 = y700disp::spanHash(a.data(), n);
    CHECK(h0 != 0, "hash 0");
    for (uint32_t i = 0; i < n; i++)
      for (uint32_t bit = 0; bit < 32; bit++) {
        a[i] ^= 1u << bit;
        CHECK(y700disp::spanHash(a.data(), n) != h0, "n %u: flipping bit %u of pixel %u kept the hash", n, bit, i);
        a[i] ^= 1u << bit;
      }
  }
  std::vector<uint32_t> zero(256, 0);
  CHECK(y700disp::spanHash(zero.data(), 256) != y700disp::spanHash(zero.data(), 255), "lengths collide");
}

static void testHistogram()
{
  y700disp::Histogram h;
  h.reset();
  CHECK(h.percentileMs(50) == 0 && h.percentileMs(95) == 0, "empty");
  for (int i = 1; i <= 100; i++) h.add(uint64_t(i) * 1000 + 500);   // 1.5 .. 100.5 ms
  CHECK(h.percentileMs(50) == 50, "p50 %llu", (unsigned long long)h.percentileMs(50));
  CHECK(h.percentileMs(95) == 95, "p95 %llu", (unsigned long long)h.percentileMs(95));
  CHECK(h.percentileMs(100) == 100 && h.maxUs == 100500, "max");
  h.reset();
  h.add(900000);   // 900 ms: the overflow bucket answers the maximum
  h.add(1000);
  CHECK(h.percentileMs(95) == 900, "overflow p95 %llu", (unsigned long long)h.percentileMs(95));
  CHECK(h.percentileMs(50) == 1, "p50 of two %llu", (unsigned long long)h.percentileMs(50));
  y700disp::Window w;
  w.reset(42);
  CHECK(w.startAbs == 42 && w.frames == 0 && w.hist.n == 0, "window reset");
}

static void testBands()
{
  for (int32_t rows : {1, 2, 5, 6, 7, 600, 3040}) {
    for (unsigned workers = 1; workers <= 6; workers++) {
      std::vector<int> hit(size_t(rows), 0);
      const unsigned n = gopcopy::sliceCount(0, rows, workers);
      for (unsigned i = 0; i < n; i++) {
        const auto s = gopcopy::sliceAt(0, rows, workers, i);
        for (int32_t y = s.y0; y < s.y1; y++) hit[size_t(y)]++;
      }
      bool once = true;
      for (int v : hit) once = once && v == 1;
      CHECK(once, "%d rows, %u workers: a row composed twice or never", rows, workers);
    }
  }
}

// y700-dmt's gate on the jobs the driver makes (GopCompose.h Job, mergeJobs)
static void testGate()
{
  using y700disp::parallelAllowed;
  CHECK(parallelAllowed(true, true, false, true), "a held frame, all retired");
  CHECK(parallelAllowed(true, true, true, true), "no hold open, the fence retired: the usual case");
  CHECK(!parallelAllowed(false, true, true, true), "the hold did not answer (before desk7h): the striping case");
  CHECK(!parallelAllowed(true, false, true, true), "not covered");
  CHECK(!parallelAllowed(true, true, true, false), "the job's own fence has not passed");
  gopcompose::Job older, newer;
  older.kind = newer.kind = gopcompose::Job::kFull;
  older.holdKnown = true; older.holdWatermark = 7;
  gopcompose::Job m = gopcompose::mergeJobs(older, newer);   // the newer one's hold snapshot failed
  CHECK(m.holdWatermark == 7 && !m.holdKnown, "an older watermark vouched for a newer frame");
  newer.holdKnown = true; newer.fenced = true; newer.fence = 9;
  m = gopcompose::mergeJobs(older, newer);
  CHECK(m.holdKnown && m.fenced && m.fence == 9, "the newer fence is still checked beside the older watermark");
  CHECK(!gopcompose::Job().holdKnown, "a refresh job (no admission of its own) is not known");
}

int main()
{
  testGate();
  testHash();
  testHistogram();
  testBands();
  testPanel(1904, 64);
  testPanel(800, 40);
  testPanel(100, 9);
  testPanel(257, 5);
  if (failures) { std::printf("%d failures\n", failures); return 1; }
  std::printf("ok   display_host: dirty segments, hash, histogram, bands, parallel gate\n");
  return 0;
}
