// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task U3, stage H1): the addresses, bits and allowlist of the read-only USB host probe (docs/usb-host-plan.md section 5, H1).
// Portable: no IOKit, no assembly; tests/survey_test.cpp builds it on the build machine.
// Ported (constants only):
//   yzddmr6/onepluspad-2pro-macos@e96b233:drivers/soc/usb/PianoDwc3/PianoUsbHw.h      GCC, TCSR, QSCRATCH offsets and bits
//   yzddmr6/onepluspad-2pro-macos@e96b233:drivers/soc/usb/host/PianoUsbHost/UsbHostHw.h  DWC3 globals, xHCI capability words, QMP layout
// Each base, offset and bit was checked against drivers/Y700Usb/Y700UsbHw.h (task K3; read on this tablet: GCC, TCSR, QSCRATCH, TLMM,
// SMMU) and y700-live.dtb (usb@a600000, phy@88e8000, the TLMM, iommu@15000000), as docs/usb-host-plan.md section 2 lists.
#ifndef Y700_USB_HOST_HW_H
#define Y700_USB_HOST_HW_H
#include <stdint.h>

namespace y700usbhost {

// ------------------------------------------------------------------------------------------------------------- blocks
enum class Block : uint8_t { Gcc, Tcsr, Dwc3, Qscratch, Qmp, Tlmm, Smmu };

constexpr uint64_t kGcc = 0x00100000ULL;        // /soc@0/clock-controller@100000
constexpr uint64_t kTcsr = 0x0f204000ULL;       // /soc@0/clock-controller@f204008 (reg 0x0f204008 + 0x3004); offsets below from 0x0f204000
constexpr uint64_t kDwc3 = 0x0a600000ULL;       // /soc@0/usb@a600000: the xHCI is the first 32 KiB, the DWC3 globals from +0xc100
constexpr uint64_t kQscratch = 0x0a6f8800ULL;   // the Qualcomm glue (dwc3-qcom QSCRATCH), 0x100 bytes
constexpr uint64_t kQmp = 0x088e8000ULL;        // /soc@0/phy@88e8000, qcom,sm8750-qmp-usb3-dp-phy, 16 KiB
constexpr uint64_t kTlmm = 0x0f100000ULL;       // /soc@0/pinctrl@f100000
constexpr uint64_t kSmmu = 0x15000000ULL;       // /soc@0/iommu@15000000, the apps SMMU, 1 MiB
constexpr uint32_t kSmmuBytes = 0x100000U;
constexpr uint16_t kUsbStream = 0x40U;          // usb@a600000 iommus = <&apps_smmu 0x40 0x0>

// ------------------------------------------------------------------------------------------------------------- GCC
constexpr uint32_t kGccUsb30Gdsc = 0x39004, kGccUsb30Master = 0x39018, kGccUsb30Sleep = 0x39028, kGccUsb30MockUtmi = 0x3902c,
                   kGccUsb3PhyAux = 0x39064, kGccUsb3PhyComAux = 0x39068, kGccUsb3PhyPipe = 0x3906c, kGccCfgNocUsb3Axi = 0x3908c,
                   kGccAggreUsb3Axi = 0x39090, kGccUsb3PhyGdsc = 0x50018;
constexpr uint32_t kGdscPwrOn = 1u << 31, kGdscSwCollapse = 1u << 0, kCbcrClkOff = 1u << 31;
// TCSR clock references (offsets from kTcsr): USB2 (the M31 PHY) and USB3 (the QMP PHY).
constexpr uint32_t kTcsrUsb2ClkRef = 0x2008, kTcsrUsb3ClkRef = 0x3008;

// ------------------------------------------------------------------------------------------------------------- DWC3
constexpr uint32_t kGsbusCfg0 = 0xc100, kGctl = 0xc110, kGsts = 0xc118, kGuctl1 = 0xc11c, kGsnpsid = 0xc120, kGuctl = 0xc12c,
                   kGversion = 0xc1a0, kGusb2PhyCfg = 0xc200, kGusb3PipeCtl = 0xc2c0, kDctl = 0xc704, kDsts = 0xc70c;
constexpr uint32_t kGctlPrtcapShift = 12, kGctlPrtcapMask = 3u << 12;   // 1 host, 2 device, 3 OTG
enum : uint32_t { kPrtcapNone = 0, kPrtcapHost = 1, kPrtcapDevice = 2, kPrtcapOtg = 3 };
constexpr uint32_t kGusb2PhySusphy = 1u << 6, kGusb2PhyEnblslpm = 1u << 8, kGusb3PipeSusphy = 1u << 17;
constexpr uint32_t kGctlCoreSoftReset = 1u << 11, kGctlDsblClkGtng = 1u << 0;
constexpr uint32_t kDctlRunStop = 1u << 31, kDstsDevCtrlHlt = 1u << 22;
constexpr uint32_t kDwc31Version190a = 0x3139302a, kDwc31Version200a = 0x3230302a;
// QSCRATCH
constexpr uint32_t kQsGeneralCfg = 0x08, kQsHsPhyCtrl = 0x10, kQsSsPhyCtrl = 0x30;
constexpr uint32_t kQsPipeUtmiClkSel = 1u << 0, kQsPipe3PhystatusSw = 1u << 3;
constexpr uint32_t kQsUtmiOtgVbusValid = 1u << 20, kQsSwSessvldSel = 1u << 28, kQsLane0PwrPresent = 1u << 24;

// ------------------------------------------------------------------------------------------------------------- xHCI capability words
// Only the eight capability words (constants of the core, readable in any role). The operational, runtime, doorbell, port and extended
// capability registers are not in the allowlist: H1 does not read them (reference A reads them only in host or OTG mode).
constexpr uint32_t kXhciBytes = 0x8000;
constexpr uint32_t kCapLength = 0x00, kHcsParams1 = 0x04, kHcsParams2 = 0x08, kHcsParams3 = 0x0c, kHccParams1 = 0x10, kDbOff = 0x14,
                   kRtsOff = 0x18, kHccParams2 = 0x1c;

// ------------------------------------------------------------------------------------------------------------- QMP USB3/DP combo PHY (v8)
constexpr uint32_t kDpComPhyMode = 0x00, kDpComSwReset = 0x04, kDpComPowerDown = 0x08, kDpComSwi = 0x0c, kDpComTypec = 0x10,
                   kDpComTypecPwrdn = 0x14, kDpComResetOvrd = 0x1c;
constexpr uint32_t kTypecPortSelectVal = 1u << 0, kTypecPortSelectMux = 1u << 1;
constexpr uint32_t kPcs = 0x1e00, kPcsSwReset = 0x00, kPcsStatus1 = 0x14, kPcsPowerDown = 0x40, kPcsStart = 0x44;
constexpr uint32_t kPcsPhyStatus = 1u << 6;     // PCS_STATUS1 bit 6: the PHY is not (yet) ready
constexpr uint32_t kDpPhy = 0x3c00, kDpPhyPdCtl = 0x18, kDpPhyMode = 0x1c;

// ------------------------------------------------------------------------------------------------------------- TLMM
// gpio29: the eUSB2 port mux (0 long-edge port, 1 short-edge port); gpio61: the Type-C orientation input.
constexpr uint32_t kGpio29Ctl = 0x1d000, kGpio29Io = 0x1d004, kGpio61Ctl = 0x3d000, kGpio61Io = 0x3d004;

// ------------------------------------------------------------------------------------------------------------- SMMU (SMMUv2 / MMU-500)
constexpr uint32_t kSmmuIdr0 = 0x20, kSmmuIdr1 = 0x24, kSmmuIdr2 = 0x28, kSmmuSmr = 0x800, kSmmuS2cr = 0xc00;
constexpr uint32_t kSmmuGr1Cbar = 0x1000, kSmmuGr1Cba2r = 0x1800;   // in the second global page (GR1)
constexpr uint32_t kCbSctlr = 0x00, kCbTtbr0Lo = 0x20, kCbTtbr0Hi = 0x24, kCbTtbr1Lo = 0x28, kCbTtbr1Hi = 0x2c;
constexpr unsigned kSmmuMaxGroups = 128, kSmmuMaxBanks = 128;

// ------------------------------------------------------------------------------------------------------------- the allowlist
// The only offsets the probe may load, per block (offsets from the block's base above). Anything else is refused by the accessor before
// a load is issued. All are 32-bit aligned.
constexpr bool aligned4 (uint32_t off) { return (off & 3u) == 0; }
inline bool usbAllowed (Block block, uint32_t off)
{
  if (!aligned4 (off)) return false;
  switch (block) {
    case Block::Gcc:
      return off == kGccUsb30Gdsc || off == kGccUsb30Master || off == kGccUsb30Sleep || off == kGccUsb30MockUtmi || off == kGccUsb3PhyAux ||
             off == kGccUsb3PhyComAux || off == kGccUsb3PhyPipe || off == kGccCfgNocUsb3Axi || off == kGccAggreUsb3Axi || off == kGccUsb3PhyGdsc;
    case Block::Tcsr: return off == kTcsrUsb2ClkRef || off == kTcsrUsb3ClkRef;
    case Block::Dwc3:
      return off <= kHccParams2 || off == kGsbusCfg0 || off == kGctl || off == kGsts || off == kGuctl1 || off == kGsnpsid || off == kGuctl ||
             off == kGversion || off == kGusb2PhyCfg || off == kGusb3PipeCtl || off == kDctl || off == kDsts;
    case Block::Qscratch: return off == kQsGeneralCfg || off == kQsHsPhyCtrl || off == kQsSsPhyCtrl;
    case Block::Qmp:
      return off <= kDpComResetOvrd || off == kPcs + kPcsSwReset || off == kPcs + kPcsStatus1 || off == kPcs + kPcsPowerDown ||
             off == kPcs + kPcsStart || off == kDpPhy + kDpPhyPdCtl || off == kDpPhy + kDpPhyMode;
    case Block::Tlmm: return off == kGpio29Ctl || off == kGpio29Io || off == kGpio61Ctl || off == kGpio61Io;
    case Block::Smmu: {
      if (off >= kSmmuBytes) return false;
      if (off == kSmmuIdr0 || off == kSmmuIdr1 || off == kSmmuIdr2) return true;
      if ((off >= kSmmuSmr && off < kSmmuSmr + 4 * kSmmuMaxGroups) || (off >= kSmmuS2cr && off < kSmmuS2cr + 4 * kSmmuMaxGroups)) return true;
      if ((off >= kSmmuGr1Cbar && off < kSmmuGr1Cbar + 4 * kSmmuMaxBanks) || (off >= kSmmuGr1Cba2r && off < kSmmuGr1Cba2r + 4 * kSmmuMaxBanks))
        return true;
      // A context bank page: never one of the two global pages; inside it only SCTLR and the two TTBRs.
      const uint32_t in = off & 0xfffu;
      return off >= 0x2000 && (in == kCbSctlr || in == kCbTtbr0Lo || in == kCbTtbr0Hi || in == kCbTtbr1Lo || in == kCbTtbr1Hi);
    }
  }
  return false;
}

}  // namespace y700usbhost
#endif
