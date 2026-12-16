// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task K4): the SM8750 UFS facts the read-only driver uses. Header only, no code that touches hardware.
// Ported from onepluspad-2pro-macos@403128f:drivers/soc/ufs/Erhai.h (itself from UniXNU-erhai c18858b drivers/NativeUfs/GccUfs.h,
// "transcribed as facts from the public Linux gcc-sm8750.c"), and tb322fc-unixnu-macos@8341b1c:package/Tb322fcUfs/GccUfs.h
// (ufsBusClocksOn). Checked against the tablet's live device tree (inputs/y700-live.dtb on the build host, 2026-12-12):
//   ufs@1d84000      reg 0x1d84000 0x3000, interrupts <0 265 4>, iommus <&apps_smmu 0x60 0>, power-domains <&gcc 3>,
//                    reset-gpios <&tlmm 215 ACTIVE_LOW>, dma-coherent
//   phy@1d80000      reg 0x1d80000 0x2000, power-domains <&gcc 2>, clocks ref <rpmh>, ref_aux <&gcc>, qref <&tcsr 1>
//   iommu@15000000   reg 0x15000000 0x100000, qcom,sm8750-smmu-500
//   clock-controller@100000 (gcc) reg 0x100000 0x1f4200; clock-controller@f204008 (tcsr) reg 0xf204008 0x3004
// The device tree gives clock and power-domain indices only, so the GCC register offsets below are reference A's (gcc-sm8750.c) and are not
// checked by the device tree. tools/mkadt.py --ufs repeats the address check at every build.
#ifndef Y700_UFS_HW_H
#define Y700_UFS_HW_H
#include <stdint.h>

// Physical windows.
#define Y700_UFS_HC_BASE        0x01d84000ULL
#define Y700_UFS_HC_SIZE        0x3000ULL
#define Y700_UFS_PHY_BASE       0x01d80000ULL
#define Y700_UFS_GCC_BASE       0x00100000ULL
#define Y700_UFS_TCSR_BASE      0x0f204008ULL      // device tree reg; tcsr_ufs_clkref_en sits 0x1000 above (reference A: page 0xf205, offset 0x008)
#define Y700_UFS_SMMU_BASE      0x15000000ULL
#define Y700_UFS_SMMU_SIZE      0x100000ULL
#define Y700_UFS_SID            0x60U
#define Y700_UFS_SPI            265U

// GCC (offsets from the GCC base), reference A Erhai.h.
#define GCC_UFS_PHY_GDSCR              0x77004U    // power domain of the controller (gcc 3); bit 31 PWR_ON
#define GCC_UFS_MEM_PHY_GDSCR          0x9e000U    // power domain of the PHY (gcc 2)
#define GCC_UFS_PHY_AXI_ENABLE         0x77018U    // core_clk
#define GCC_UFS_PHY_AHB_ENABLE         0x77028U    // iface_clk
#define GCC_UFS_PHY_TX_SYMBOL0_ENABLE  0x7702cU
#define GCC_UFS_PHY_RX_SYMBOL0_ENABLE  0x77030U
#define GCC_UFS_PHY_UNIPRO_CORE_ENABLE 0x7706cU
#define GCC_UFS_PHY_ICE_CORE_ENABLE    0x7707cU
#define GCC_UFS_PHY_PHY_AUX_ENABLE     0x770bcU    // the PHY's ref_aux
#define GCC_UFS_PHY_RX_SYMBOL1_ENABLE  0x770d8U
#define GCC_AGGRE_UFS_PHY_AXI_ENABLE   0x770f0U    // bus_aggr_clk
#define TCSR_UFS_CLKREF_FROM_BASE      0x1000U     // the PHY's qref, from Y700_UFS_TCSR_BASE

// UFSHCI registers (JEDEC UFSHCI, the offsets reference A's RootQueue.h/RootCommands.h use). The UIC error code registers 0x38..0x48 are
// read-clear: the probe never reads them.
enum : unsigned {
  kHcCap = 0x00, kHcVer = 0x08, kHcHcpmid = 0x14, kHcAhit = 0x18, kHcIs = 0x20, kHcIe = 0x24, kHcHcs = 0x30, kHcHce = 0x34,
  kHcUtriacr = 0x4c, kHcUtrlba = 0x50, kHcUtrlbau = 0x54, kHcUtrldbr = 0x58, kHcUtrlrsr = 0x60,
  kHcUtmrlba = 0x70, kHcUtmrlbau = 0x74, kHcUtmrldbr = 0x78, kHcUtmrlrsr = 0x80,
  kHcUiccmd = 0x90, kHcUcmdarg1 = 0x94, kHcUcmdarg2 = 0x98, kHcUcmdarg3 = 0x9c,
  kHcMcqConfig = 0x300,
};
constexpr uint32_t kUfsFatalStatus = 0x71880U;     // IS bits Linux treats as fatal (reference A TransferPoll.h)

// GDSC on, and the controller's bus clocks on. From tb322fc GccUfs.h / reference A NativeUfs.cpp ufsBusClocksOn, made stricter here: they take
// a branch whose enable bit (0) or hardware-control bit (1) is set, and with CLK_OFF (31) only if hardware control is set ("HW-controlled
// branches can report CLK_OFF while idle and wake on access"). This port requires the enable bit in every case, so 0x80000002 (hardware
// control only) and 0 count as off; it accepts what reference A saw on SM8750 hardware (ahb=80000003) and a running enabled branch (1).
static inline bool ufsBusClocksOn (unsigned gdsc, unsigned axi, unsigned ahb, unsigned aggre)
{
  auto on = [](unsigned value) { return (value & 1) && (!(value & 0x80000000U) || (value & 2)); };
  return (gdsc & 0x80000000U) && on (axi) && on (ahb) && on (aggre);
}

// The cache mode of every UFS register mapping, the probe's read-only ones and the read mode's writable controller mapping alike (IOKit
// kIOMapInhibitCache = 0x100: on arm64 XNU VM_WIMG_IO, the pmap's CACHE_ATTRINDX_DISABLE, Device-nGnRnE; docs/status/k4.md).
#define Y700_UFS_MAP_CACHE kIOMapInhibitCache

// What /chosen/y700-ufs carries: eight little-endian u64. tools/mkadt.py --ufs writes it for the tablet only, from the live device tree; the
// emulator's tree never has it, so there the driver touches nothing and says "no UFS hardware, probe skipped". The driver also refuses a
// property whose addresses are not the ones above.
struct Y700UfsPlace {
  uint64_t hc, phy, gcc, tcsr, smmu, sid, spi, flags;   // flags: 0
};

// Ported from onepluspad-2pro-macos@403128f:drivers/soc/ufs/RootQueue.h hostStopQueue: the conditions under which reference A takes the request
// list over from the firmware, as a pure function of register values (nullptr: all hold). Used by the probe for its verdict and again by the
// read mode right before it changes anything.
static inline const char *ufsTakeoverRefusal (uint32_t cap, uint32_t mcqConfig, uint32_t hce, uint32_t hcs, uint32_t utrldbr, uint32_t utmrldbr,
                                              uint32_t is)
{
  if ((cap & 0x40000000U) && (mcqConfig & 1)) return "MCQ active; legacy takeover refused";
  if (!(hce & 1) || (hcs & 0x0f) != 0x0f) return "controller not ready for takeover";
  if (utrldbr || utmrldbr) return "firmware request outstanding";
  if (is & kUfsFatalStatus) return "firmware controller error";
  if (!(cap & 0x01000000U)) return "no 64-bit addressing (kernel memory is above 4 GiB)";
  return nullptr;
}
#endif
