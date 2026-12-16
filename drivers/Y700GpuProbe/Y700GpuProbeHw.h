// SPDX-License-Identifier: MIT AND BSD-2-Clause-Patent
// Y700 (task G0): register facts, the register allowlist and the pure decoders of the read-only GPU probe. No hardware access here: the
// probe (Y700GpuProbeRead.cpp) passes every offset through gpuAllowed before its one load, and tests/probe_test.cpp runs all of this on
// the build machine.
// Ported facts (ORIGIN.toml): offsets and bits from yzddmr6/onepluspad-2pro-macos@403128f:drivers/soc/gpu/PianoA830/adreno830/A830Regs.h,
// windows from .../erhai/ErhaiGpuInputs.h (checked against the Y700's live tree in docs/gpu-plan.md section 4 and again by tools/mkadt.py
// --gpu), the CX GDSC predicate from the same repository at e96b233 (PianoA830Survey.cpp: CFG_GDSCR POWER_UP_COMPLETE or CX_GDSCR PWR_ON),
// the cmd-db walk from .../platform/sm8750/Sm8750Rpmh.c (Sm8750CmdDbFind, Sm8750CmdDbArc) and the SMEM walk from
// .../platform/sm8750/Sm8750SocInfo.c (global_entry, find_item, Sm8750SocInfoRead), both MIT, reduced to what the probe logs.
#ifndef Y700_GPU_PROBE_HW_H
#define Y700_GPU_PROBE_HW_H
#include <stdint.h>

// /chosen/y700-gpu, written by tools/mkadt.py --gpu (tablet only) after it compared the live tree; the driver compares again.
struct Y700GpuPlace {
  uint64_t gcc, gpucc, smmu, gmu, cxmisc, drv2, cmddb, smem, qfprom, flags;
};

namespace y700gpu {
// Windows (base, bytes). The GMU window holds RSCC (0x3d50000) and the GMU AO block.
constexpr uint64_t kGcc = 0x100000, kGccBytes = 0x1f4200;
constexpr uint64_t kGpuCc = 0x3d90000, kGpuCcBytes = 0x9800;
constexpr uint64_t kSmmu = 0x3da0000, kSmmuBytes = 0x40000;
constexpr uint64_t kGmu = 0x3d37000, kGmuBytes = 0x68000;
constexpr uint64_t kRscc = 0x3d50000, kRsccBytes = 0x10000;
constexpr uint64_t kCxMisc = 0x3d9e000, kCxMiscBytes = 0x2000;
constexpr uint64_t kDrv2 = 0x16520000, kDrv2Bytes = 0x10000;
constexpr uint64_t kCmdDb = 0x81c60000, kCmdDbBytes = 0x20000;
constexpr uint64_t kSmem = 0x81d00000, kSmemBytes = 0x200000;
constexpr uint64_t kQfprom = 0x221c8000, kQfpromBytes = 0x1000;

// GCC (A830Regs.h:631-639). Only three pages of GCC are mapped: GPLL0 (0x0), the votes (0x52000), the GPU branches (0x71000).
constexpr uint32_t GCC_GPLL0_MODE = 0x0, GCC_GPLL0_L = 0x10, GCC_GPLL0_ALPHA = 0x14;
constexpr uint32_t GCC_BRANCH_VOTE = 0x52000, GCC_GPLL_VOTE = 0x52020;
constexpr uint32_t GCC_GPU_CFG_AHB = 0x71004, GCC_GPU_GEMNOC_GFX = 0x71010, GCC_DDRSS_GPU_AXI = 0x71150;
constexpr uint32_t GCC_GPLL0_VOTE_GPU = (1u << 15) | (1u << 16);
// GPU_CC (A830Regs.h:640-672)
constexpr uint32_t CC_PLL0_MODE = 0x0, CC_PLL0_OPMODE = 0x4, CC_PLL0_L = 0x10, CC_PLL0_ALPHA = 0x14, CC_PLL0_USER = 0x18, CC_PLL0_USER_U = 0x1c;
constexpr uint32_t CC_PLL0_CFG = 0x20, CC_PLL0_CFG_U = 0x24, CC_PLL0_CFG_U1 = 0x28;
constexpr uint32_t CC_HLOS1_VOTE_SMMU = 0x7000, CC_XO_BCR = 0x9000, CC_RSCC_XO_AON = 0x9004, CC_CXO_AON = 0x9008, CC_DEMET = 0x9010;
constexpr uint32_t CC_GX_BCR = 0x905c, CC_GX_AHB_FF = 0x9064, CC_CX_BCR = 0x907c, CC_CX_GDSCR = 0x9080, CC_CX_CFG_GDSCR = 0x9084;
constexpr uint32_t CC_CX_GDS_HW_CTRL = 0x9094, CC_AHB = 0x90bc, CC_SLEEP = 0x90cc, CC_CX_GMU = 0x90d4, CC_CXO = 0x90e4, CC_HUB_CX_INT = 0x90e8;
constexpr uint32_t CC_GMU_BCR = 0x9314, CC_GMU_CMD_RCGR = 0x9318, CC_CB_BCR = 0x93a0, CC_CB = 0x93a4, CC_RSCC_HUB_AON = 0x93a8;
constexpr uint32_t CC_FAST_HUB_BCR = 0x93e4, CC_HUB_AON = 0x93e8, CC_HUB_CMD_RCGR = 0x93ec;
constexpr uint32_t GDSC_PWR_ON = 1u << 31, GDSC_CFG_POWER_UP_COMPLETE = 1u << 16;
constexpr uint32_t PLL_LOCK_DET = 1u << 31, PLL_OUTCTRL = 1u << 0;
// GPU SMMU (A830Regs.h:712-788)
constexpr uint32_t SMMU_SCR0 = 0x0, SMMU_SACR = 0x10, SMMU_IDR0 = 0x20, SMMU_IDR1 = 0x24, SMMU_IDR2 = 0x28;
constexpr uint32_t SMMU_SGFAR = 0x40, SMMU_SGFAR_HI = 0x44, SMMU_SGFSR = 0x48, SMMU_SGFSYNR0 = 0x50;
constexpr uint32_t SMMU_SMR0 = 0x800, SMMU_S2CR0 = 0xc00, SMMU_CBAR0 = 0x1000, SMMU_CBA2R0 = 0x1800;
constexpr uint32_t SMMU_PAGE = 0x1000, SMMU_MAX_GROUPS = 128, SMMU_MAX_BANKS = 64;
constexpr uint32_t SMMU_GLOBAL_PAGES = 32;            // IDR1.NUMPAGENDXB = 4 on SM8750 (A830_SMMU_IDR1_SM8750 0x40000015); others: banks unread
constexpr uint32_t CB_SCTLR = 0x0, CB_ACTLR = 0x4, CB_TTBR0 = 0x20, CB_TTBR0_HI = 0x24, CB_TCR = 0x30, CB_MAIR0 = 0x38;
constexpr uint32_t CB_FSR = 0x58, CB_FAR = 0x60, CB_FAR_HI = 0x64, CB_FSYNR0 = 0x68;
constexpr uint32_t SCR0_CLIENTPD = 1u << 0, SCR0_USFCFG = 1u << 10;
// GMU window byte offsets: 4 * dword - 0x37000 (A830_GMU_REG_BYTE); RSCC window: 4 * dword (A830_RSCC_REG_BYTE)
constexpr uint32_t gmuByte (uint32_t dw) { return 4u * dw - 0x37000u; }
constexpr uint32_t GMU_CM3_SYSRESET = gmuByte (0x1f800), GMU_CM3_BOOT_CONFIG = gmuByte (0x1f801), GMU_CM3_FW_INIT = gmuByte (0x1f81c);
constexpr uint32_t GMU_GFX_PWR_CLK = gmuByte (0x1f7e8), GMU_RPMH_PWR_STATE = gmuByte (0x1f7e9), GMU_HFI_CTRL = gmuByte (0x1f980);
constexpr uint32_t GMU_G2H_INFO = gmuByte (0x1f992), GMU_G2H_MASK = gmuByte (0x1f993), GMU_GENERAL_10 = gmuByte (0x1f9ca), GMU_GENERAL_11 = gmuByte (0x1f9cb);
constexpr uint32_t GMU_AO_HOST_INT = gmuByte (0x23b05), GMU_RSCC_ACK = gmuByte (0x23b08), GMU_CX_BUSY = gmuByte (0x23b0c), GMU_AHB_FENCE = gmuByte (0x23b13);
constexpr uint32_t GMU_DTCM_CORE_FW = gmuByte (0x1c400 + 0xff8), GMU_DTCM_PWR_FW = gmuByte (0x1c400 + 0xffa), GMU_DTCM_HFI = gmuByte (0x1c400 + 0xffc);
constexpr uint32_t RSCC_STATUS0 = 4u * 0x4, RSCC_SEQ_BUSY = 4u * 0x101;
constexpr uint32_t rsccTcs (unsigned n) { return 4u * (0x34au + 0xa8u * n); }
// CX_MISC byte offsets: 4 * dword - 0x9e000 (A830_CX_MISC_REG_BYTE); AHB AON, GMU, CP, VBIF_SMMU, HOST controls are dwords 0x27810..0x27814
constexpr uint32_t cxMiscByte (uint32_t dw) { return 4u * dw - 0x9e000u; }
// apps RSC DRV-2 (PianoA830Survey.cpp survey_drv2): id 0x0, config 0xc, IRQ enable/status 0xd00/0xd04, TCS t at 0xd00 + t * 0x2a0
constexpr uint32_t DRV_ID = 0x0, DRV_CONFIG = 0xc, DRV_IRQ_ENABLE = 0xd00, DRV_IRQ_STATUS = 0xd04, DRV_TCS0 = 0xd00, DRV_TCS_STRIDE = 0x2a0;
// QFPROM speed bin: 0x138, bits [8:0] (ErhaiGpuInputs.h:35-36; live tree gpu-speed-bin@138)
constexpr uint32_t QFPROM_SPEEDBIN = 0x138, SPEEDBIN_MASK = 0x1ff;
// SMEM (Sm8750SocInfo.h): readable pages on the reference's tablet; any other page took a synchronous external abort there
constexpr uint32_t SMEM_TOC = 0x1ff000, SMEM_GLOBAL_START = 0x1000, SMEM_GLOBAL_END = 0x9e000, SMEM_SOCINFO_ITEM = 137;
// cmd-db (Sm8750Rpmh.h:55-62)
constexpr uint32_t CMDDB_MAGIC = 0x0c0330db, CMDDB_SLAVES = 8, CMDDB_DATA = 144, CMDDB_ENTRY = 24, CMDDB_ARC = 3, CMDDB_BCM = 5;

enum class Block : uint8_t { Gcc, GpuCc, Smmu, Gmu, Rscc, CxMisc, Drv2, Qfprom, CmdDb, Smem };

static inline bool inList (uint32_t off, const uint32_t *list, unsigned n)
{
  for (unsigned i = 0; i < n; ++i)
    if (list[i] == off) return true;
  return false;
}

// The allowlist. Every load the probe issues is checked here first; anything else is not read (and logged). Registers are named one by one,
// except the SMMU's stream-match and bank tables (indexed, bounded) and the two DRAM regions (cmd-db, SMEM), which are read as data.
static inline bool gpuAllowed (Block b, uint32_t off)
{
  if (off & 3) return false;
  switch (b) {
    case Block::Gcc: {
      static const uint32_t l[] = { GCC_GPLL0_MODE, GCC_GPLL0_L, GCC_GPLL0_ALPHA, GCC_BRANCH_VOTE, GCC_GPLL_VOTE, GCC_GPU_CFG_AHB, GCC_GPU_GEMNOC_GFX,
                                    GCC_DDRSS_GPU_AXI };
      return inList (off, l, sizeof l / sizeof l[0]);
    }
    case Block::GpuCc: {
      static const uint32_t l[] = { CC_PLL0_MODE, CC_PLL0_OPMODE, CC_PLL0_L, CC_PLL0_ALPHA, CC_PLL0_USER, CC_PLL0_USER_U, CC_PLL0_CFG, CC_PLL0_CFG_U,
                                    CC_PLL0_CFG_U1, CC_HLOS1_VOTE_SMMU, CC_XO_BCR, CC_RSCC_XO_AON, CC_CXO_AON, CC_DEMET, CC_GX_BCR, CC_GX_AHB_FF,
                                    CC_CX_BCR, CC_CX_GDSCR, CC_CX_CFG_GDSCR, CC_CX_GDS_HW_CTRL, CC_AHB, CC_SLEEP, CC_CX_GMU, CC_CXO, CC_HUB_CX_INT,
                                    CC_GMU_BCR, CC_GMU_CMD_RCGR, CC_GMU_CMD_RCGR + 4, CC_CB_BCR, CC_CB, CC_RSCC_HUB_AON, CC_FAST_HUB_BCR, CC_HUB_AON,
                                    CC_HUB_CMD_RCGR, CC_HUB_CMD_RCGR + 4 };
      return inList (off, l, sizeof l / sizeof l[0]);
    }
    case Block::Smmu: {
      static const uint32_t g[] = { SMMU_SCR0, SMMU_SACR, SMMU_IDR0, SMMU_IDR1, SMMU_IDR2, SMMU_SGFAR, SMMU_SGFAR_HI, SMMU_SGFSR, SMMU_SGFSYNR0 };
      static const uint32_t cb[] = { CB_SCTLR, CB_ACTLR, CB_TTBR0, CB_TTBR0_HI, CB_TCR, CB_MAIR0, CB_FSR, CB_FAR, CB_FAR_HI, CB_FSYNR0 };
      if (inList (off, g, sizeof g / sizeof g[0])) return true;
      if (off >= SMMU_SMR0 && off < SMMU_SMR0 + 4 * SMMU_MAX_GROUPS) return true;
      if (off >= SMMU_S2CR0 && off < SMMU_S2CR0 + 4 * SMMU_MAX_GROUPS) return true;
      if (off >= SMMU_CBAR0 && off < SMMU_CBAR0 + 4 * SMMU_MAX_BANKS) return true;
      if (off >= SMMU_CBA2R0 && off < SMMU_CBA2R0 + 4 * SMMU_MAX_BANKS) return true;
      const uint32_t first = SMMU_GLOBAL_PAGES * SMMU_PAGE;
      return off >= first && off < kSmmuBytes && inList (off & (SMMU_PAGE - 1), cb, sizeof cb / sizeof cb[0]);
    }
    case Block::Gmu: {
      static const uint32_t l[] = { GMU_CM3_SYSRESET, GMU_CM3_BOOT_CONFIG, GMU_CM3_FW_INIT, GMU_GFX_PWR_CLK, GMU_RPMH_PWR_STATE, GMU_G2H_INFO,
                                    GMU_G2H_MASK, GMU_HFI_CTRL, GMU_GENERAL_10, GMU_GENERAL_11, GMU_AO_HOST_INT, GMU_RSCC_ACK, GMU_CX_BUSY,
                                    GMU_AHB_FENCE, GMU_DTCM_CORE_FW, GMU_DTCM_PWR_FW, GMU_DTCM_HFI };
      return inList (off, l, sizeof l / sizeof l[0]);
    }
    case Block::Rscc: {
      static const uint32_t l[] = { RSCC_STATUS0, RSCC_SEQ_BUSY, rsccTcs (0), rsccTcs (1), rsccTcs (2), rsccTcs (3) };
      return inList (off, l, sizeof l / sizeof l[0]);
    }
    case Block::CxMisc:
      return off >= cxMiscByte (0x27810) && off <= cxMiscByte (0x27814);
    case Block::Drv2: {
      if (off == DRV_ID || off == DRV_CONFIG || off == DRV_IRQ_ENABLE || off == DRV_IRQ_STATUS) return true;
      for (uint32_t t = 0; t < 3; ++t)
        for (uint32_t wait = 0x10; wait <= 0x20; wait += 0x10)                 // the register layout depends on the version (v2: 0x10, else 0x20)
          for (uint32_t r = 0; r < 4; ++r)
            if (off == DRV_TCS0 + t * DRV_TCS_STRIDE + wait + 4 * r) return true;
      return false;
    }
    case Block::Qfprom:
      return off == QFPROM_SPEEDBIN;
    case Block::CmdDb:
      return off < kCmdDbBytes;
    case Block::Smem:
      return (off >= SMEM_GLOBAL_START && off < SMEM_GLOBAL_END) || (off >= SMEM_TOC && off < kSmemBytes);
  }
  return false;
}

// Decoding. A value of all ones (what an unclocked or absent block often returns) counts as off everywhere.
static inline bool undecodable (uint32_t v) { return v == 0xffffffffu; }
static inline bool clockRuns (uint32_t cbcr) { return !undecodable (cbcr) && !(cbcr & (1u << 31)); }    // CLK_OFF clear
// G0's gate for GPU_CC: GCC_GPU_CFG_AHB enabled (bit 0). Stricter than reference A's survey, which also took hardware control (bit 1).
// CLK_OFF (bit 31) is deliberately no criterion: this branch is hardware clock gated, so CLK_OFF reads 1 while the bus is idle and the
// access itself ungates it (reference A, PianoA830Survey.cpp:6 at e96b233: "its CLK_OFF is no criterion: hardware clock gated"). The
// summary still says which case it was (gcc=ahb-on or ahb-on-hwgated).
static inline bool gpuCcReadable (uint32_t ahb) { return !undecodable (ahb) && (ahb & 1u); }
// CX GDSC on, as reference A decides at e96b233.
static inline bool cxOn (uint32_t cfgGdscr, uint32_t gdscr)
{
  if (undecodable (cfgGdscr) || undecodable (gdscr)) return false;
  return (cfgGdscr & GDSC_CFG_POWER_UP_COMPLETE) || (gdscr & GDSC_PWR_ON);
}
// What the summary reports for CX: an all-ones register in either is not a measured "off" (cxOn() is false then, so the gates stay shut).
static inline const char *cxSeen (uint32_t cfgGdscr, uint32_t gdscr)
{
  return undecodable (cfgGdscr) || undecodable (gdscr) ? "undecodable" : cxOn (cfgGdscr, gdscr) ? "on" : "off";
}
static inline const char *pllState (uint32_t mode)
{
  if (undecodable (mode)) return "unknown";
  return (mode & PLL_LOCK_DET) ? "locked" : (mode & PLL_OUTCTRL) ? "out-unlocked" : "off";
}
static inline uint32_t smmuGlobalPages (uint32_t idr1) { return 2u << ((idr1 >> 28) & 7u); }
// The context banks sit at (global pages + n) pages of 4 KiB only if IDR1 says 4 KiB pages (bit 31 clear) and SM8750's page count: otherwise
// the offsets name other registers, so the banks are not read. Ported from onepluspad-2pro-macos@e96b233:drivers/soc/gpu/PianoA830/adreno830/
// A830Smmu.cpp:111 (A830_SMMU_IDR1_PAGESIZE_64K must be clear, A830Regs.h:774).
static const uint32_t SMMU_IDR1_PAGESIZE_64K = 1u << 31;
static inline bool smmuLayoutOk (uint32_t idr1, uint32_t pages) { return !(idr1 & SMMU_IDR1_PAGESIZE_64K) && smmuGlobalPages (idr1) == pages; }

// A reader of one window: read (offset) -> value, ok false if the allowlist refused it (nothing issued). Used by the parsers below, so that
// the host test can give them memory and the probe its mappings.
struct Reader {
  void *cookie;
  bool (*read) (void *cookie, uint32_t offset, uint32_t *value);
  bool byte (uint32_t off, uint8_t *v) const
  {
    uint32_t w;
    if (!read (cookie, off & ~3u, &w)) return false;
    *v = uint8_t (w >> (8 * (off & 3)));
    return true;
  }
  bool le16 (uint32_t off, uint32_t *v) const
  {
    uint8_t a, b;
    if (!byte (off, &a) || !byte (off + 1, &b)) return false;
    *v = uint32_t (a) | uint32_t (b) << 8;
    return true;
  }
  bool le32 (uint32_t off, uint32_t *v) const
  {
    uint32_t lo, hi;
    if (!le16 (off, &lo) || !le16 (off + 2, &hi)) return false;
    *v = lo | hi << 16;
    return true;
  }
};

// cmd-db: one entry by its 8-byte name (Sm8750CmdDbFind). 0 found once with the slave expected, else a reason.
struct CmdDbEntry {
  uint32_t slave, addr, auxLen, auxOffset;
};
static inline const char *cmdDbFind (const Reader &r, const char *name, uint32_t slave, CmdDbEntry *out)
{
  uint8_t key[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
  unsigned length = 0, matches = 0;
  while (length < 8 && name[length]) { key[length] = uint8_t (name[length]); ++length; }
  uint32_t magic;
  if (!r.le32 (4, &magic)) return "header not readable";
  if (magic != CMDDB_MAGIC) return "no cmd-db magic";
  CmdDbEntry found = { 0, 0, 0, 0 };
  for (uint32_t i = 0; i < CMDDB_SLAVES; ++i) {
    uint32_t h = 8 + 16 * i, id, t, d, count;
    if (!r.le16 (h, &id) || !r.le16 (h + 2, &t) || !r.le16 (h + 4, &d) || !r.le16 (h + 6, &count)) return "slave header not readable";
    if (!id) break;
    const uint32_t table = CMDDB_DATA + t, data = CMDDB_DATA + d;
    if (table > kCmdDbBytes || count > (kCmdDbBytes - table) / CMDDB_ENTRY || data > kCmdDbBytes) return "slave table out of range";
    for (uint32_t n = 0; n < count; ++n) {
      const uint32_t e = table + CMDDB_ENTRY * n;
      bool same = true;
      for (uint32_t k = 0; k < 8 && same; ++k) {
        uint8_t c;
        if (!r.byte (e + k, &c)) return "entry not readable";
        same = c == key[k];
      }
      if (!same) continue;
      ++matches;
      uint32_t addr, auxLen, auxOff;
      if (!r.le32 (e + 16, &addr) || !r.le16 (e + 20, &auxLen) || !r.le16 (e + 22, &auxOff)) return "entry not readable";
      found = CmdDbEntry { id, addr, auxLen, data + auxOff };
    }
  }
  if (!matches) return "absent";
  if (matches != 1) return "named more than once";
  if (found.slave != slave || (found.addr >> 16) != slave || (found.addr & 3)) return "wrong slave or address";
  if (found.auxOffset > kCmdDbBytes || found.auxLen > kCmdDbBytes - found.auxOffset) return "aux out of range";
  *out = found;
  return nullptr;
}

// An ARC's voltage levels (Sm8750CmdDbArc: count up to the zero padding; none if nothing follows entry 0). Up to 16 levels are kept.
struct ArcLevels {
  uint32_t addr, count;
  uint16_t vlvl[16];
};
static inline const char *cmdDbArc (const Reader &r, const char *name, ArcLevels *out)
{
  CmdDbEntry e;
  if (const char *why = cmdDbFind (r, name, CMDDB_ARC, &e)) return why;
  const uint32_t entries = e.auxLen / 2;
  uint32_t num = 1, prev = 0, level;
  bool dummy = true;
  if (entries && !r.le16 (e.auxOffset, &prev)) return "aux not readable";
  for (; num < entries; ++num) {
    if (!r.le16 (e.auxOffset + 2 * num, &level)) return "aux not readable";
    if (level) dummy = false;
    if (prev && !level) break;
    prev = level;
  }
  if (!dummy && num > 16) return "more than 16 levels";
  out->addr = e.addr;
  out->count = dummy ? 0 : num;
  for (uint32_t i = 0; i < 16; ++i) {
    uint32_t v = 0;
    if (i < out->count && !r.le16 (e.auxOffset + 2 * i, &v)) return "aux not readable";
    out->vlvl[i] = uint16_t (v);
  }
  return nullptr;
}

// SMEM item 137 (struct socinfo): fmt, id, version, from the global partition (global_entry, find_item, Sm8750SocInfoRead). Every read
// goes through the reader, whose allowlist holds only the two pages ranges that are readable on the reference's tablet.
struct SocInfo {
  uint32_t fmt, id, version, itemOffset, itemBytes, uncached;
};
static inline const char *smemSocInfo (const Reader &r, SocInfo *out)
{
  constexpr uint32_t TocMagic = 0x434f5424, PartMagic = 0x54525024, HostGlobal = 0xfffe, TocHeader = 0x20, TocEntry = 48;
  constexpr uint32_t PartHeader = 0x20, ItemHeader = 16, Canary = 0xa5a5, TocMax = (0x1000 - TocHeader) / TocEntry;
  uint32_t magic, version, count;
  if (!r.le32 (SMEM_TOC, &magic) || !r.le32 (SMEM_TOC + 4, &version) || !r.le32 (SMEM_TOC + 8, &count)) return "partition table not readable";
  if (magic != TocMagic || version != 1 || !count || count > TocMax) return "no partition table";
  uint32_t base = 0, size = 0, cacheline = 0, found = 0;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t e = SMEM_TOC + TocHeader + i * TocEntry;
    uint32_t hosts, o, s, c;
    if (!r.le32 (e + 12, &hosts)) return "table entry not readable";
    if ((hosts & 0xffff) != HostGlobal || (hosts >> 16) != HostGlobal) continue;
    if (!r.le32 (e, &o) || !r.le32 (e + 4, &s) || !r.le32 (e + 16, &c)) return "table entry not readable";
    if (!o || !s) continue;
    if (found++) return "two global partitions";
    base = o; size = s; cacheline = c;
  }
  if (!found) return "no global partition";
  if ((base & 7) || size < PartHeader || uint64_t (base) + size > SMEM_TOC || !cacheline || (cacheline & (cacheline - 1)) || cacheline > 0x1000)
    return "global partition entry inconsistent";
  const uint32_t stride = cacheline < ItemHeader ? ItemHeader : cacheline;
  uint32_t pm, ph, psize, freeU, freeC;
  if (!r.le32 (base, &pm) || !r.le32 (base + 4, &ph) || !r.le32 (base + 8, &psize) || !r.le32 (base + 12, &freeU) || !r.le32 (base + 16, &freeC))
    return "partition header not readable";
  if (pm != PartMagic || ph != (HostGlobal | HostGlobal << 16) || psize != size || freeU < PartHeader || freeU > freeC || freeC > size || size < stride)
    return "partition header inconsistent";
  uint32_t item = 0, bytes = 0, uncached = 0;
  bool have = false;
  for (uint32_t at = PartHeader; at < freeU && !have;) {                   // uncached items, growing up from the header
    uint32_t w0, w1, w2;
    if ((at & 3) || freeU - at < ItemHeader) return "uncached list corrupt";
    if (!r.le32 (base + at, &w0) || !r.le32 (base + at + 4, &w1) || !r.le32 (base + at + 8, &w2)) return "uncached item not readable";
    const uint64_t data = uint64_t (at) + ItemHeader + (w2 >> 16), end = data + w1;
    if ((w0 & 0xffff) != Canary || (w2 & 0xffff) > w1 || end > freeU) return "uncached list corrupt";
    if ((w0 >> 16) == SMEM_SOCINFO_ITEM) { item = uint32_t (data); bytes = w1 - (w2 & 0xffff); uncached = 1; have = true; }
    at = uint32_t (end);
  }
  for (uint32_t e = size - stride; !have && e > freeC;) {                  // cached items, growing down from the end
    uint32_t w0, w1, w2;
    if (e & 3) return "cached list corrupt";
    if (!r.le32 (base + e, &w0) || !r.le32 (base + e + 4, &w1) || !r.le32 (base + e + 8, &w2)) return "cached item not readable";
    if ((w0 & 0xffff) != Canary || (w2 & 0xffff) > w1 || w1 > e - freeC) return "cached list corrupt";
    const uint32_t data = e - w1;
    if ((w0 >> 16) == SMEM_SOCINFO_ITEM) { item = data; bytes = w1 - (w2 & 0xffff); have = true; break; }
    if (data <= freeC + stride) break;
    e = data - stride;
  }
  if (!have) return "item 137 absent";
  if (item & 3) return "item 137 misaligned";
  if (bytes < 12) return "item 137 too short";
  out->itemOffset = base + item;
  out->itemBytes = bytes;
  out->uncached = uncached;
  if (!r.le32 (out->itemOffset, &out->fmt) || !r.le32 (out->itemOffset + 4, &out->id) || !r.le32 (out->itemOffset + 8, &out->version))
    return "item 137 not readable";
  return nullptr;
}
}
#endif
