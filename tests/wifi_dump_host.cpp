// SPDX-License-Identifier: BSD-2-Clause-Patent
// tests/wifi_dump_host.cpp (task WF5, docs/wifi-plan.md section 13): drivers/Y700Wifi/Y700WifiDump.h against a made-up crash dump with
// desk-wifi-join-m1c's header (12 files, the last at +0x5217c4), in reference A's segments (WifiRddm.h rddmPlan, 512 KiB each):
//   - 12 segments (the core's kY700RddmBytes) hold every file; 9 (reference A's kRddmBytes) do not hold the M3 and DBG_DUMP files;
//   - the text in print order: the DBG_DUMP files, Q6-SRAM near the SFR, the M3 files, Q6-SRAM's strongest; each file's cap; the
//     budget (96 for a boot's first crash, 12 after); format strings and fill patterns left out; repeats once; the serial masked;
//     a string across a segment and a read-chunk boundary whole;
//   - the segments are never written (their bytes before and after are the same);
//   - Y700WifiRddm.h: reference A's 9 segments and table where they were, 3 more at the window's top, every later allocation where
//     it was (two passes).
#include "Y700WifiDump.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace pianowifi;
namespace {
int failures;
#define CHECK(c) do { if (!(c)) { ++failures; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

struct Entry { const char *desc, *name; uint64_t base, size; };
// desk-wifi-join-m1c's header (build host tablet-logs, 2026-12-14): version 1, 776 bytes, 12 entries
const Entry kM1c[12] = {
    {"Q6-SFR", "Q6-SFR.bin", 0x157de98, 80},           {"Q6-SRAM", "Q6-SRAM.bin", 0x1400000, 4620288},
    {"WLAON_DUMP", "WLAON_DUMP.bin", 0x17d2000, 3180},  {"ETB_SOC_32K", "ETB_SOC.bin", 0x17d2000, 16384},
    {"ETB_Q6_2K", "ETB_Q6.bin", 0x17d6000, 2048},       {"ETB_WCSS_32K", "ETB_WCSS.bin", 0x17d6800, 65536},
    {"PHYA-M3", "PHYA-M3.3.bin", 0x17d2000, 278528},    {"PHYB-M3", "PHYB-M3.3.bin", 0x17d2000, 278528},
    {"AUX-M3", "AUX-M3.3.bin", 0x17d2000, 49152},       {"PHYA_DBG_DUMP", "PHYA_DBG_DUMP.bin", 0x17d2000, 32768},
    {"PHYB_DBG_DUMP", "PHYB_DBG_DUMP.bin", 0x17d2000, 32768}, {"AUX_DBG_DUMP", "AUX_DBG_DUMP.bin", 0x17d2000, 8192},
};
constexpr uint32_t kSerial = 0x1a2b3c4du;

std::vector<uint8_t> image(uint64_t offsets[12])
{
  std::vector<uint8_t> d(0x5237c4 + 4096, 0);
  auto put32 = [&](uint64_t at, uint32_t v) { for (unsigned i = 0; i < 4; ++i) d[at + i] = uint8_t(v >> (8 * i)); };
  auto put64 = [&](uint64_t at, uint64_t v) { put32(at, uint32_t(v)); put32(at + 4, uint32_t(v >> 32)); };
  put32(0, 1);
  put32(4, 8 + 12 * 64);
  uint64_t off = 8 + 12 * 64;
  for (unsigned i = 0; i < 12; ++i) {
    uint8_t *e = d.data() + 8 + 64 * i;
    put64(8 + 64 * i, kM1c[i].base);
    put64(8 + 64 * i + 16, kM1c[i].size);
    std::memcpy(e + 24, kM1c[i].desc, std::strlen(kM1c[i].desc));
    std::memcpy(e + 44, kM1c[i].name, std::strlen(kM1c[i].name));
    offsets[i] = off;
    off += kM1c[i].size;
  }
  if (off != 0x5237c4) std::printf("layout ends at %#llx\n", (unsigned long long)off);
  // non-zero filler everywhere (code-like bytes), so that strings end where they should
  for (size_t i = 8 + 12 * 64; i < 0x5237c4; ++i) d[i] = uint8_t(0x80 | (i * 37 % 97));
  return d;
}
void text(std::vector<uint8_t> &d, uint64_t at, const char *s)
{
  std::memcpy(d.data() + at, s, std::strlen(s));
  d[at + std::strlen(s)] = 0;
}
}  // namespace

int main()
{
  uint64_t off[12];
  std::vector<uint8_t> d = image(off);
  text(d, off[0], ":0:0x8ExIPC: Exception recieved tid=19 inst=0 cause=600a");
  // the DBG_DUMP files: PHYA has 14 strings (cap 12), PHYB repeats one of them, AUX has a fill pattern and a format string
  for (int i = 0; i < 14; ++i) {
    char s[64];
    std::snprintf(s, sizeof s, "phya dbg line %02d rx state %d", i, i * 3);
    text(d, off[9] + 64 * uint64_t(i), s);
  }
  text(d, off[10] + 100, "phya dbg line 03 rx state 9");
  text(d, off[10] + 300, "phyb tx stuck at 0x00001500 serial 1a2b3c4d");
  text(d, off[11] + 10, "AAAAAAAAAAAAAAAAAAAA");
  text(d, off[11] + 60, "aux log: %s at %d");
  text(d, off[11] + 120, "aux m3 watchdog bark");
  // privacy (Codex WF5 round 1 P0): names of secrets dropped whole; addresses and long hex runs masked
  text(d, off[10] + 600, "ssid=ExampleNetwork joined");
  text(d, off[10] + 700, "password=ExampleSecret123");
  text(d, off[10] + 800, "assoc peer address aa:bb:cc:dd:ee:ff ok");
  text(d, off[10] + 900, "peer AA-BB-CC-DD-EE-0F state run");
  text(d, off[10] + 1000, "install pairwise 00112233445566778899aabbccddeeff done");
  text(d, off[10] + 1100, "key = CorrectHorseBatteryStaple");
  text(d, off[10] + 1200, "peer aabb.ccdd.eeff failed now");
  text(d, off[10] + 1300, "peer=1aa:bb:cc:dd:ee:ff deauth");
  text(d, off[10] + 1400, "association failed for HomeNet5 reason 15");
  // Q6-SRAM: near the SFR (its device address inside Q6-SRAM) a filled error, a plain string, a format string
  const uint64_t sfrIn = off[1] + (0x157de98 - 0x1400000);
  text(d, sfrIn - 4000, "wal_tx.c:812 assert tx_desc pool empty cause=600a");
  text(d, sfrIn + 2000, "plain words without any value");
  text(d, sfrIn + 3000, "WAL_ASSERT %s line %d");
  // far away: 30 strong strings (cap 24, kept by score then order) and one weak string across a segment boundary (0x80000)
  for (int i = 0; i < 30; ++i) {
    char s[64];
    std::snprintf(s, sizeof s, "fatal error number %02d in module", i);
    text(d, off[1] + 0x200000 + 128 * uint64_t(i), s);
  }
  text(d, 0x80000 - 7, "timeout waiting for copy engine ring=3");
  // the M3 files: a strong string, and plain text to fill
  text(d, off[6] + 0x1000, "PHYA M3 abort reason=0x2a");
  text(d, off[6] + 0x2000, "phya m3 plain message text");
  text(d, off[7] + 0x3000, "PHYB M3 exception at pc 0x1004");
  text(d, off[8] + 0x100, "AUX M3 crash count 1");

  Arena arena;
  const uint32_t window = 16u << 20;
  uint8_t *mem = static_cast<uint8_t *>(std::aligned_alloc(1u << 20, window));
  std::memset(mem, 0, window);
  arenaInit(arena, mem, 0x20000000ull, window);
  Rddm r;
  // the core's size: 12 segments, a table of 192 bytes; reference A's: 9
  CHECK(rddmPlan(r, arena, kY700DumpSegments * kRddmSegBytes));
  CHECK(r.segments == 12 && r.segBytes == 512 * 1024 && r.tableBytes == 192);
  for (uint32_t s = 0; s < r.segments; ++s) {
    const uint64_t at = uint64_t(s) * r.segBytes;
    if (at < d.size()) std::memcpy(r.seg[s], d.data() + at, std::min<uint64_t>(r.segBytes, d.size() - at));
  }
  std::vector<uint8_t> before(mem, mem + window);
  auto copy = [](uint8_t *to, const uint8_t *from, uint32_t n) { std::memcpy(to, from, n); };
  static uint8_t scratch[kRddmScratchBytes];
  static RddmReport rep;
  rddmDecode(r, scratch, copy, kSerial, rep);
  CHECK(rep.header && rep.files == 12);
  for (uint32_t i = 0; i < rep.files; ++i) CHECK(rep.file[i].inDump);
  CHECK(std::string(rep.reason).find("cause=600a") != std::string::npos);
  static Y700DumpText out;
  // the caller's mask: the profile's name (here "HomeNet5") and the scan list's, as y700MaskNames does
  const uint8_t home[] = {'H', 'o', 'm', 'e', 'N', 'e', 't', '5'}, shortName[] = {'A', 'B'};
  auto clean = [&](char *t) { y700MaskName(t, home, sizeof home); y700MaskName(t, shortName, sizeof shortName); };
  y700DumpText(r, rep, scratch, copy, kSerial, kY700DumpLines, out, clean);
  std::vector<std::string> lines;
  for (uint32_t i = 0; i < out.lines; ++i) lines.push_back(std::string(y700DumpPlanSpecs()[out.line[i].plan].label) + "|" + out.line[i].text);
  auto has = [&](const std::string &s) { for (auto &l : lines) if (l == s) return true; return false; };
  auto index = [&](const std::string &s) { for (size_t i = 0; i < lines.size(); ++i) if (lines[i] == s) return int(i); return -1; };
  // order and caps
  CHECK(out.plan[0].shown == 12 && out.plan[0].strings == 14);
  CHECK(index("PHYA_DBG_DUMP|phya dbg line 00 rx state 0") == 0 && index("PHYA_DBG_DUMP|phya dbg line 11 rx state 33") == 11);
  CHECK(!has("PHYA_DBG_DUMP|phya dbg line 12 rx state 36"));
  CHECK(out.plan[1].duplicates == 1 && !has("PHYB_DBG_DUMP|phya dbg line 03 rx state 9"));   // PHYA's line again: once
  CHECK(has("PHYB_DBG_DUMP|phyb tx stuck at 0x00001500 serial --------"));                            // the serial masked
  CHECK(out.plan[1].dropped == 3 && !has("PHYB_DBG_DUMP|ssid=ExampleNetwork joined") && !has("PHYB_DBG_DUMP|password=ExampleSecret123"));
  CHECK(has("PHYB_DBG_DUMP|assoc peer address --:--:--:--:--:-- ok") && has("PHYB_DBG_DUMP|peer ----------------- state run") &&
        has("PHYB_DBG_DUMP|install pairwise -------------------------------- done"));
  CHECK(has("PHYB_DBG_DUMP|peer ----.----.---- failed now") && has("PHYB_DBG_DUMP|peer=1--:--:--:--:--:-- deauth") &&
        has("PHYB_DBG_DUMP|association failed for -------- reason 15"));
  CHECK(has("AUX_DBG_DUMP|aux m3 watchdog bark") && !has("AUX_DBG_DUMP|AAAAAAAAAAAAAAAAAAAA"));       // no fill pattern
  CHECK(has("AUX_DBG_DUMP|aux log: %s at %d"));                                                        // All keeps format strings
  const int near = index("Q6-SRAM near the SFR|wal_tx.c:812 assert tx_desc pool empty cause=600a");
  CHECK(near > index("AUX_DBG_DUMP|aux m3 watchdog bark") && near >= 0);
  CHECK(index("Q6-SRAM near the SFR|plain words without any value") == near + 1);                     // filled after the ranked
  CHECK(!has("Q6-SRAM near the SFR|WAL_ASSERT %s line %d"));
  CHECK(index("PHYA-M3|PHYA M3 abort reason=0x2a") > near && index("PHYA-M3|phya m3 plain message text") ==
        index("PHYA-M3|PHYA M3 abort reason=0x2a") + 1);
  CHECK(has("PHYB-M3|PHYB M3 exception at pc 0x1004") && has("AUX-M3|AUX M3 crash count 1"));
  // Q6-SRAM's strongest 24: the assertion near the SFR (score 5) is already shown, so it is a repeat and takes no place (Codex WF5
  // round 1 P2); then the first 24 of the 30 "fatal" ones (score 4, by order); the copy-engine timeout (score 3) ranks below them
  CHECK(out.plan[7].shown == 24 && out.plan[7].duplicates == 2 &&   // the assertion and the plain string near the SFR has("Q6-SRAM|fatal error number 00 in module") &&
        has("Q6-SRAM|fatal error number 23 in module") && !has("Q6-SRAM|fatal error number 24 in module"));
  CHECK(!has("Q6-SRAM|timeout waiting for copy engine ring=3"));
  CHECK(out.lines <= kY700DumpLines);
  // the string across the 512 KiB boundary and a 4 KiB read chunk is found whole (Q6-SRAM, its score 3: weak error + value)
  {
    Y700DumpText one;
    y700DumpText(r, rep, scratch, copy, kSerial, kY700DumpLines, one, clean);
    bool whole = false;
    for (uint32_t i = 0; i < one.lines; ++i) whole = whole || !std::strcmp(one.line[i].text, "timeout waiting for copy engine ring=3");
    // ranked below the 24 strong ones of the same plan, so not shown; checked through the ranking of a plan of its own below
    CHECK(!whole);
  }
  // network names masked (the caller passes the profile's and the scan list's): "phya dbg" stands in for one
  {
    Y700DumpText m = out;
    const uint8_t name[] = {'p', 'h', 'y', 'a', ' ', 'd', 'b', 'g'};
    CHECK(y700DumpMask(m, name, sizeof name) == 12 && !std::strcmp(m.line[0].text, "-------- line 00 rx state 0"));
    CHECK(y700DumpMask(m, name, 2) == 0 && y700DumpMask(m, nullptr, 8) == 0);   // "ph" never stands alone here; no name: nothing
    char a[64] = "connected to AB now ABC", b[64] = "join Home  Net 5 failed";
    const uint8_t spaced[] = {'H', 'o', 'm', 'e', ' ', ' ', 'N', 'e', 't', ' ', '5', ' '};
    CHECK(y700MaskName(a, shortName, 2) == 1 && !std::strcmp(a, "connected to -- now ABC"));       // a short name only alone
    char folded[64];
    rddmdetail::text(reinterpret_cast<const uint8_t *>(b), uint32_t(std::strlen(b)), folded, sizeof folded);   // as the dump's text
    CHECK(y700MaskName(folded, spaced, sizeof spaced) == 1 && !std::strcmp(folded, "join ---------- failed"));
  }
  // reference A's own text (its failure reason, its strings): the same rule
  {
    char a[80] = "psk = 0123456789abcdef0123456789", b[80] = "reason at 11:22:33:44:55:66 cause=600a", c[80] = "ExIPC cause=600a";
    y700DumpScrub(a, sizeof a);
    y700DumpScrub(b, sizeof b);
    y700DumpScrub(c, sizeof c);
    CHECK(!std::strcmp(a, "(withheld: it names a secret)") && !std::strcmp(b, "reason at --:--:--:--:--:-- cause=600a") &&
          !std::strcmp(c, "ExIPC cause=600a"));
    // Codex WF5 round 3: a file name's 21 bytes take a cut replacement (the bytes after it untouched); a secret late in a 200-byte
    // failure reason is still found
    struct { char name[kRddmNameBytes + 1]; char after[4]; } f = {"Q6-pass.bin", "xyz"};
    y700DumpScrub(f.name, sizeof f.name);
    CHECK(!std::strcmp(f.name, "(withheld: it names ") && !std::strcmp(f.after, "xyz"));
    char reason[kRddmReasonBytes + 1];
    std::memset(reason, 'x', sizeof reason);
    std::memcpy(reason + 180, "key = hunter2", 13);
    reason[193] = 0;
    for (int i = 0; i < 180; i += 10) reason[i] = ' ';
    y700DumpScrub(reason, sizeof reason);
    CHECK(!std::strcmp(reason, "(withheld: it names a secret)"));
  }
  // a later crash: 12 lines (the PHYA debug dump's first 12)
  static Y700DumpText later;
  y700DumpText(r, rep, scratch, copy, kSerial, kY700DumpLaterLines, later, clean);
  CHECK(later.lines == 12 && later.budget == 12 && later.plan[0].shown == 12 && later.plan[1].shown == 0);
  // the segments untouched
  CHECK(std::memcmp(before.data(), mem, window) == 0);
  // reference A's 9 segments: the DBG_DUMP files and PHYB/AUX-M3 are outside (not read), PHYA-M3 only its first 0x283c bytes
  {
    Arena a9;
    arenaInit(a9, mem, 0x20000000ull, window);
    Rddm r9;
    CHECK(rddmPlan(r9, a9, 0x420000) && r9.segments == 9);
    for (uint32_t s = 0; s < r9.segments; ++s)   // the arena zeroes what it gives: the same dump again, as far as 9 segments go
      std::memcpy(r9.seg[s], d.data() + uint64_t(s) * r9.segBytes, r9.segBytes);
    static RddmReport rep9;
    rddmDecode(r9, scratch, copy, kSerial, rep9);
    CHECK(rep9.header && !rep9.file[6].inDump && !rep9.file[11].inDump);
    static Y700DumpText t9;
    y700DumpText(r9, rep9, scratch, copy, kSerial, kY700DumpLines, t9, clean);
    CHECK(t9.plan[0].bytes == 0 && t9.plan[0].shown == 0 && t9.plan[4].bytes == 0x480000 - 0x47d7c4 && t9.plan[5].bytes == 0 && t9.plan[3].shown >= 1);
  }
  // a string across the boundary, alone in a strong plan: the copy-engine line whole (no other strong string near it)
  {
    std::vector<uint8_t> d2(d.size(), 0x81);
    std::memcpy(d2.data(), d.data(), 8 + 12 * 64);
    text(d2, 0x80000 - 7, "timeout waiting for copy engine ring=3");
    Arena a2;
    arenaInit(a2, mem, 0x20000000ull, window);
    Rddm r2;
    CHECK(rddmPlan(r2, a2, kY700DumpSegments * kRddmSegBytes));
    for (uint32_t s = 0; s < r2.segments; ++s) {
      const uint64_t at = uint64_t(s) * r2.segBytes;
      std::memset(r2.seg[s], 0, r2.segBytes);
      if (at < d2.size()) std::memcpy(r2.seg[s], d2.data() + at, std::min<uint64_t>(r2.segBytes, d2.size() - at));
    }
    static RddmReport rep2;
    rddmDecode(r2, scratch, copy, kSerial, rep2);
    static Y700DumpText t2;
    y700DumpText(r2, rep2, scratch, copy, kSerial, kY700DumpLines, t2, clean);
    bool whole = false;
    for (uint32_t i = 0; i < t2.lines; ++i) whole = whole || !std::strcmp(t2.line[i].text, "timeout waiting for copy engine ring=3");
    CHECK(whole);
  }
  std::free(mem);
  // Y700WifiRddm.h (Codex WF5 round 1 P1): reference A's 9 segments and table where rddmPlan puts them, 3 more at the window's top,
  // and every later allocation at the address it had with reference A's dump (the rings and buffers whose addresses registers are
  // told); again the same in a second pass (the arena's `used` rewound, its size from the first pass's record).
  {
    const uint32_t full = 64u << 20;
    const uint64_t bus = 0x20000000ull;
    uint8_t *wa = static_cast<uint8_t *>(std::aligned_alloc(1u << 20, full)), *wb = static_cast<uint8_t *>(std::aligned_alloc(1u << 20, full));
    // level 4's allocations before the dump (the firmware's image, its tables; the m1c log puts the dump at 0x20780000), then the
    // ones after it (levels 4-8: contexts, the copy engine, the receive rings, the data path's rings of m1c's 9406464 bytes, buffers)
    // the m1c log's layout: the dump's first segment at 0x20780000, its table at 0x20c00000 (level 4's image and context allocations
    // before it, here as four blocks that end at 7.5 MiB); afterwards up to m1c's high-water mark at level 6 (56621056 bytes; the
    // data path's rings 9406464 of them), then level 7's frame buffers and reorder queues
    const uint32_t pre[] = {0x400000, 0x200000, 0x100000, 0x80000};
    const uint32_t post[] = {0x1000, 0x2000, 0x10000, 0x1000, 0x800000, 0x1000000, 0x400000, 0x100000, 0x80000, 0x40000, 0x40000,
                             0x1000, 0x2000, 0x2080};
    auto run = [&](Arena &a, Rddm &r, bool ours, std::vector<uint64_t> &at) {
      a.used = a.allocations = a.failures = 0;
      for (uint32_t n : pre) { uint64_t b = 0; CHECK(arenaAlloc(a, n, &b)); at.push_back(b); }
      if (ours) CHECK(y700RddmPlan(r, a, full));
      else CHECK(rddmPlan(r, a, 0x420000));
      at.push_back(r.tableBus);
      for (uint32_t i = 0; i < r.segments; ++i) at.push_back(r.segBus[i]);
      for (uint32_t n : post) { uint64_t b = 0; CHECK(arenaAlloc(a, n, &b)); at.push_back(b); }   // every one must fit
      at.push_back(a.used);
    };
    for (int pass = 1; pass <= 2; ++pass) {
      static Arena A, Bn;
      if (pass == 1) { arenaInit(A, wa, bus, full); arenaInit(Bn, wb, bus, full); }
      Rddm ra, rb;
      std::vector<uint64_t> xa, xb;
      run(A, ra, false, xa);
      run(Bn, rb, true, xb);
      CHECK(ra.segments == 9 && rb.segments == 12 && ra.tableBytes == 144 && rb.tableBytes == 192);
      CHECK(rb.segBus[0] == 0x20780000ull && rb.tableBus == 0x20c00000ull && ra.tableBus == 0x20c00000ull);   // m1c's addresses
      CHECK(Bn.used == A.used && Bn.used >= 56621056u && Bn.used <= Bn.bytes);                                  // high-water mark, room left
      CHECK(Bn.bytes == full - 3 * kRddmSegBytes && A.bytes == full);
      // the same addresses for everything but the 3 extra segments (in xb after the 9)
      std::vector<uint64_t> xb9(xb);
      const size_t segAt = sizeof pre / sizeof pre[0] + 1 + 9;
      xb9.erase(xb9.begin() + long(segAt), xb9.begin() + long(segAt) + 3);
      CHECK(xa == xb9);
      for (uint32_t i = 0; i < 3; ++i) {
        CHECK(rb.segBus[9 + i] == bus + full - 3 * kRddmSegBytes + i * kRddmSegBytes && rb.seg[9 + i] == wb + full - 3 * kRddmSegBytes + i * kRddmSegBytes);
        uint64_t addr = 0, size = 0;
        for (unsigned k = 0; k < 8; ++k) addr |= uint64_t(rb.table[16 * (9 + i) + k]) << (8 * k), size |= uint64_t(rb.table[16 * (9 + i) + 8 + k]) << (8 * k);
        CHECK(addr == rb.segBus[9 + i] && size == kRddmSegBytes);
      }
      CHECK(std::memcmp(ra.table, rb.table, 144) == 0);   // the first 9 entries as reference A's
      // nothing the arena gives reaches the top 1.5 MiB
      uint64_t b = 0;
      CHECK(!arenaAlloc(Bn, full - Bn.used - 64, &b) || b + (full - Bn.used - 64) <= bus + full - 3 * kRddmSegBytes);
    }
    // no room at the top (the arena already reaching it): false, the arena as it was
    {
      Arena a;
      arenaInit(a, wb, bus, full);
      a.used = full - kRddmSegBytes;
      Rddm r;
      CHECK(!y700RddmPlan(r, a, full) && a.bytes == full && a.used == full - kRddmSegBytes && r.segments == 0);
    }
    // Codex WF5 round 2: the 9 segments fit below the reserved top but their table does not: false, the arena's use and counts as
    // before, so reference A's own plan (the whole window) still finds its 9 segments and table where they would have been
    {
      const uint32_t small = 14u << 20;
      Arena a, ref;
      arenaInit(a, wb, bus, small);
      arenaInit(ref, wa, bus, small);
      uint64_t b = 0;
      CHECK(arenaAlloc(a, 8u << 20, &b) && arenaAlloc(ref, 8u << 20, &b));
      Rddm r, rr;
      const Arena before = a;
      CHECK(!y700RddmPlan(r, a, small) && a.used == before.used && a.allocations == before.allocations && a.failures == before.failures &&
            a.bytes == small && r.segments == 0);
      CHECK(rddmPlan(r, a, 0x420000) && rddmPlan(rr, ref, 0x420000) && r.segBus[0] == rr.segBus[0] && r.tableBus == rr.tableBus);
    }
    std::free(wa);
    std::free(wb);
  }
  if (failures) { std::printf("wifi_dump_host: %d failure(s)\n", failures); return 1; }
  std::printf("wifi_dump_host: all passed (12 segments hold m1c's layout, 9 do not; %u lines in order, caps, budget 96/12, format strings, "
              "fill and repeats left out, the serial masked, a string across a segment whole, secrets dropped and addresses masked, the segments untouched; the 3 extra segments at the top, every other allocation where it was)\n", out.lines);
  return 0;
}
