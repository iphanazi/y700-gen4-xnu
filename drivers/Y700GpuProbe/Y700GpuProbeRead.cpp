// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task G0): y700-gpu-probe=1, the read-only GPU probe of docs/gpu-plan.md (section 6, G0). It records the state ABL (fastboot boot)
// or the Aloha UEFI firmware left the GPU's clocks, power domains, SMMU, GMU and RPMh in, and changes none of it.
//
// This file reads every register block of the probe, a translation unit of its own, and it cannot write (the DRAM tables, cmd-db and SMEM,
// are Y700GpuProbeMem.cpp, called last):
//   - every window is mapped kIOMapReadOnly and uncached (Y700GpuProbeWin.h), so a store would fault instead of reaching the hardware;
//   - the only access is rd(): the allowlist (gpuAllowed, Y700GpuProbeHw.h) first, then one 32-bit load; there is no store helper;
//   - drivers/Y700GpuProbe/compile.py checks the object: no smc/hvc, every store is to the stack (sp or x29), and its undefined symbols
//     are only the mapping and logging calls listed there (and y700gpuProbeMemory).
// Order, safest first (docs/gpu-plan.md section 5): GCC (always on); GPU_CC only if GCC_GPU_CFG_AHB is enabled; the SMMU only if the CX
// GDSC is on and its clock runs; the GMU, RSCC and CX_MISC only with the CX GDSC and their clocks; DRV-2 (always on); the speed-bin fuse;
// then the two DRAM regions: cmd-db and, last, SMEM (on the reference's tablet some SMEM pages abort; the allowlist keeps to the two
// that did not, and a line before it says so). Never: the GX block, the GPU core, the ZAP carve-out, LLCC. A line comes before every block,
// so a hang is attributable; each block's values are read once into locals and the decisions are made from those.
// Ported: the register lists and decisions of yzddmr6/onepluspad-2pro-macos@403128f:drivers/soc/gpu/PianoA830/board/PianoA830Survey.cpp
// (accessor :52-58, survey_gcc, survey_gpucc, survey_smmu, survey_gmu, survey_drv2) with the CX predicate of e96b233; the log lines are ours.
#include "Y700GpuProbeWin.h"
#include "Y700GpuProbe.h"

using namespace y700gpu;

namespace {
const char *yn (bool on) { return on ? "on" : "off"; }

// A GCC/GPU_CC branch (CBCR): bit 0 enable, bit 1 hardware control, bit 31 CLK_OFF.
const char *branch (uint32_t v)
{
  if (undecodable (v)) return "unknown";
  if (!(v & 1)) return (v & 2) ? "off-hw" : "off";
  return (v & 0x80000000U) ? "enabled-clk-off" : "on";
}

// What the summary line reports: a gate (bool) says whether a block may be read; the strings say what was actually seen, so a mapping
// failure or an all-ones register is never reported as a measured state.
struct State {
  bool gpucc, cx, ahb, gmu, smmuClk;
  const char *gcc, *smmu, *drv2, *cmddb, *cxSeen, *pll0Seen, *gmuSeen;
  uint32_t soc, bin;
  bool socRead, binRead;
};
}

void y700gpuProbe (const Y700GpuPlace *place)
{
  State st = { false, false, false, false, false, "unread", "skipped", "unread", "unread", "unread", "unread", "skipped", 0, 0, false, false };
  IOLog ("Y700Gpu: probe start (read-only: no register writes, no votes, no SCM calls, no ZAP/GX/LLCC)\n");

  // 1. GCC: three pages of it, always on.
  // The GPU branches come first and are logged on their own, so the clock state is in the log before anything else of GCC is read.
  IOLog ("Y700Gpu: GCC %#llx: GPU branches first, then GPLL0 and its GPU votes\n", place->gcc);
  {
    Win gpu = mapReadOnly (Block::Gcc, place->gcc, 0x71000, 0x1000);
    if (!gpu.va) {
      IOLog ("Y700Gpu: GCC read-only mapping failed\n");
      st.gcc = "unmapped";
    } else {
      const uint32_t ahb = rd (gpu, GCC_GPU_CFG_AHB), gemnoc = rd (gpu, GCC_GPU_GEMNOC_GFX), axi = rd (gpu, GCC_DDRSS_GPU_AXI);
      IOLog ("Y700Gpu: GCC branches: GPU_CFG_AHB=%08x (%s) GEMNOC_GFX=%08x (%s) DDRSS_GPU_AXI=%08x (%s)\n", ahb, branch (ahb), gemnoc, branch (gemnoc), axi,
             branch (axi));
      st.gpucc = gpuCcReadable (ahb);
      st.gcc = undecodable (ahb) ? "undecodable" : !st.gpucc ? "ahb-off" : clockRuns (ahb) ? "ahb-on" : "ahb-on-hwgated";
      if (gpu.refused) IOLog ("Y700Gpu: GCC: %u reads refused by the allowlist\n", gpu.refused);
    }
    drop (gpu);
    Win pll = mapReadOnly (Block::Gcc, place->gcc, 0, 0x1000);
    Win vote = mapReadOnly (Block::Gcc, place->gcc, GCC_BRANCH_VOTE, 0x1000);
    if (!pll.va || !vote.va) IOLog ("Y700Gpu: GCC GPLL0 read-only mapping failed\n");
    else {
      const uint32_t mode = rd (pll, GCC_GPLL0_MODE), l = rd (pll, GCC_GPLL0_L), alpha = rd (pll, GCC_GPLL0_ALPHA);
      const uint32_t bvote = rd (vote, GCC_BRANCH_VOTE), gvote = rd (vote, GCC_GPLL_VOTE);
      IOLog ("Y700Gpu: GCC: GPLL0_MODE=%08x L=%08x ALPHA=%08x BRANCH_VOTE=%08x GPLL_VOTE=%08x\n", mode, l, alpha, bvote, gvote);
      IOLog ("Y700Gpu: GCC: GPU config AHB %s, GPLL0 GPU votes %s, GPLL0 %s\n", st.gpucc ? "enabled" : "NOT enabled",
             undecodable (bvote) ? "unknown" : (bvote & GCC_GPLL0_VOTE_GPU) == GCC_GPLL0_VOTE_GPU ? "set" : "not set", pllState (mode));
      if (pll.refused + vote.refused) IOLog ("Y700Gpu: GCC: %u reads refused by the allowlist\n", pll.refused + vote.refused);
    }
    drop (pll); drop (vote);
  }

  // 2. GPU_CC, only with GCC_GPU_CFG_AHB enabled.
  if (!st.gpucc) {
    IOLog ("Y700Gpu: GPU_CC: skipped (GCC_GPU_CFG_AHB not enabled): CX blocks stay unread\n");
  } else {
    IOLog ("Y700Gpu: GPU_CC %#llx: CX GDSC and branches first, then PLL0, RCGs, resets\n", place->gpucc);
    Win w = mapReadOnly (Block::GpuCc, place->gpucc, 0, kGpuCcBytes);
    if (!w.va) {
      IOLog ("Y700Gpu: GPU_CC read-only mapping failed\n");
      st.cxSeen = st.pll0Seen = "unmapped";
    } else {
      const uint32_t gdscr = rd (w, CC_CX_GDSCR), cfgGdscr = rd (w, CC_CX_CFG_GDSCR), hwctrl = rd (w, CC_CX_GDS_HW_CTRL);
      const uint32_t smmuVote = rd (w, CC_HLOS1_VOTE_SMMU), ahb = rd (w, CC_AHB), cxGmu = rd (w, CC_CX_GMU), hubCxInt = rd (w, CC_HUB_CX_INT);
      IOLog ("Y700Gpu: GPU_CC GDSC: CX_GDSCR=%08x CX_CFG_GDSCR=%08x CX_GDS_HW_CTRL=%08x; CBCR: SMMU_VOTE=%08x AHB=%08x CX_GMU=%08x HUB_CX_INT=%08x\n",
             gdscr, cfgGdscr, hwctrl, smmuVote, ahb, cxGmu, hubCxInt);
      st.cx = cxOn (cfgGdscr, gdscr);
      st.ahb = st.cx && clockRuns (ahb);
      st.gmu = st.ahb && clockRuns (cxGmu) && clockRuns (hubCxInt);
      st.smmuClk = st.cx && clockRuns (smmuVote);
      st.cxSeen = cxSeen (cfgGdscr, gdscr);
      IOLog ("Y700Gpu: GPU_CC: CX GDSC %s (CFG_GDSCR POWER_UP_COMPLETE %u, GDSCR PWR_ON %u, HW_CTRL PWR_ON %u), AHB %s, GMU clocks %s, SMMU clock %s\n",
             st.cxSeen, !undecodable (cfgGdscr) && (cfgGdscr & GDSC_CFG_POWER_UP_COMPLETE) ? 1 : 0, !undecodable (gdscr) && (gdscr & GDSC_PWR_ON) ? 1 : 0,
             !undecodable (hwctrl) && (hwctrl & GDSC_PWR_ON) ? 1 : 0, yn (st.ahb), yn (st.gmu), yn (st.smmuClk));
      const uint32_t mode = rd (w, CC_PLL0_MODE), opmode = rd (w, CC_PLL0_OPMODE), l = rd (w, CC_PLL0_L), alpha = rd (w, CC_PLL0_ALPHA);
      const uint32_t user = rd (w, CC_PLL0_USER), userU = rd (w, CC_PLL0_USER_U), cfg = rd (w, CC_PLL0_CFG), cfgU = rd (w, CC_PLL0_CFG_U),
                     cfgU1 = rd (w, CC_PLL0_CFG_U1);
      IOLog ("Y700Gpu: GPU_CC PLL0: MODE=%08x OPMODE=%08x L=%08x ALPHA=%08x USER=%08x USER_U=%08x CFG=%08x CFG_U=%08x CFG_U1=%08x\n", mode, opmode, l,
             alpha, user, userU, cfg, cfgU, cfgU1);
      IOLog ("Y700Gpu: GPU_CC RCG: GMU_CMD=%08x GMU_CFG=%08x HUB_CMD=%08x HUB_CFG=%08x\n", rd (w, CC_GMU_CMD_RCGR), rd (w, CC_GMU_CMD_RCGR + 4),
             rd (w, CC_HUB_CMD_RCGR), rd (w, CC_HUB_CMD_RCGR + 4));
      IOLog ("Y700Gpu: GPU_CC BCR: CX_BCR=%08x GX_BCR=%08x GMU_BCR=%08x XO_BCR=%08x CB_BCR=%08x FAST_HUB_BCR=%08x\n", rd (w, CC_CX_BCR), rd (w, CC_GX_BCR), rd (w, CC_GMU_BCR), rd (w, CC_XO_BCR), rd (w, CC_CB_BCR), rd (w, CC_FAST_HUB_BCR));
      IOLog ("Y700Gpu: GPU_CC CBCR: RSCC_XO_AON=%08x CXO_AON=%08x DEMET=%08x GX_AHB_FF=%08x SLEEP=%08x CXO=%08x CB=%08x RSCC_HUB_AON=%08x HUB_AON=%08x\n",
             rd (w, CC_RSCC_XO_AON), rd (w, CC_CXO_AON), rd (w, CC_DEMET), rd (w, CC_GX_AHB_FF), rd (w, CC_SLEEP), rd (w, CC_CXO), rd (w, CC_CB),
             rd (w, CC_RSCC_HUB_AON), rd (w, CC_HUB_AON));
      st.pll0Seen = undecodable (mode) ? "undecodable" : (mode & PLL_LOCK_DET) ? "locked" : "unlocked";
      IOLog ("Y700Gpu: GPU_CC: PLL0 %s (L %#x)\n", pllState (mode), l);
      if (w.refused) IOLog ("Y700Gpu: GPU_CC: %u reads refused by the allowlist\n", w.refused);
    }
    drop (w);
  }

  // 3. GPU SMMU: CX GDSC on and its vote clock running.
  if (!st.smmuClk) {
    IOLog ("Y700Gpu: SMMU: skipped (CX GDSC %s, SMMU clock %s): reading it now could hang the bus\n", yn (st.cx), yn (st.smmuClk));
  } else {
    IOLog ("Y700Gpu: SMMU %#llx: global registers, stream-match table, banks in use and CB0/CB2\n", place->smmu);
    Win w = mapReadOnly (Block::Smmu, place->smmu, 0, kSmmuBytes);
    if (!w.va) {
      IOLog ("Y700Gpu: SMMU read-only mapping failed\n");
      st.smmu = "unmapped";
    } else {
      const uint32_t scr0 = rd (w, SMMU_SCR0), idr0 = rd (w, SMMU_IDR0), idr1 = rd (w, SMMU_IDR1), idr2 = rd (w, SMMU_IDR2);
      IOLog ("Y700Gpu: SMMU: sCR0=%08x sACR=%08x IDR0=%08x IDR1=%08x IDR2=%08x (SM8750: 4c017e18 40000015 00005511) sGFSR=%08x sGFAR=%08x%08x sGFSYNR0=%08x\n",
             scr0, rd (w, SMMU_SACR), idr0, idr1, idr2, rd (w, SMMU_SGFSR), rd (w, SMMU_SGFAR_HI), rd (w, SMMU_SGFAR), rd (w, SMMU_SGFSYNR0));
      if (undecodable (idr0) || undecodable (idr1)) {
        st.smmu = "undecodable";
        IOLog ("Y700Gpu: SMMU: IDR reads all ones: tables not read\n");
      } else {
        uint32_t groups = idr0 & 0xffu, banks = idr1 & 0xffu;
        if (groups > SMMU_MAX_GROUPS) groups = SMMU_MAX_GROUPS;
        if (banks > SMMU_MAX_BANKS) banks = SMMU_MAX_BANKS;
        const uint32_t pages = smmuGlobalPages (idr1);
        uint64_t used = 0;
        uint32_t valid = 0;
        for (uint32_t i = 0; i < groups; ++i) {
          const uint32_t smr = rd (w, SMMU_SMR0 + 4 * i), s2cr = rd (w, SMMU_S2CR0 + 4 * i);
          if (!(smr & 0x80000000u) && !s2cr) continue;
          ++valid;
          const uint32_t type = (s2cr >> 16) & 3u, bank = s2cr & 0xffu;
          if ((smr & 0x80000000u) && type == 0 && bank < SMMU_MAX_BANKS) used |= 1ull << bank;
          IOLog ("Y700Gpu: SMMU smr%u=%08x (%s sid %#x mask %#x) s2cr=%08x (%s %u)\n", i, smr, (smr & 0x80000000u) ? "valid" : "free", smr & 0x7fffu,
                 (smr >> 16) & 0x7fffu, s2cr, type == 0 ? "translate bank" : type == 1 ? "bypass" : "fault", type == 0 ? bank : 0u);
        }
        IOLog ("Y700Gpu: SMMU: %u of %u stream-match groups set; %u banks, %u global pages; banks in use %#llx; CLIENTPD %u USFCFG %u\n", valid, groups,
               banks, pages, used, scr0 & SCR0_CLIENTPD ? 1 : 0, scr0 & SCR0_USFCFG ? 1 : 0);
        if (!smmuLayoutOk (idr1, SMMU_GLOBAL_PAGES)) {
          IOLog ("Y700Gpu: SMMU: %u global pages of %s, not SM8750's %u of 4K: banks not read\n", pages, (idr1 & SMMU_IDR1_PAGESIZE_64K) ? "64K" : "4K",
                 SMMU_GLOBAL_PAGES);
        } else {
          used |= 1ull << 0 | 1ull << 2;                         // and the two the bring-up plans to take (CB0 GPU, CB2 GMU)
          for (uint32_t n = 0; n < banks; ++n) {
            if (!(used >> n & 1)) continue;
            const uint32_t cb = (pages + n) * SMMU_PAGE;
            if (cb + SMMU_PAGE > kSmmuBytes) break;
            IOLog ("Y700Gpu: SMMU cb%u: CBAR=%08x CBA2R=%08x SCTLR=%08x TCR=%08x TTBR0=%08x%08x MAIR0=%08x ACTLR=%08x FSR=%08x FAR=%08x%08x FSYNR0=%08x\n", n,
                   rd (w, SMMU_CBAR0 + 4 * n), rd (w, SMMU_CBA2R0 + 4 * n), rd (w, cb + CB_SCTLR), rd (w, cb + CB_TCR), rd (w, cb + CB_TTBR0_HI),
                   rd (w, cb + CB_TTBR0), rd (w, cb + CB_MAIR0), rd (w, cb + CB_ACTLR), rd (w, cb + CB_FSR), rd (w, cb + CB_FAR_HI), rd (w, cb + CB_FAR),
                   rd (w, cb + CB_FSYNR0));
          }
        }
        st.smmu = "read";
      }
      if (w.refused) IOLog ("Y700Gpu: SMMU: %u reads refused by the allowlist\n", w.refused);
    }
    drop (w);
  }

  // 4. GMU (CX GDSC, AHB and the GMU clocks), RSCC and CX_MISC (CX GDSC and AHB).
  if (!st.gmu) {
    IOLog ("Y700Gpu: GMU: skipped (CX GDSC %s, AHB %s, GMU clocks %s): reading it now could hang the bus\n", yn (st.cx), yn (st.ahb), yn (st.gmu));
  } else {
    IOLog ("Y700Gpu: GMU %#llx: CM3, HFI, AO block, TCM version words\n", place->gmu);
    Win w = mapReadOnly (Block::Gmu, place->gmu, 0, kGmuBytes);
    if (!w.va) {
      IOLog ("Y700Gpu: GMU read-only mapping failed\n");
      st.gmuSeen = "unmapped";
    } else {
      st.gmuSeen = "read";
      IOLog ("Y700Gpu: GMU: CM3_SYSRESET=%08x CM3_BOOT_CONFIG=%08x CM3_FW_INIT=%08x GFX_PWR_CLK=%08x RPMH_PWR_STATE=%08x G2H_INFO=%08x G2H_MASK=%08x HFI_CTRL=%08x\n",
             rd (w, GMU_CM3_SYSRESET), rd (w, GMU_CM3_BOOT_CONFIG), rd (w, GMU_CM3_FW_INIT), rd (w, GMU_GFX_PWR_CLK), rd (w, GMU_RPMH_PWR_STATE),
             rd (w, GMU_G2H_INFO), rd (w, GMU_G2H_MASK), rd (w, GMU_HFI_CTRL));
      IOLog ("Y700Gpu: GMU: GENERAL_10=%08x GENERAL_11=%08x AO_HOST_INT=%08x RSCC_ACK=%08x CX_BUSY=%08x AHB_FENCE=%08x DTCM_CORE_FW=%08x DTCM_PWR_FW=%08x DTCM_HFI=%08x\n",
             rd (w, GMU_GENERAL_10), rd (w, GMU_GENERAL_11), rd (w, GMU_AO_HOST_INT), rd (w, GMU_RSCC_ACK), rd (w, GMU_CX_BUSY), rd (w, GMU_AHB_FENCE),
             rd (w, GMU_DTCM_CORE_FW), rd (w, GMU_DTCM_PWR_FW), rd (w, GMU_DTCM_HFI));
      if (w.refused) IOLog ("Y700Gpu: GMU: %u reads refused by the allowlist\n", w.refused);
    }
    drop (w);
  }
  if (!st.ahb) {
    IOLog ("Y700Gpu: RSCC, CX_MISC: skipped (CX GDSC or GPU_CC AHB off)\n");
  } else {
    IOLog ("Y700Gpu: RSCC %#llx\n", place->gmu + (kRscc - kGmu));
    Win r = mapReadOnly (Block::Rscc, place->gmu + (kRscc - kGmu), 0, kRsccBytes);
    if (!r.va) IOLog ("Y700Gpu: RSCC read-only mapping failed\n");
    else IOLog ("Y700Gpu: RSCC: STATUS0=%08x SEQ_BUSY=%08x TCS0=%08x TCS1=%08x TCS2=%08x TCS3=%08x\n", rd (r, RSCC_STATUS0), rd (r, RSCC_SEQ_BUSY),
                rd (r, rsccTcs (0)), rd (r, rsccTcs (1)), rd (r, rsccTcs (2)), rd (r, rsccTcs (3)));
    drop (r);
    IOLog ("Y700Gpu: CX_MISC %#llx\n", place->cxmisc);
    Win c = mapReadOnly (Block::CxMisc, place->cxmisc, 0, kCxMiscBytes);
    if (!c.va) IOLog ("Y700Gpu: CX_MISC read-only mapping failed\n");
    else IOLog ("Y700Gpu: CX_MISC: AHB_AON=%08x AHB_GMU=%08x AHB_CP=%08x AHB_VBIF_SMMU=%08x AHB_HOST=%08x\n", rd (c, cxMiscByte (0x27810)),
                rd (c, cxMiscByte (0x27811)), rd (c, cxMiscByte (0x27812)), rd (c, cxMiscByte (0x27813)), rd (c, cxMiscByte (0x27814)));
    drop (c);
  }

  // 5. apps RSC DRV-2 (always on).
  IOLog ("Y700Gpu: DRV-2 %#llx: version, TCS 0..2\n", place->drv2);
  {
    Win w = mapReadOnly (Block::Drv2, place->drv2, 0, kDrv2Bytes);
    if (!w.va) {
      IOLog ("Y700Gpu: DRV-2 read-only mapping failed\n");
      st.drv2 = "unmapped";
    } else {
      const uint32_t id = rd (w, DRV_ID), config = rd (w, DRV_CONFIG), major = id >> 16 & 0xff;
      const uint32_t wait = major == 2 ? 0x10 : 0x20;
      IOLog ("Y700Gpu: DRV-2: id=%08x (v%u) config=%08x (NTCS %u NCMD %u) IRQ_ENABLE=%08x IRQ_STATUS=%08x\n", id, major, config, config >> 12 & 0x3f,
             config >> 27 & 0x1f, rd (w, DRV_IRQ_ENABLE), rd (w, DRV_IRQ_STATUS));
      bool idle = !undecodable (id), garbled = undecodable (id);
      for (uint32_t t = 0; t < 3; ++t) {
        const uint32_t b = DRV_TCS0 + t * DRV_TCS_STRIDE;
        const uint32_t wt = rd (w, b + wait), ctl = rd (w, b + wait + 4), status = rd (w, b + wait + 8), enable = rd (w, b + wait + 12);
        const bool tbad = undecodable (wt) || undecodable (ctl) || undecodable (status) || undecodable (enable);
        const bool tidle = !tbad && !ctl && !enable && !wt && status == 1;
        idle = idle && tidle;
        garbled = garbled || tbad;
        IOLog ("Y700Gpu: DRV-2 TCS%u: WAIT=%08x CONTROL=%08x STATUS=%08x CMD_ENABLE=%08x (%s)\n", t, wt, ctl, status, enable, tbad ? "undecodable" : tidle ? "idle" : "busy");
      }
      st.drv2 = garbled ? "undecodable" : idle ? "idle" : "busy";
      if (w.refused) IOLog ("Y700Gpu: DRV-2: %u reads refused by the allowlist\n", w.refused);
    }
    drop (w);
  }

  // 6. Speed-bin fuse.
  IOLog ("Y700Gpu: QFPROM %#llx: GPU speed bin (+0x138, bits 8:0)\n", place->qfprom);
  {
    Win w = mapReadOnly (Block::Qfprom, place->qfprom, 0, kQfpromBytes);
    if (!w.va) IOLog ("Y700Gpu: QFPROM read-only mapping failed\n");
    else {
      const uint32_t v = rd (w, QFPROM_SPEEDBIN);
      st.binRead = !undecodable (v);
      st.bin = v & SPEEDBIN_MASK;
      IOLog ("Y700Gpu: QFPROM: word=%08x speed bin %u\n", v, st.bin);
    }
    drop (w);
  }

  // 7, 8. The DRAM tables: cmd-db, then SMEM (Y700GpuProbeMem.cpp).
  const Y700GpuMemResult tables = y700gpuProbeMemory (place);
  st.cmddb = tables.cmddb;
  st.soc = tables.soc;
  st.socRead = tables.socRead;

  IOLog ("Y700Gpu: probe done: gcc=%s cx=%s pll0=%s smmu=%s gmu=%s drv2=%s cmddb=%s soc=%u%s bin=%u%s\n", st.gcc, st.cxSeen,
         st.pll0Seen, st.smmu, st.gmuSeen, st.drv2, st.cmddb, st.soc,
         st.socRead ? "" : "(unread)", st.bin, st.binRead ? "" : "(unread)");
}
