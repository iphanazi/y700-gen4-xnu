// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task G0): host test of Y700GpuProbeHw.h, built and run by compile.py before the driver: the allowlist admits exactly the registers
// the probe names (and refuses write-side and neighbouring ones), the decoders treat all ones as off, and the cmd-db and SMEM walkers find
// what they should in made-up memory and refuse what they should.
#include "../Y700GpuProbeHw.h"
#include <cstdio>
#include <cstring>
#include <vector>

using namespace y700gpu;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf ("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

struct Mem {
  std::vector<uint8_t> b;
  Block block;
  unsigned reads = 0, refused = 0;
};
static bool memRead (void *cookie, uint32_t off, uint32_t *v)
{
  Mem &m = *static_cast<Mem *> (cookie);
  if (off + 4 > m.b.size () || !gpuAllowed (m.block, off)) { ++m.refused; return false; }
  ++m.reads;
  std::memcpy (v, &m.b[off], 4);
  return true;
}
static void put16 (Mem &m, uint32_t o, uint32_t v) { m.b[o] = uint8_t (v); m.b[o + 1] = uint8_t (v >> 8); }
static void put32 (Mem &m, uint32_t o, uint32_t v) { put16 (m, o, v & 0xffff); put16 (m, o + 2, v >> 16); }

static void allowlist ()
{
  // Every register the probe reads.
  const uint32_t gcc[] = { 0x0, 0x10, 0x14, 0x52000, 0x52020, 0x71004, 0x71010, 0x71150 };
  for (uint32_t o : gcc) CHECK (gpuAllowed (Block::Gcc, o));
  CHECK (!gpuAllowed (Block::Gcc, 0x71000)); CHECK (!gpuAllowed (Block::Gcc, 0x52004)); CHECK (!gpuAllowed (Block::Gcc, 0x71006));
  CHECK (gpuAllowed (Block::GpuCc, CC_CX_GDSCR)); CHECK (gpuAllowed (Block::GpuCc, CC_HUB_CMD_RCGR + 4)); CHECK (gpuAllowed (Block::GpuCc, CC_HLOS1_VOTE_SMMU));
  CHECK (!gpuAllowed (Block::GpuCc, 0x9098)); CHECK (!gpuAllowed (Block::GpuCc, 0x8000)); CHECK (!gpuAllowed (Block::GpuCc, 0x2c));
  // SMMU: globals, the tables, the bank registers named; never TLB maintenance, RESUME, TTBR1, CONTEXTIDR, PAR or the global sync.
  CHECK (gpuAllowed (Block::Smmu, 0x0)); CHECK (gpuAllowed (Block::Smmu, 0x800)); CHECK (gpuAllowed (Block::Smmu, 0x800 + 4 * 127));
  CHECK (!gpuAllowed (Block::Smmu, 0x800 + 4 * 128)); CHECK (gpuAllowed (Block::Smmu, 0xc00 + 4 * 23));
  CHECK (gpuAllowed (Block::Smmu, 0x1000 + 4 * 63)); CHECK (!gpuAllowed (Block::Smmu, 0x1400)); CHECK (gpuAllowed (Block::Smmu, 0x1800));
  CHECK (!gpuAllowed (Block::Smmu, 0x70)); CHECK (!gpuAllowed (Block::Smmu, 0x74)); CHECK (!gpuAllowed (Block::Smmu, 0x4c));
  const uint32_t cb0 = 32 * 0x1000, cb2 = 34 * 0x1000;
  const uint32_t cbOk[] = { 0x0, 0x4, 0x20, 0x24, 0x30, 0x38, 0x58, 0x60, 0x64, 0x68 };
  for (uint32_t o : cbOk) { CHECK (gpuAllowed (Block::Smmu, cb0 + o)); CHECK (gpuAllowed (Block::Smmu, cb2 + o)); }
  const uint32_t cbNo[] = { 0x8, 0x10, 0x28, 0x2c, 0x34, 0x3c, 0x50, 0x5c, 0x6c, 0x600, 0x608, 0x610, 0x618, 0x620, 0x628, 0x7f0, 0x7f4 };
  for (uint32_t o : cbNo) CHECK (!gpuAllowed (Block::Smmu, cb0 + o));
  CHECK (!gpuAllowed (Block::Smmu, 0x2000)); CHECK (!gpuAllowed (Block::Smmu, 0x40000)); CHECK (!gpuAllowed (Block::Smmu, 0x2));
  // GMU: the dwords of the reference's survey; their byte offsets as A830Regs.h's comments give them.
  CHECK (GMU_CM3_SYSRESET == 0x47000); CHECK (GMU_AHB_FENCE == 0x57c4c); CHECK (gpuAllowed (Block::Gmu, GMU_DTCM_HFI));
  CHECK (!gpuAllowed (Block::Gmu, GMU_CM3_SYSRESET + 8)); CHECK (!gpuAllowed (Block::Gmu, gmuByte (0x23b14)));   // AHB_FENCE_STATUS_CLR
  CHECK (rsccTcs (0) == 0xd28); CHECK (gpuAllowed (Block::Rscc, 0x10)); CHECK (!gpuAllowed (Block::Rscc, 0x0));
  CHECK (cxMiscByte (0x27810) == 0x40); CHECK (gpuAllowed (Block::CxMisc, 0x50)); CHECK (!gpuAllowed (Block::CxMisc, 0x54));
  CHECK (!gpuAllowed (Block::CxMisc, 0x200)); CHECK (!gpuAllowed (Block::CxMisc, 0x204));                         // AO_COUNTER (written in S4)
  CHECK (gpuAllowed (Block::Drv2, 0xd00 + 0x2a0 * 2 + 0x20 + 12)); CHECK (gpuAllowed (Block::Drv2, 0xd10));
  CHECK (!gpuAllowed (Block::Drv2, 0xd00 + 0x2a0 * 3 + 0x20)); CHECK (!gpuAllowed (Block::Drv2, 0xd30 + 0x10));   // TCS3; past CMD_ENABLE
  CHECK (gpuAllowed (Block::Qfprom, 0x138)); CHECK (!gpuAllowed (Block::Qfprom, 0x13c)); CHECK (!gpuAllowed (Block::Qfprom, 0x0));
  CHECK (gpuAllowed (Block::CmdDb, 0x1fffc)); CHECK (!gpuAllowed (Block::CmdDb, 0x20000));
  CHECK (!gpuAllowed (Block::Smem, 0x0)); CHECK (!gpuAllowed (Block::Smem, 0xffc)); CHECK (gpuAllowed (Block::Smem, 0x1000));
  CHECK (!gpuAllowed (Block::Smem, 0x9e000)); CHECK (!gpuAllowed (Block::Smem, 0x1feffc)); CHECK (gpuAllowed (Block::Smem, 0x1ff000));
  CHECK (!gpuAllowed (Block::Smem, 0x200000));
}

static void decoding ()
{
  CHECK (!gpuCcReadable (0xffffffff)); CHECK (!gpuCcReadable (0x80000002)); CHECK (gpuCcReadable (0x80000001)); CHECK (gpuCcReadable (0x1));
  CHECK (!cxOn (0xffffffff, 0x80000000)); CHECK (!cxOn (0, 0)); CHECK (cxOn (1u << 16, 0)); CHECK (cxOn (0, 1u << 31)); CHECK (!cxOn (1u << 15, 0));
  CHECK (!strcmp (cxSeen (0xffffffff, 0x80000000), "undecodable")); CHECK (!strcmp (cxSeen (1u << 16, 0xffffffff), "undecodable"));
  CHECK (!strcmp (cxSeen (1u << 16, 0), "on")); CHECK (!strcmp (cxSeen (0, 0), "off"));
  CHECK (clockRuns (0x1)); CHECK (!clockRuns (0x80000001)); CHECK (!clockRuns (0xffffffff));
  CHECK (!std::strcmp (pllState (0xffffffff), "unknown")); CHECK (!std::strcmp (pllState (0x80000007), "locked")); CHECK (!std::strcmp (pllState (0), "off"));
  CHECK (smmuGlobalPages (0x40000015) == 32);
  CHECK (smmuLayoutOk (0x40000015, 32));
  CHECK (!smmuLayoutOk (0xc0000015, 32));                     // 32 global pages but of 64K: the bank offsets would be wrong
  CHECK (!smmuLayoutOk (0x30000015, 32));
}

static void cmddb ()
{
  Mem m{ std::vector<uint8_t> (kCmdDbBytes), Block::CmdDb };
  put32 (m, 0, 0x1); put32 (m, 4, CMDDB_MAGIC);
  // slave 0: ARC (3) with 3 entries at table 0, aux at 0x400; slave 1: BCM (5) with 2 entries at table 0x100, aux at 0x500
  put16 (m, 8, 3); put16 (m, 10, 0); put16 (m, 12, 0x400); put16 (m, 14, 3);
  put16 (m, 24, 5); put16 (m, 26, 0x100); put16 (m, 28, 0x500); put16 (m, 30, 2);
  auto entry = [&] (uint32_t table, unsigned n, const char *name, uint32_t addr, uint32_t auxLen, uint32_t auxOff) {
    const uint32_t e = CMDDB_DATA + table + CMDDB_ENTRY * n;
    std::memcpy (&m.b[e], name, std::strlen (name)); put32 (m, e + 16, addr); put16 (m, e + 20, auxLen); put16 (m, e + 22, auxOff);
  };
  entry (0, 0, "cx.lvl", 0x30000, 8, 0); entry (0, 1, "mx.lvl", 0x30010, 8, 8); entry (0, 2, "gfx.lvl", 0x30020, 32, 16);
  const uint16_t cx[] = { 0x10, 0x30, 0x40, 0 }, mx[] = { 0, 0, 0, 0 };
  for (int i = 0; i < 4; ++i) { put16 (m, CMDDB_DATA + 0x400 + 2 * i, cx[i]); put16 (m, CMDDB_DATA + 0x408 + 2 * i, mx[i]); }
  for (int i = 0; i < 16; ++i) put16 (m, CMDDB_DATA + 0x410 + 2 * i, i < 10 ? 0x40 + i : 0);
  entry (0x100, 0, "SH0", 0x50000, 8, 0); entry (0x100, 1, "MC0", 0x30030, 8, 8);    // MC0 with an ARC address: wrong slave
  put32 (m, CMDDB_DATA + 0x500, 1000); put16 (m, CMDDB_DATA + 0x504, 4); m.b[CMDDB_DATA + 0x506] = 2;
  const Reader r = { &m, memRead };
  ArcLevels a;
  CHECK (!cmdDbArc (r, "cx.lvl", &a)); CHECK (a.addr == 0x30000 && a.count == 3 && a.vlvl[0] == 0x10 && a.vlvl[2] == 0x40 && a.vlvl[3] == 0);
  CHECK (!cmdDbArc (r, "mx.lvl", &a)); CHECK (a.count == 0);                                                      // all zero: no levels
  CHECK (!cmdDbArc (r, "gfx.lvl", &a)); CHECK (a.count == 10 && a.vlvl[9] == 0x49);
  CmdDbEntry e;
  CHECK (!cmdDbFind (r, "SH0", CMDDB_BCM, &e)); CHECK (e.addr == 0x50000 && e.auxLen == 8 && e.auxOffset == CMDDB_DATA + 0x500);
  CHECK (cmdDbFind (r, "MC0", CMDDB_BCM, &e) != nullptr);
  CHECK (!std::strcmp (cmdDbFind (r, "ACV", CMDDB_BCM, &e), "absent"));
  CHECK (cmdDbFind (r, "SH0", CMDDB_ARC, &e) != nullptr);                                                         // right name, wrong slave
  entry (0x100, 1, "SH0", 0x50010, 8, 8);
  CHECK (!std::strcmp (cmdDbFind (r, "SH0", CMDDB_BCM, &e), "named more than once"));
  put32 (m, 4, 0);
  CHECK (!std::strcmp (cmdDbFind (r, "cx.lvl", CMDDB_ARC, &e), "no cmd-db magic"));
  CHECK (m.refused == 0);
}

static void smem (bool cachedItem)
{
  Mem m{ std::vector<uint8_t> (kSmemBytes), Block::Smem };
  const uint32_t toc = SMEM_TOC, base = 0x2000, size = 0x8000, line = 64;
  put32 (m, toc, 0x434f5424); put32 (m, toc + 4, 1); put32 (m, toc + 8, 2);
  put32 (m, toc + 0x20 + 12, 0x0001fffe);                                   // entry 0: not global
  put32 (m, toc + 0x50, base); put32 (m, toc + 0x54, size); put32 (m, toc + 0x5c, 0xfffefffe); put32 (m, toc + 0x60, line);
  put32 (m, base, 0x54525024); put32 (m, base + 4, 0xfffefffe); put32 (m, base + 8, size);
  // uncached: an item 12 of 8 bytes, then (unless cachedItem) item 137 of 0x30 bytes
  uint32_t at = 0x20;
  put32 (m, base + at, 0xa5a5 | 12u << 16); put32 (m, base + at + 4, 8); put32 (m, base + at + 8, 0); at += 16 + 8;
  uint32_t item;
  if (!cachedItem) { put32 (m, base + at, 0xa5a5 | 137u << 16); put32 (m, base + at + 4, 0x30); put32 (m, base + at + 8, 0); item = base + at + 16; at += 16 + 0x30; }
  const uint32_t freeU = at;
  uint32_t freeC = size;
  if (cachedItem) {                                                          // the header in the last cache line, data below it
    const uint32_t e = size - line;
    put32 (m, base + e, 0xa5a5 | 137u << 16); put32 (m, base + e + 4, 0x30); put32 (m, base + e + 8, 0);
    item = base + e - 0x30; freeC = e - 0x30 - line;
  }
  put32 (m, base + 12, freeU); put32 (m, base + 16, freeC);
  put32 (m, item, 0x000f0010); put32 (m, item + 4, 639); put32 (m, item + 8, 0x20001);
  const Reader r = { &m, memRead };
  SocInfo s;
  const char *why = smemSocInfo (r, &s);
  CHECK (!why); if (why) std::printf ("  smem: %s\n", why);
  CHECK (s.id == 639 && s.fmt == 0x000f0010 && s.version == 0x20001 && s.itemOffset == item && s.uncached == (cachedItem ? 0u : 1u));
  CHECK (m.refused == 0);
  // the same partition moved into the first page, which the allowlist does not admit: refused, not read
  put32 (m, toc + 0x50, 0x0);
  CHECK (smemSocInfo (r, &s) != nullptr);
  put32 (m, toc + 0x50, 0x9d000); put32 (m, toc + 0x54, 0x2000);           // partly past the readable range
  CHECK (smemSocInfo (r, &s) != nullptr);
}

int main ()
{
  allowlist ();
  decoding ();
  cmddb ();
  smem (false);
  smem (true);
  std::printf ("probe_test: %s\n", failures ? "FAILED" : "ok");
  return failures ? 1 : 0;
}
