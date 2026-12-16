// SPDX-License-Identifier: BSD-2-Clause-Patent
// Task P1: host test of Y700PowerProbeLogic.h and the allowlists of Y700PowerProbeHw.h, built and run by compile.py on the build machine
// (also: g++ -std=c++17 -Wall -Wextra -Werror -I.. power_test.cpp). Every load goes through the allowlist, as in the kext.
#include <cstdio>
#include <cstring>
#include <vector>
#include "Y700PowerProbeLogic.h"
using namespace y700power;

static int failures = 0, checks = 0;
#define CHECK(c) do { ++checks; if (!(c)) { ++failures; std::printf ("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

struct Memory {
  std::vector<uint32_t> smem = std::vector<uint32_t> (kSmemBytes / 4), db = std::vector<uint32_t> (kCmdDbBytes / 4), core = std::vector<uint32_t> (0xc00), cnfg = std::vector<uint32_t> (0x400);
  uint32_t refused = 0, lo = 0x1000, hi = kSmemBytes;       // [lo, hi): what is mapped of SMEM
  uint64_t loads = 0;
  uint32_t operator() (Block b, uint32_t off)
  {
    ++loads;
    if (!powerAllowed (b, off) || (b == Block::Smem && (off < lo || off >= hi))) { ++refused; return 0xffffffffu; }
    return b == Block::Smem ? smem[off / 4] : b == Block::CmdDb ? db[off / 4] : b == Block::SpmiCore ? core[off / 4] : b == Block::SpmiCnfg ? cnfg[off / 4] : 0;
  }
  void set (uint32_t off, uint32_t v) { smem[off / 4] = v; }
  void text (uint32_t off, const char *s) { std::memcpy (reinterpret_cast<char *> (smem.data ()) + off, s, std::strlen (s)); }
};
constexpr uint32_t kAt = 0x9e000, kSize = 0x10000;
// A table with the global partition and the APPS/ADSP one, as elden's survey implies: 478 (32 bytes) and 479 (16 KiB), nothing else.
static uint32_t add (Memory &m, uint16_t id, uint32_t size, uint32_t at)      // an uncached item; returns the end
{
  m.set (kAt + at, kCanary | uint32_t (id) << 16); m.set (kAt + at + 4, size); m.set (kAt + at + 8, 0);
  m.set (kAt + 12, at + 16 + size);
  return at + 16 + size;
}
static uint32_t tablet (Memory &m)
{
  m.set (kSmemToc, kTocMagic); m.set (kSmemToc + 4, 1); m.set (kSmemToc + 8, 3);
  auto entry = [&] (unsigned i, uint32_t off, uint32_t size, uint32_t hosts) { const uint32_t e = kSmemToc + 32 + 48 * i; m.set (e, off); m.set (e + 4, size); m.set (e + 12, hosts); m.set (e + 16, 32); };
  entry (0, 0x1000, 0x9d000, 0xfffefffe); entry (1, 0xb0000, 0x10000, 0x00050000); entry (2, kAt, kSize, 0x00020000);
  m.set (kAt, kPartMagic); m.set (kAt + 4, 0x00020000); m.set (kAt + 8, kSize); m.set (kAt + 12, 32); m.set (kAt + 16, kSize);
  return add (m, kItemGlinkTx, 0x4000, add (m, kItemGlinkDesc, 32, 32));
}
static uint32_t inbound (Memory &m, uint32_t at, uint32_t value)
{
  const uint32_t d = kAt + at + 16, end = add (m, kItemSmp2pIn, 340, at);
  m.set (d, 0x504d5324); m.set (d + 4, 0x101); m.set (d + 8, 0x00000002); m.set (d + 12, 16 | 2 << 16);
  m.text (d + 20, "rdbg"); m.text (d + 40, "slave-kernel"); m.set (d + 56, value);
  return end;
}

int main ()
{
  // the allowlists
  CHECK (powerAllowed (Block::Aoss, 0x2c) && !powerAllowed (Block::Aoss, 0x30) && !powerAllowed (Block::Aoss, 0x10) && !powerAllowed (Block::Aoss, 0x1c));
  CHECK (powerAllowed (Block::Rsc, 0) && !powerAllowed (Block::Rsc, 0xd00) && !powerAllowed (Block::Smem, 0) && !powerAllowed (Block::Smem, 0xffc) && !powerAllowed (Block::Smem, kSmemBytes));
  CHECK (!powerAllowed (Block::SpmiCore, 8) && powerAllowed (Block::SpmiCore, 0x2ffc) && !powerAllowed (Block::SpmiCore, 0x3000) && !powerAllowed (Block::Tlmm, kGpio29Io + 1));
  unsigned allowed = 0;
  for (uint32_t p = 0; p < 0x10000; p += 0x100) for (unsigned r = 0; r < 256; ++r) for (unsigned n = 0; n <= 9; ++n) if (spmiAllowed (uint16_t (p), uint8_t (r), n)) {
    ++allowed;
    CHECK (n >= 1 && n <= 8 && r + n <= 256);
    CHECK (spmiReadCommand (uint8_t (r), n) >> 27 == 1 && (spmiReadCommand (uint8_t (r), n) >> 4 & 0xff) == r && (spmiReadCommand (uint8_t (r), n) & 15) == n - 1);
  }
  CHECK (allowed == 1 + 5 * 3 + 1 + 2);
  CHECK (!spmiAllowed (kChgr, 0x42, 1) && !spmiAllowed (kDcdc, 0x40, 1) && !spmiAllowed (0x2c00, 0x43, 1) && !spmiAllowed (0x8800, 0x44, 1));

  // SMEM: the partitions, the items
  Memory m; uint32_t end = tablet (m);
  Part p = smemPartition (m, kHostApps, kHostAdsp), g = smemPartition (m, kHostGlobal, kHostGlobal);
  CHECK (p.status == kOk && p.offset == kAt && p.size == kSize && p.cacheline == 32 && g.status == kOk && g.offset == 0x1000);
  CHECK (smemHeaderOk (m, p, kHostApps, kHostAdsp) && !smemHeaderOk (m, g, kHostGlobal, kHostGlobal) && smemPartition (m, 0, 7).status == kNoPartition);
  m.lo = kAt; m.hi = kAt + kSize;                          // from here on only the partition is mapped
  Item d = smemFind (m, p, kItemGlinkDesc), t = smemFind (m, p, kItemGlinkTx), r = smemFind (m, p, kItemGlinkRx), in = smemFind (m, p, kItemSmp2pIn);
  CHECK (d.status == kOk && d.offset == kAt + 48 && d.size == 32 && t.status == kOk && t.size == 0x4000 && r.status == kMissing && in.status == kMissing);
  const Smp2p absent = { kMissing, -1, 0, 0 };
  CHECK (adspVerdict (kEldenItems, true, absent, 0x1700, 0x30800) == kCold);
  CHECK (adspVerdict (kEldenItems, false, absent, 0x1700, 0x30800) == kUnclear && adspVerdict (kEldenItems | 2, true, absent, 0x1700, 0x30800) == kUnclear);
  CHECK (adspVerdict (kEldenItems, true, absent, 0x1000, 0x30800) == kUnclear && adspVerdict (kEldenItems, true, absent, 0x1700, 0) == kUnclear);
  CHECK (adspVerdict (kEldenItems, true, { kCorrupt, -1, 0, 0 }, 0x1700, 0x30800) == kUnclear);
  // the ADSP's SMP2P item in each state
  const uint32_t was = end;
  struct { uint32_t value, want; } states[] = { { 2, kRunning }, { 6, kRunning }, { 0, kUnclear }, { 3, kUnclear }, { 10, kUnclear }, { 4, kUnclear } };
  for (auto &s : states) {
    inbound (m, was, s.value); in = smemFind (m, p, kItemSmp2pIn);
    const Smp2p v = smp2pIn (m, in);
    CHECK (in.status == kOk && in.size == 340 && v.status == kOk && v.index == 1 && v.value == s.value && v.entries == 2);
    CHECK (adspVerdict (kEldenItems | 1, true, v, 0x1700, 0x30800) == s.want);
  }
  m.set (in.offset + 8, 0x00020000); CHECK (smp2pIn (m, in).status == kSmBadHosts); m.set (in.offset + 8, 2);
  m.set (in.offset + 4, 2); CHECK (smp2pIn (m, in).status == kSmBadVersion); m.set (in.offset + 4, 1);
  m.set (in.offset + 12, 16 | 17 << 16); CHECK (smp2pIn (m, in).status == kSmBadCounts); m.set (in.offset + 12, 16 | 1 << 16);
  CHECK (smp2pIn (m, in).status == kOk && smp2pIn (m, in).index == -1);
  CHECK (smp2pIn (m, { kOk, in.offset, 60 }).status == kSmBadCounts && smp2pIn (m, { kOk, in.offset, 16 }).status == kSmShort);
  m.set (in.offset, 0); CHECK (smp2pIn (m, in).status == kSmBadMagic);
  // the GLINK channel's name
  CHECK (!fifoNames (m, t, "PMIC_RTR_ADSP_APPS"));
  m.text (t.offset + 0x101, "PPMIC_RTR_ADSP_APPS"); CHECK (fifoNames (m, t, "PMIC_RTR_ADSP_APPS") && !fifoNames (m, d, "PMIC_RTR_ADSP_APPS"));
  // a cached item, and padding
  Memory c; tablet (c); c.set (kAt + kSize - 32, kCanary | 480u << 16); c.set (kAt + kSize - 28, 0x4000); c.set (kAt + kSize - 24, 8); c.set (kAt + 16, kSize - 32 - 0x4000);
  r = smemFind (c, p, kItemGlinkRx); CHECK (r.status == kOk && r.offset == kAt + kSize - 32 - 0x4000 && r.size == 0x4000 - 8);
  CHECK (smemFind (c, p, 443).status == kMissing && !c.refused && !m.refused);
  // damaged lists end, and never leave the partition
  for (uint32_t off : { 32u, 36u, 40u, 12u, 16u, 80u, 84u, kSize - 32, kSize - 28, kSize - 24 }) for (uint32_t v : { 0u, 0xffffffffu, 0xfffffff0u, 0x80000000u, 0xa5a5u, 4u, 2u, 0x10001u }) {
    Memory x; tablet (x); x.set (kAt + kSize - 32, kCanary | 480u << 16); x.set (kAt + kSize - 28, 0x4000); x.set (kAt + 16, kSize - 32 - 0x4000);
    x.set (kAt + off, v); x.lo = kAt; x.hi = kAt + kSize;
    const Item i = smemFind (x, p, 999);
    CHECK (i.status == kMissing || i.status == kCorrupt);
    CHECK (x.loads < 20000);
    for (uint16_t id : { uint16_t (478), uint16_t (479), uint16_t (480) }) { const Item f = smemFind (x, p, id); CHECK (f.status || (f.offset >= kAt && uint64_t (f.offset) + f.size <= kAt + kSize)); }
  }
  // damaged tables
  for (uint32_t v : { 0u, 0x800u, 0x9e004u, 0x1ff000u, 0xfffff000u }) { Memory x; tablet (x); x.set (kSmemToc + 32 + 96, v); CHECK (smemPartition (x, 0, 2).status != kOk); }
  for (uint32_t v : { 0u, 16u, 0x200000u, 0xffffffffu }) { Memory x; tablet (x); x.set (kSmemToc + 36 + 96, v); CHECK (smemPartition (x, 0, 2).status != kOk); }
  { Memory x; tablet (x); x.set (kSmemToc + 8, 1000); CHECK (smemPartition (x, 0, 2).status == kNoTable); x.set (kSmemToc, 0); CHECK (smemPartition (x, 0, 2).status == kNoTable); }

  // cmd-db
  Memory q; CHECK (cmdDbArc (q, "lcx.lvl").status == kNoTable);
  q.db[1] = 0x0c0330db; q.db[2] = 4; q.db[4] = 0; q.db[6] = 3 | 48u << 16; q.db[7] = 0x1000 | 2u << 16;      // slave 4 empty; slave 3: 2 entries at 144 + 48
  auto name = [&] (unsigned n, const char *s, uint32_t addr) { std::memcpy (&q.db[(192 + 24 * n) / 4], s, 8); q.db[(192 + 24 * n + 16) / 4] = addr; };
  name (0, "lmx.lvl", 0x30020); name (1, "lcx.lvl", 0x30080);
  CHECK (cmdDbArc (q, "lcx.lvl").status == kOk && cmdDbArc (q, "lcx.lvl").addr == 0x30080 && cmdDbArc (q, "lmx.lvl").addr == 0x30020 && cmdDbArc (q, "gfx.lvl").status == kMissing);
  q.db[7] = 0x1000 | 0xffffu << 16; CHECK (cmdDbArc (q, "gfx.lvl").status == kCorrupt);

  // the arbiter's map: an entry of ours wins
  Memory s; s.core[0x800 + 5] = 0x72b << 8; s.cnfg[5] = 2; s.core[0x800 + 9] = 0x72b << 8; s.core[0x800 + 11] = 0x82b << 8;
  CHECK (spmiFind (s, 600, kTypec) == (0x8000 | 9u) && spmiFind (s, 8, kTypec) == (0x8000 | 5u | 2u << 16) && spmiFind (s, 600, kUsbin) == 0);

  // the readings
  CHECK (aossState (kQmpMagicValue, 0xffff, 0xffff, 0xffff, 0) == 0x1700 && aossState (0, 0, 0, 0, 0xffff) == 0x800);
  CHECK (!std::strcmp (modeName (2), "sink-only") && !std::strcmp (modeName (0), "dual") && !std::strcmp (modeName (0x10), "dual") && !std::strcmp (modeName (4), "source-only") && !std::strcmp (modeName (1), "disabled"));
  CHECK (!std::strcmp (roleName (0x40), "none") && !std::strcmp (roleName (0x29), "sink") && !std::strcmp (roleName (0x41), "source") && !std::strcmp (ccName (0x2b), "CC2") && !std::strcmp (ccName (2), "-"));
  CHECK (!std::strcmp (partnerName (2, 0, 0x29), "source Rp 3.0 A") && !std::strcmp (partnerName (0, 8, 0x49), "device (Rd)") && !std::strcmp (partnerName (2, 8, 0), "nothing"));
  CHECK (!std::strcmp (chargeName (0xc3), "charging (full-on)") && !std::strcmp (chargeName (0x87), "disabled"));
  for (unsigned bit = 0; bit < 64; ++bit) CHECK (packKey (unpackKey (1ULL << bit)) == 1ULL << bit);
  const Key k = unpackKey (packKey ({ 2, 0, 0x29, 2, 0x11, 4, 1, 3, 10, 30 }));
  CHECK (k.snk == 2 && k.misc == 0x29 && k.mode == 2 && k.usbinRt == 0x11 && k.dcinRt == 4 && k.path == 1 && k.charge == 3 && k.usbLimit == 10 && k.dcLimit == 30);
  const Reads w = unpackReads (packReads ({ kRunning, 0x30d, 7, true }));
  CHECK (w.verdict == kRunning && w.items == 0x30d && w.refused == 7 && w.cmddb);

  std::printf ("%s power_test: %d checks, %d failed\n", failures ? "FAIL" : "ok  ", checks, failures);
  return failures != 0;
}
