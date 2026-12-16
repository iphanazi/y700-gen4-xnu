// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task P1): the addresses, bits and allowlists of the read-only power and USB-C probe (docs/power-plan.md section 5).
// Portable: no IOKit, no assembly; tests/power_test.cpp builds it on the build machine.
// Sources. Addresses: y700-live.dtb (power-plan.md section 4.2; spmi@c400000, pmic@7 = qcom,pmih0108). Ported constants:
//   onepluspad-2pro-macos@479ada0:drivers/soc/power/Sm8750Power/SpmiObserver.h and drivers/common/include/Sm8750Spmi.h   the SPMI arbiter v7
//   onepluspad-2pro-macos@479ada0:drivers/soc/power/Sm8750Power/QcomSmem.c, QcomSmp2p.c                                  SMEM, SMP2P layouts
// Register facts only (no code taken): UniXNU_elden@52fa4bf:drivers/EldenPmicGlink/AdspProbe.cpp:210-241 (the survey on this tablet),
//   UniXNU_elden@52fa4bf:docs/archive/pre-cleanup-20261111/INPUT-PATH-20261110.md (0x270b bit 4, 0x2952, 0x2a52),
//   UniXNU-native@db63836a:docs/drivers/charging-policy.md section 20.1 (the PMIH010x blocks), docs/drivers/usb-host.md:146 (Type-C bits).
#ifndef Y700_POWER_PROBE_HW_H
#define Y700_POWER_PROBE_HW_H
#include <stdint.h>

namespace y700power {

enum class Block : uint8_t { Tlmm, Aoss, Rsc, CmdDb, Smem, SpmiCore, SpmiCnfg };

constexpr uint64_t kTlmm = 0x0f100000ULL;       // /soc@0/pinctrl@f100000
constexpr uint64_t kAoss = 0x0c300000ULL;       // /soc@0/power-management@c300000, 0x400 bytes: the AOSS QMP mailbox
constexpr uint64_t kRsc = 0x16520000ULL;        // /soc@0/rsc@16500000 drv-2
constexpr uint64_t kCmdDb = 0x81c60000ULL;      // /reserved-memory/aop-cmd-db@81c60000
constexpr uint64_t kSmem = 0x81d00000ULL;       // /reserved-memory/smem@81d00000
constexpr uint32_t kCmdDbBytes = 0x20000, kSmemBytes = 0x200000, kSmemToc = 0x1ff000;
constexpr uint64_t kSpmiCore = 0x0c400000ULL, kSpmiCnfg = 0x0c42d000ULL, kSpmiObsv = 0x0c440000ULL;   // /soc@0/spmi@c400000: core, cnfg, obsrvr
constexpr uint32_t kSpmiMap = 0x2000, kSpmiMaxApids = 1024, kObsvStride = 0x20;

// TLMM: gpio29 = the eUSB2 port mux (0 long edge, 1 short edge), gpio61 = the Type-C orientation input (docs/usb-host-plan.md section 2)
constexpr uint32_t kGpio29Ctl = 0x1d000, kGpio29Io = 0x1d004, kGpio61Ctl = 0x3d000, kGpio61Io = 0x3d004;
// AOSS QMP: the magic and the four link/channel state words the survey combines
constexpr uint32_t kQmpMagic = 0x00, kQmpMagicValue = 0x4d41494c, kQmpUcoreLink = 0x0c, kQmpMcoreLink = 0x14, kQmpUcoreCh = 0x24, kQmpMcoreCh = 0x2c;

// SMEM hosts and the ADSP's items (y700-live.dtb smp2p-adsp: 443 in, 429 out; GLINK's 478..480 and the crash reason 423: AdspProbe.cpp:10-14)
constexpr uint16_t kHostApps = 0, kHostAdsp = 2, kHostGlobal = 0xfffe;
constexpr uint16_t kItemCrash = 423, kItemSmp2pOut = 429, kItemSmp2pIn = 443, kItemGlinkDesc = 478, kItemGlinkTx = 479, kItemGlinkRx = 480;
// Bits of the ADSP's inbound SMP2P entry "slave-kernel" (remoteproc@6800000 interrupts-extended: fatal, ready, handover, stop-ack, 7 shutdown-ack)
constexpr uint32_t kStFatal = 1u << 0, kStReady = 1u << 1, kStHandover = 1u << 2, kStStopAck = 1u << 3;

// What elden's survey read on this tablet (BASIC-LIVE-20261108.md:36)
constexpr uint32_t kEldenAoss = 0x1700, kEldenRsc = 0x30800;

// The only offsets the loads may use, per block. SMEM and cmd-db are read as data, inside the windows the probe mapped after checking the table
// (Y700PowerProbeRead.cpp); SMEM's first page (the legacy header) is never read (it aborts on other SM8750 tablets: Sm8750SocInfo.h).
inline bool powerAllowed (Block block, uint32_t off)
{
  if (off & 3u) return false;
  switch (block) {
    case Block::Tlmm: return off == kGpio29Ctl || off == kGpio29Io || off == kGpio61Ctl || off == kGpio61Io;
    case Block::Aoss: return off == kQmpMagic || off == kQmpUcoreLink || off == kQmpMcoreLink || off == kQmpUcoreCh || off == kQmpMcoreCh;
    case Block::Rsc: return off == 0;
    case Block::CmdDb: return off < kCmdDbBytes;
    case Block::Smem: return off >= 0x1000 && off < kSmemBytes;
    case Block::SpmiCore: return off == 0 || off == 4 || (off >= kSpmiMap && off < kSpmiMap + 4 * kSpmiMaxApids);
    case Block::SpmiCnfg: return off < 4 * kSpmiMaxApids;
  }
  return false;
}

// ------------------------------------------------------------------------------------------------------------- the charger PMIC, SID 7
constexpr uint32_t kSid = 7;
constexpr uint16_t kRevid = 0x0100, kChgr = 0x2600, kDcdc = 0x2700, kUsbin = 0x2900, kDcin = 0x2a00, kTypec = 0x2b00;
constexpr uint8_t kRegType = 0x04, kRegStatus = 0x06, kRegRt = 0x10, kRegMode = 0x44, kRegLimit = 0x52;
// The only registers asked of the PMIC, by (peripheral, first register, bytes); every one is a status, identity or configuration read.
inline bool spmiAllowed (uint16_t periph, uint8_t reg, unsigned bytes)
{
  if (periph == kRevid) return reg == kRegType && bytes == 2;
  if (periph != kChgr && periph != kDcdc && periph != kUsbin && periph != kDcin && periph != kTypec) return false;
  if (reg == kRegType) return bytes == 2;
  if (reg == kRegStatus) return bytes == 8;
  if (reg == kRegRt) return bytes == 1;
  if (reg == kRegMode) return bytes == 1 && periph == kTypec;
  if (reg == kRegLimit) return bytes == 1 && (periph == kUsbin || periph == kDcin);
  return false;
}
// An observer command: the opcode is the constant 1 (extended register read long); there is no way to spell another one.
constexpr uint32_t spmiReadCommand (uint8_t reg, unsigned bytes) { return 1u << 27 | uint32_t (reg) << 4 | (bytes - 1); }
constexpr uint32_t kObsvCmd = 0x00, kObsvStatus = 0x08, kObsvData0 = 0x18, kObsvData1 = 0x1c;
constexpr uint32_t kSpmiDone = 1u << 0, kSpmiDenied = 1u << 2, kSpmiErrors = 0xe;

}  // namespace y700power
#endif
