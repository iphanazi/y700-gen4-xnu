// SPDX-License-Identifier: BSD-2-Clause-Patent
// Lenovo Legion Y700 Gen 4 (TB322FC / elden, SM8750P) USB hardware constants.
// Every base address, stream ID, GPIO number, and SPMI PPID has been cross-checked against:
//   - y700-live.dtb (decompiled live device tree from the target Y700 Gen 4)
//   - UNIXNU_elden_TAY@fdd0265:soc/sm8750/include/EldenUsbResources.h, EldenPonResources.h,
//     board.toml
//   - onepluspad-2pro-macos@403128f:drivers/soc/usb/PianoDwc3/PianoUsbHw.h
#pragma once
#include <stdint.h>

namespace y700usb {

// DWC3 core + QSCRATCH (/soc@0/usb@a600000: reg 0x0a600000 + 0xfc100, iommus <&apps_smmu 0x40 0x0>, SPI 133)
constexpr uint64_t kDwc3 = 0x0a600000ULL, kDwc3Bytes = 0x10000U;
constexpr uint64_t kQscratch = 0x0a6f8800ULL, kQscratchBytes = 0x100U;
constexpr uint32_t kQsGeneralCfg = 0x08U, kQsHsPhyCtrl = 0x10U, kQsSsPhyCtrl = 0x30U;
constexpr uint32_t kQsPipeUtmiClkSel = 1u << 0, kQsPipe3PhystatusSw = 1u << 3, kQsPipeUtmiClkDis = 1u << 8;
constexpr uint32_t kQsUtmiOtgVbusValid = 1u << 20, kQsSwSessvldSel = 1u << 28;
constexpr uint32_t kQsLane0PwrPresent = 1u << 24;
constexpr uint32_t kDwc3Spi = 133U;

// Apps SMMU (/soc@0/iommu@15000000: reg 0x15000000 + 0x100000)
constexpr uint64_t kSmmu = 0x15000000ULL, kSmmuBytes = 0x100000U;
constexpr uint16_t kUsbStream = 0x40U;

// GCC (/soc@0/clock-controller@100000: reg 0x00100000 + 0x1f4200, qcom,sm8750-gcc)
constexpr uint64_t kGcc = 0x00100000ULL;
constexpr uint32_t kGccGpll0Mode = 0x00000U, kGccQusb2PhyBcr = 0x12000U, kGccGpllVote = 0x52020U;
constexpr uint32_t kGccUsb30Bcr = 0x39000U, kGccUsb30Gdsc = 0x39004U, kGccUsb30Master = 0x39018U,
                   kGccUsb30Sleep = 0x39028U, kGccUsb30MockUtmi = 0x3902cU,
                   kGccUsb30MasterRcg = 0x39030U, kGccUsb30MockUtmiRcg = 0x39048U,
                   kGccCfgNocUsb3Axi = 0x3908cU, kGccAggreUsb3Axi = 0x39090U;
constexpr uint32_t kGdscPwrOn = 1u << 31, kGdscSwCollapse = 1u << 0, kGdscRetainFf = 1u << 11;
constexpr uint32_t kCbcrClkOff = 1u << 31, kCbcrClkEnable = 1u << 0;
constexpr uint32_t kPllLockDet = 1u << 31, kGpll0Vote = 1u << 0;
constexpr uint32_t kRcgUpdate = 1u << 0, kRcgRootEn = 1u << 1, kRcgCfgMask = 0x371fu;
constexpr uint32_t kRcgMasterCfg = 0x105U;    // GPLL0 / 3 = 200 MHz (assigned-clock-rates 0xbebc200)
constexpr uint32_t kRcgMockUtmiCfg = 0x001U;  // TCXO / 1 = 19.2 MHz (assigned-clock-rates 0x124f800)

// TCSR clock controller (/soc@0/clock-controller@f204008: reg 0x0f204008 + 0x3004; M31 PHY clocks = <&tcsr 2>)
constexpr uint64_t kTcsrUsb2ClkRef = 0x0f204008ULL + 0x2000ULL;

// M31 eUSB2 PHY (/soc@0/phy@88e3000: reg 0x088e3000 + 0x29c, qcom,sm8750-m31-eusb2-phy)
constexpr uint64_t kM31 = 0x088e3000ULL, kM31Bytes = 0x1000U;
constexpr uint32_t kM31UtmiCtrl0 = 0x3cU, kM31Por = 0x50U, kM31Common0 = 0x54U, kM31HsCtrl2 = 0x64U, kM31Override = 0x94U;
struct RegWrite { uint32_t offset, value; };
constexpr uint32_t kDelay = 0xffffffffu;
// Ported from onepluspad-2pro-macos@403128f:drivers/soc/usb/PianoDwc3/PianoUsbHw.h (SM8750 M31 eUSB2 PHY init).
constexpr RegWrite kM31Init[] = {
  {0x94, 2}, {0x50, 2}, {kDelay, 10},
  {0x154, 1}, {0xb8, 1}, {0x54, 0x69}, {0x16c, 0}, {0x17c, 7}, {0x168, 0}, {0x15c, 0},
  {0x64, 0xf}, {0x64, 0xf}, {0x3c, 1}, {0x54, 0x6b}, {0x54, 0x6b}, {0x50, 0}, {0x64, 7}, {0x94, 0},
  {kDelay, 20},
};

// TLMM (/soc@0/pinctrl@f100000: reg 0x0f100000 + 0x102000; eusb-mux-default-state = gpio29, output-high)
// GPIO 29 controls the dual USB-C port eUSB2 mux:
//   output low  (0): C1 long-edge port (Linux applies PTN3222 tuning 0x06=0x40, 0x07=0x22, 0x08=0x65, 0x0a=0x03)
//   output high (1): C2 short-edge port (DT default eusb-mux-default-state)
constexpr uint64_t kTlmmBase = 0x0f100000ULL;
constexpr uint32_t kPortMuxGpio = 29U;
constexpr uint64_t kTlmmGpio29 = kTlmmBase + uint64_t(kPortMuxGpio) * 0x1000ULL;
constexpr uint32_t kTlmmCfgOe = 1u << 9, kTlmmCfgFuncMask = 0xfu << 2, kTlmmIoOut = 1u << 1, kTlmmIoIn = 1u << 0;

// NXP PTN3222 eUSB2 repeater (/soc@0/geniqup@ac0000/i2c@a94000/redriver@4f: reg 0x4f)
// Active-low reset: /soc@0/spmi@c400000/pmic@8/gpio@8800 pin 6 -> peripheral 0x8d00 -> PPID 0x88d.
constexpr uint64_t kPtnGeniI2c = 0x00a94000ULL;
constexpr uint8_t  kPtnI2cAddr = 0x4fU;
constexpr uint16_t kPtnResetPpid = 0x88dU;  // PM8550VE (SID 8), GPIO 6 (0x8800 + 5*0x100 = 0x8d00)
constexpr uint8_t  kPmicGpioType = 0x10U, kPmicGpioSubtype = 0x13U;

// SPMI PMIC Arbiter v7 (/soc@0/spmi@c400000: core, chnls, obsrvr, intr, cnfg; qcom,ee = 0)
constexpr uint64_t kSpmiCore = 0x0c400000ULL, kSpmiCoreBytes = 0x3000U;
constexpr uint64_t kSpmiCnfg = 0x0c42d000ULL, kSpmiCnfgBytes = 0x4000U;
constexpr uint64_t kSpmiObs  = 0x0c440000ULL, kSpmiObsBytes  = 0x80000U;
constexpr uint64_t kSpmiChnl = 0x0c500000ULL, kSpmiChnlStride = 0x1000U;

}  // namespace y700usb
