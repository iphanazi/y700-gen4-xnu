// SPDX-License-Identifier: BSD-2-Clause-Patent
// Lenovo Legion Y700 Gen 4 (TB322FC / elden, SM8750P) Novatek NT36536 touch constants
// and portable NT36536 SPI touch-report decoder.
//
// Hardware constants cross-checked against:
//   - inputs/y700-live.dtb (live device tree dumped from Y700 Gen 4)
//   - tb322fc-unixnu-macos@8341b1c:package/Tb322fcTouch/Tb322fcTouch.cpp
//   - onepluspad-2pro-macos@403128f:drivers/board/erhai/touch/{ErhaiBoard.h,Nt36536.cpp}
//   - UNIXNU_elden_TAY@fdd0265:drivers/EldenNovatekTouch/EldenNovatekTouch.{c,h},
//     soc/sm8750/include/Sm8750Qup1Resources.h
#pragma once
#include <stdint.h>
#include <stddef.h>

namespace y700touch {

// GCC (/soc@0/clock-controller@100000: reg 0x00100000 + 0x1f4200, qcom,sm8750-gcc)
constexpr uint64_t kGccBasePa = 0x00100000ULL;
constexpr uint64_t kGccBytes  = 0x60000ULL;
constexpr uint32_t kGccVoteOff  = 0x52008U;                       // GCC_APCS_CLOCK_BRANCH_ENA_VOTE_1
constexpr uint32_t kGccVoteBits = (0xfu << 18) | (1u << 26);      // QUP1 wrapper (bits 18..21) + SE4 (bit 26)
constexpr uint32_t kBranchCbcrs[5] = {
    0x23140U,  // gcc_qupv3_wrap1_m_ahb_clk
    0x23144U,  // gcc_qupv3_wrap1_s_ahb_clk
    0x23148U,  // gcc_qupv3_wrap1_core_clk
    0x2315cU,  // gcc_qupv3_wrap1_core_2x_clk
    0x183ccU,  // gcc_qupv3_wrap1_s4_clk (DT clocks = <&gcc 0x60>)
};
constexpr uint32_t kSe4RcgOff = 0x183dcU;                         // gcc_qupv3_wrap1_s4_clk_src

// QUP1 wrapper + GENI SE4 (/soc@0/geniqup@ac0000 + /soc@0/geniqup@ac0000/spi@a90000)
constexpr uint64_t kQup1BasePa = 0x00ac0000ULL;
constexpr uint64_t kQup1Bytes  = 0x2000ULL;
constexpr uint64_t kSe4BasePa  = 0x00a90000ULL;
constexpr uint64_t kSe4Bytes   = 0x4000ULL;
constexpr uint32_t kSpi4GicSpi = 357U;                            // DT interrupts = <0 0x165 4>
constexpr uint32_t kSpiMaxHz   = 10000000U;                       // DT spi-max-frequency = 0x989680 (10 MHz)
constexpr uint32_t kSpiDefaultHz = 8000000U;                      // Conservative 8 MHz default

// TLMM (/soc@0/pinctrl@f100000: reg 0x0f100000 + 0x102000)
constexpr uint64_t kTlmmBasePa = 0x0f100000ULL;
constexpr uint64_t kTlmmStride = 0x1000ULL;
constexpr uint32_t kPinMiso    = 48U;                             // qup-spi4-data-clk-state (func 1, 6 mA)
constexpr uint32_t kPinMosi    = 49U;                             // qup-spi4-data-clk-state (func 1, 6 mA)
constexpr uint32_t kPinClk     = 50U;                             // qup-spi4-data-clk-state (func 1, 6 mA)
constexpr uint32_t kPinCs      = 51U;                             // qup-spi4-cs-state (func 1, 6 mA)
constexpr uint32_t kPinIrq     = 162U;                            // touch-irq-default-state (DT irq-gpios 0xa2, active-low, pull-up)
constexpr uint32_t kPinPanelRst = 98U;                            // panel@0 reset-gpios 0x62 (READ-ONLY ONLY! Shared TDDI panel reset)

// NT36536 touch sensor (/soc@0/geniqup@ac0000/spi@a90000/touchscreen@0)
constexpr int32_t  kRawMaxX = 19040;                              // DT touchscreen-size-x = 0x4a60
constexpr int32_t  kRawMaxY = 30400;                              // DT touchscreen-size-y = 0x76c0
constexpr int32_t  kPanelW  = 1904;                               // Active display width (pixels)
constexpr int32_t  kPanelH  = 3040;                               // Active display height (pixels)

// NT36536 register map (READ-ONLY + SRAM-ONLY host-download addresses; ZERO flash write commands/paths)
constexpr uint32_t kNvtEventBuf       = 0x130900U;
constexpr uint8_t  kNvtHostCmdOff     = 0x50U;                    // 0x130950: host cmd (ONLY 0xae CRC/boot trigger)
constexpr uint8_t  kNvtResetStateOff  = 0x60U;                    // 0x130960: 0xa0..0xaf means FW running
constexpr uint8_t  kNvtFwInfoOff      = 0x78U;                    // 0x130978: 38 bytes FW version + PID
constexpr uint32_t kNvtChipVerTrim    = 0x1fb104U;                // 6-byte silicon trim ID: 15 0e ?? 23 65 03
constexpr uint32_t kNvtEnbCasc        = 0x1fb12cU;                // Cascade strap register (read-only)
constexpr uint32_t kNvtSwRstN8        = 0x1fb43eU;                // Bootloader reset (ONLY 0x69)
constexpr uint32_t kNvtBootRdy        = 0x1fb50dU;                // Boot ready trigger after SRAM upload (ONLY 0x01)
constexpr uint32_t kNvtTxAutoCopyEn   = 0x1fc825U;                // Cascade SRAM auto-copy (ONLY 0x56; polls to 0x00)
constexpr uint32_t kNvtIlmDes         = 0x1fcc30U;                // Hardware ILM SRAM destination (LE24)
constexpr uint32_t kNvtIlmLen         = 0x1fcc34U;                // Hardware ILM SRAM length - 1 (LE24)
constexpr uint32_t kNvtGIlmCrc        = 0x1fcc38U;                // Hardware ILM SRAM golden CRC (LE32)
constexpr uint32_t kNvtDlmDes         = 0x1fcc40U;                // Hardware DLM SRAM destination (LE24)
constexpr uint32_t kNvtDlmLen         = 0x1fcc44U;                // Hardware DLM SRAM length - 1 (LE24)
constexpr uint32_t kNvtGDlmCrc        = 0x1fcc48U;                // Hardware DLM SRAM golden CRC (LE32)
constexpr uint32_t kNvtEngRst         = 0x7fff80U;                // Engineering reset to idle (ONLY 0x5a)
constexpr uint8_t  kNvtResetInitMin   = 0xa0U;
constexpr uint8_t  kNvtResetInitMax   = 0xafU;
constexpr uint16_t kNvtExpectedPid    = 0x6097U;

// Strict NT36536 SRAM-only address bounds (excludes all peripheral/register ranges):
//   ILM SRAM: [0x000000, 0x030000)  (actual elden CSOT FW ILM is 0x000000..0x01fc2c)
//   DLM SRAM: [0x100000, 0x130000)  (actual elden CSOT FW DLM + headers are 0x100000..0x115ac0)
constexpr uint32_t kNvtIlmSramBase    = 0x000000U;
constexpr uint32_t kNvtIlmSramEnd     = 0x030000U;
constexpr uint32_t kNvtDlmSramBase    = 0x100000U;
constexpr uint32_t kNvtDlmSramEnd     = 0x130000U;
constexpr uint32_t kNvtFwExpectedBytes = 253952U;
constexpr unsigned kNvtFwChunkLen     = 1024U;
constexpr unsigned kNvtMaxPartitions  = 32U;

constexpr unsigned kNvtReportBytes    = 108U;
constexpr unsigned kNvtChecksumBytes  = 65U;
constexpr unsigned kNvtMaxSlots       = 10U;
constexpr unsigned kNvtRecordBytes    = 6U;
constexpr uint8_t  kNvtStateEnter     = 1U;
constexpr uint8_t  kNvtStateMove      = 2U;

// HID identity for Y700TouchHID (matched by Y700Touch.json IOHIDEventDriver personality)
constexpr uint32_t kHidVendorId  = 0x1af4U;                       // 6900
constexpr uint32_t kHidProductId = 0x5954U;                       // 22868 ("YT")

// Expected SM8750 architectural counter frequency (19.2 MHz; QEMU virt is 62.5 MHz)
constexpr uint64_t kSm8750TimerHz = 19200000ULL;

struct TouchPoint {
  uint8_t  slot;     // 0..9
  uint8_t  state;    // 1 = enter, 2 = move
  uint16_t rawX;     // 0..19040
  uint16_t rawY;     // 0..30400
  int32_t  panelX;   // 0..1903
  int32_t  panelY;   // 0..3039
  uint8_t  width;
};

struct DecodedFrame {
  bool       checksumOk;
  bool       recoveryReq;  // six 0x77 bytes (FW requesting recovery)
  unsigned   count;
  uint16_t   activeMask;
  TouchPoint points[kNvtMaxSlots];
};

// Pure checksum verification over the 65-byte NT36536 report prefix (report[0..64]).
// Matches UNIXNU_elden_TAY EldenNovatekTouch.c (sum of report[0..64] mod 256 == 0)
// and tb322fc-unixnu-macos Tb322fcTouch.cpp.
inline bool nt36536ChecksumOk(const uint8_t *report, size_t len)
{
  if (!report || len < kNvtChecksumBytes) return false;
  uint8_t sum = 0;
  for (unsigned i = 0; i < kNvtChecksumBytes; ++i) sum = uint8_t(sum + report[i]);
  return sum == 0;
}

inline bool nt36536IsRecoveryFrame(const uint8_t *report, size_t len)
{
  if (!report || len < 6) return false;
  for (unsigned i = 0; i < 6; ++i) {
    if (report[i] != 0x77U) return false;
  }
  return true;
}

inline bool nt36536TrimIdMatches(const uint8_t id[6])
{
  // Byte 2 is unmasked in the NT36536 silicon trim table (Ref A Nt36536.cpp:787).
  return id[0] == 0x15U && id[1] == 0x0eU && id[3] == 0x23U && id[4] == 0x65U && id[5] == 0x03U;
}

inline int32_t nt36536ScaleAxis(uint32_t raw, int32_t rawMax, int32_t panelMax)
{
  if (rawMax <= 0 || panelMax <= 1) return 0;
  if (raw > uint32_t(rawMax)) raw = uint32_t(rawMax);
  return int32_t((uint64_t(raw) * uint64_t(panelMax - 1)) / uint64_t(rawMax));
}

// Decode a 108-byte NT36536 event buffer payload (report[0] is first byte of slot 0,
// i.e., after stripping the SPI address + dummy bytes).
inline DecodedFrame nt36536DecodeFrame(const uint8_t *report, size_t len)
{
  DecodedFrame out{};
  if (!report || len < kNvtChecksumBytes) return out;
  out.recoveryReq = nt36536IsRecoveryFrame(report, len);
  if (out.recoveryReq) return out;
  out.checksumOk = nt36536ChecksumOk(report, len);
  if (!out.checksumOk) return out;

  for (unsigned i = 0; i < kNvtMaxSlots; ++i) {
    const uint8_t *rec = report + i * kNvtRecordBytes;
    const uint8_t id    = uint8_t(rec[0] >> 3);
    const uint8_t state = uint8_t(rec[0] & 0x7u);
    if (id == 0 || id > kNvtMaxSlots) continue;
    if (state != kNvtStateEnter && state != kNvtStateMove) continue;

    const uint32_t rx = (uint32_t(rec[1]) << 8) | rec[2];
    const uint32_t ry = (uint32_t(rec[3]) << 8) | rec[4];
    if (rx > uint32_t(kRawMaxX) || ry > uint32_t(kRawMaxY)) continue;

    const uint8_t slot = uint8_t(id - 1u);
    if (out.activeMask & (1u << slot)) continue;  // deduplicate malformed repeat slot
    out.activeMask |= uint16_t(1u << slot);

    TouchPoint &pt = out.points[out.count++];
    pt.slot   = slot;
    pt.state  = state;
    pt.rawX   = uint16_t(rx);
    pt.rawY   = uint16_t(ry);
    pt.panelX = nt36536ScaleAxis(rx, kRawMaxX, kPanelW);
    pt.panelY = nt36536ScaleAxis(ry, kRawMaxY, kPanelH);
    pt.width  = rec[5] ? rec[5] : 1u;
  }
  return out;
}

// Per Linux drivers/clk/qcom/clk-branch.c, SM8750 QUP1/SE4 branch clocks have no
// HW-gating exception: a branch clock is ON strictly iff bit 31 (CLK_OFF) is 0.
inline bool cbcrIsOn(uint32_t cbcr)
{
  return (cbcr & (1u << 31)) == 0;
}

inline bool cbcrIsConclusivelyOff(uint32_t cbcr)
{
  // CLK_OFF (bit 31) == 1 AND CLK_ENABLE (bit 0) == 0.
  return (cbcr & ((1u << 31) | 1u)) == (1u << 31);
}

enum class QupClockState : uint8_t {
  AllOff    = 0,  // All 5 QUP1/SE4 branch clocks conclusively off (safe: SE4 cannot drive bus)
  AllOn     = 1,  // All 5 branch clocks on (safe to read SE_GENI_STATUS directly)
  Ambiguous = 2,  // Partial/transitioning clock state (fail closed)
};

inline QupClockState classifyQup1Se4Clocks(const uint32_t cbcr[5])
{
  bool allOn = true;
  bool allOff = true;
  for (unsigned i = 0; i < 5; ++i) {
    if (!cbcrIsOn(cbcr[i])) allOn = false;
    if (!cbcrIsConclusivelyOff(cbcr[i])) allOff = false;
  }
  if (allOn) return QupClockState::AllOn;
  if (allOff) return QupClockState::AllOff;
  return QupClockState::Ambiguous;
}

// Fail-closed decision for forced GPIO SPI takeover (y700-touch-bus=2).
inline bool forcedGpioTakeoverAllowed(bool gccMapped, const uint32_t cbcr[5],
                                      bool se4Mapped, uint32_t se4Status, uint32_t activeMask)
{
  if (!gccMapped) return false;
  const QupClockState st = classifyQup1Se4Clocks(cbcr);
  if (st == QupClockState::AllOff) return true;
  if (st != QupClockState::AllOn) return false;
  if (!se4Mapped) return false;
  return (se4Status & activeMask) == 0u;
}

inline uint32_t tlmmCtl(int pull, uint32_t func, uint32_t driveMa, bool output)
{
  const uint32_t pullBits = pull < 0 ? 1u : (pull > 0 ? 3u : 0u);
  const uint32_t drive = (driveMa >= 2u && driveMa <= 16u) ? ((driveMa / 2u) - 1u) : 0u;
  return pullBits | ((func & 0xfu) << 2) | ((drive & 7u) << 6) | (output ? (1u << 9) : 0u);
}

// Step 0 for GENI path: isolate and hold CS (GPIO 51, idx 3) as GPIO output HIGH BEFORE touching
// GENI registers or running internal loopback (and before every retry pass). Even if GPIO 51
// currently reads physically HIGH under QUP mux (func=1), switching to GPIO output HIGH guarantees
// GENI init/DEMUX/loopback cannot glitch CS low onto the touchscreen. Performs ZERO TLMM writes
// only when GPIO 51 is ALREADY configured as GPIO output pull-up HIGH and reads physically HIGH.
template <typename RdCtl, typename RdIo, typename WrCtl, typename WrIo>
inline bool ensureCsHighBeforeGeniOps(RdCtl rdCtl, RdIo rdIo, WrCtl wrCtl, WrIo wrIo,
                                      uint8_t *modifiedMask)
{
  const uint32_t csInUp  = tlmmCtl(1, 0, 6, false);
  const uint32_t csOutHi = tlmmCtl(1, 0, 6, true);
  if (((rdCtl(3u) & 0x3ffu) == csOutHi) && ((rdIo(3u) & 1u) != 0u)) {
    return true;
  }
  if (modifiedMask) *modifiedMask |= uint8_t(1u << 3);
  wrCtl(3u, csInUp);
  wrIo(3u, 2u);
  wrCtl(3u, csOutHi);
  return ((rdCtl(3u) & 0x3ffu) == csOutHi) && ((rdIo(3u) & 1u) != 0u);
}

// Configure QUP1 SE4 SPI pins (0=MISO, 1=MOSI, 2=CLK, 3=CS, 4=IRQ) with strict CS-first safety:
//   1. Drive CS (GPIO 51, idx 3) HIGH as GPIO output pull-up and verify BOTH ctl readback AND
//      physical pin HIGH BEFORE touching MISO, MOSI, CLK, or IRQ.
//   2. Mux MISO(0), MOSI(1), CLK(2) to qup1_se4 (func=1, 6 mA, pull=0) and IRQ(4) to input pull-up,
//      verifying ctl readback (and CS still HIGH) at EVERY step and aborting immediately on mismatch.
//   3. Confirm GENI is STILL idle (`isGeniIdle()`) AND CS is physically HIGH BEFORE handing CS
//      (GPIO 51) over to QUP LAST, then verify BOTH ctl readback AND physical CS HIGH after handoff.
// Records modified pins individually in `*modifiedMask` so any early failure leaves untouched pins
// with ZERO TLMM writes.
template <typename RdCtl, typename RdIo, typename WrCtl, typename WrIo, typename IdleFn>
inline bool muxPinsToQupSpi4Ops(RdCtl rdCtl, RdIo rdIo, WrCtl wrCtl, WrIo wrIo,
                                IdleFn isGeniIdle, uint8_t *modifiedMask, bool *outGeniBusy = nullptr)
{
  if (outGeniBusy) *outGeniBusy = false;
  auto mark = [&](unsigned idx) {
    if (modifiedMask) *modifiedMask |= uint8_t(1u << idx);
  };
  const uint32_t csInUp  = tlmmCtl(1, 0, 6, false);
  const uint32_t csOutHi = tlmmCtl(1, 0, 6, true);
  const uint32_t wantSpi = tlmmCtl(0, 1, 6, false);
  const uint32_t wantIrq = tlmmCtl(1, 0, 2, false);

  // Step 1: Establish CS HIGH and verify control + electrical HIGH BEFORE touching data/clock pins.
  mark(3u);
  wrCtl(3u, csInUp);
  wrIo(3u, 2u);
  wrCtl(3u, csOutHi);
  if (((rdCtl(3u) & 0x3ffu) != csOutHi) || ((rdIo(3u) & 1u) == 0u)) {
    return false;
  }

  // Step 2: Mux MISO(0), MOSI(1), CLK(2) to QUP one at a time, stopping immediately on any mismatch.
  for (unsigned i = 0; i < 3u; ++i) {
    mark(i);
    wrCtl(i, wantSpi);
    if (((rdCtl(i) & 0x3ffu) != wantSpi) || ((rdIo(3u) & 1u) == 0u)) {
      return false;
    }
  }
  mark(4u);
  wrCtl(4u, wantIrq);
  if (((rdCtl(4u) & 0x3ffu) != wantIrq) || ((rdIo(3u) & 1u) == 0u)) {
    return false;
  }

  // Step 3: Re-verify GENI is idle and CS is still HIGH right before handing CS (GPIO 51) over to QUP LAST.
  if (!isGeniIdle()) {
    if (outGeniBusy) *outGeniBusy = true;
    return false;
  }
  if ((rdIo(3u) & 1u) == 0u) {
    return false;
  }
  wrCtl(3u, wantSpi);
  return ((rdCtl(3u) & 0x3ffu) == wantSpi) && ((rdIo(3u) & 1u) != 0u);
}

// Configure GPIO bit-bang SPI pins (0=MISO, 1=MOSI, 2=CLK, 3=CS, 4=IRQ) with CS-first safety:
// establishes CS (GPIO 51) HIGH and verifies BOTH ctl readback AND physical pin HIGH BEFORE
// modifying MISO, MOSI, CLK, or IRQ, recording modified pins individually in `*modifiedMask`.
template <typename RdCtl, typename RdIo, typename WrCtl, typename WrIo>
inline bool muxPinsToGpioSpiOps(RdCtl rdCtl, RdIo rdIo, WrCtl wrCtl, WrIo wrIo, uint8_t *modifiedMask)
{
  auto mark = [&](unsigned idx) {
    if (modifiedMask) *modifiedMask |= uint8_t(1u << idx);
  };
  const uint32_t csInUp   = tlmmCtl(1, 0, 6, false);
  const uint32_t csOutHi  = tlmmCtl(1, 0, 6, true);
  const uint32_t dataInDn = tlmmCtl(-1, 0, 6, false);
  const uint32_t dataOut  = tlmmCtl(-1, 0, 6, true);
  const uint32_t irqInUp  = tlmmCtl(1, 0, 2, false);

  // Step 1: establish CS HIGH and verify control + electrical HIGH BEFORE touching any other pin.
  mark(3u);
  wrCtl(3u, csInUp);
  wrIo(3u, 2u);
  wrCtl(3u, csOutHi);
  if (((rdCtl(3u) & 0x3ffu) != csOutHi) || ((rdIo(3u) & 1u) == 0u)) {
    return false;
  }

  // Step 2: configure MISO, MOSI, CLK, IRQ while CS is confirmed HIGH.
  mark(0u);
  mark(1u);
  mark(2u);
  mark(4u);
  wrCtl(0u, dataInDn);  // MISO input
  wrCtl(1u, dataInDn);  // MOSI input before preloading low
  wrCtl(2u, dataInDn);  // CLK input before preloading low
  wrIo(1u, 0u);
  wrIo(2u, 0u);
  wrCtl(1u, dataOut);   // MOSI output low
  wrCtl(2u, dataOut);   // CLK output low
  wrCtl(4u, irqInUp);   // IRQ input pull-up

  // Step 3: final full readback + CS-high verification.
  return ((rdCtl(0u) & 0x3ffu) == dataInDn) &&
         ((rdCtl(1u) & 0x3ffu) == dataOut) &&
         ((rdCtl(2u) & 0x3ffu) == dataOut) &&
         ((rdCtl(3u) & 0x3ffu) == csOutHi) &&
         ((rdCtl(4u) & 0x3ffu) == irqInUp) &&
         ((rdIo(3u) & 1u) != 0u);
}

// Park ONLY the individual TLMM pins whose bit is set in `modifiedMask` into an electrically
// safe, non-driving GPIO input state (NEVER handing pins back to QUP/GENI and NEVER restoring
// an arbitrary saved OE=1/out=0 state that could assert CS low or leave MOSI/CLK driving):
//   1. CS (idx 3, GPIO 51) FIRST: preload latch HIGH, switch to GPIO func=0, OE=0, pull-up (Hi-Z HIGH),
//      and verify BOTH ctl readback AND physical pin HIGH (actively pre-driving HIGH once if needed).
//   2. MOSI (idx 1, GPIO 49), CLK (idx 2, GPIO 50), MISO (idx 0, GPIO 48): GPIO func=0, OE=0, pull-down, out=0.
//   3. IRQ (idx 4, GPIO 162): GPIO func=0, OE=0, pull-up, out=0.
// Returns true iff CS was not modified OR CS read back as safe Hi-Z pull-up AND physically HIGH.
// Guarantees ZERO writes to unmodified pins (e.g. MISO/MOSI/CLK/IRQ on CS-first failure or active-GENI refusal).
template <typename RdCtl, typename RdIo, typename WrCtl, typename WrIo>
inline bool parkModifiedPinsOps(uint8_t modifiedMask, RdCtl rdCtl, RdIo rdIo, WrCtl wrCtl, WrIo wrIo)
{
  const uint32_t csSafeHiZ   = tlmmCtl(1, 0, 6, false);   // GPIO input, pull-up (CS stays HIGH / Hi-Z)
  const uint32_t csOutHi     = tlmmCtl(1, 0, 6, true);    // Temporary active HIGH assist if pull-up slow
  const uint32_t dataSafeIn  = tlmmCtl(-1, 0, 6, false);  // GPIO input, pull-down (never outputs)
  const uint32_t irqSafeInUp = tlmmCtl(1, 0, 2, false);   // GPIO input, pull-up

  bool csHighOk = true;
  // Step 1: Deassert / park CS (GPIO 51) HIGH (Hi-Z pull-up) and VERIFY ctl + physical HIGH BEFORE
  // touching MOSI/CLK/MISO.
  if (modifiedMask & uint8_t(1u << 3)) {
    wrIo(3u, 2u);
    wrCtl(3u, csSafeHiZ);
    if (((rdCtl(3u) & 0x3ffu) != csSafeHiZ) || ((rdIo(3u) & 1u) == 0u)) {
      // Briefly drive CS HIGH actively, then release back to Hi-Z pull-up and re-verify.
      wrIo(3u, 2u);
      wrCtl(3u, csOutHi);
      wrCtl(3u, csSafeHiZ);
      csHighOk = ((rdCtl(3u) & 0x3ffu) == csSafeHiZ) && ((rdIo(3u) & 1u) != 0u);
    }
  }
  // Step 2: Park MOSI, CLK, MISO as non-driving GPIO inputs (func=0, OE=0, pull-down).
  static constexpr unsigned kDataOrder[3] = {1u, 2u, 0u};
  for (unsigned k = 0; k < 3u; ++k) {
    const unsigned idx = kDataOrder[k];
    if ((modifiedMask & uint8_t(1u << idx)) == 0u) continue;
    wrCtl(idx, dataSafeIn);
    wrIo(idx, 0u);
  }
  // Step 3: Park IRQ as GPIO input pull-up (func=0, OE=0).
  if (modifiedMask & uint8_t(1u << 4)) {
    wrCtl(4u, irqSafeInUp);
    wrIo(4u, 0u);
  }
  return csHighOk;
}

// Backward-compatible overload for callers/tests without readback hooks.
template <typename WrCtl, typename WrIo>
inline void parkModifiedPinsOps(uint8_t modifiedMask, WrCtl wrCtl, WrIo wrIo)
{
  (void)parkModifiedPinsOps(
      modifiedMask,
      [](unsigned) -> uint32_t { return tlmmCtl(1, 0, 6, false); },
      [](unsigned) -> uint32_t { return 1u; },
      wrCtl, wrIo);
}

// ----------------------------------------------------------------------------- TLMM GPIO162 edge-latch IRQ helpers
// Ported from:
//   - UNIXNU_elden_TAY@fdd0265:drivers/EldenNovatekTouch/EldenNovatekSpi4.c
//   - yzddmr6/onepluspad-2pro-macos@403128f:drivers/common/tlmm/Sm8750TlmmIrq.h
// Configures ONLY GPIO162 TLMM INTR_CFG (+0x08) with RAW_STATUS_EN + FALLING + POLARITY
// while keeping INTR_EN=0 and WAKE_EN=0 (zero GIC/PDC routing, zero PMIC/SMMU access).
// Hardware latches every falling edge into INTR_STATUS (+0x0c) bit 0 even when GPIO162
// rests physically low between frames or pulses briefly while the CPU is sleeping.
constexpr uint32_t kIrqIntrCfgOff       = 0x8U;
constexpr uint32_t kIrqIntrStatusOff    = 0xcU;
constexpr uint32_t kIrqIntrEnable       = 1u << 0;
constexpr uint32_t kIrqIntrPolarity     = 1u << 1;
constexpr uint32_t kIrqIntrDetectMask   = 3u << 2;
constexpr uint32_t kIrqIntrFalling      = 2u << 2;
constexpr uint32_t kIrqIntrRawStatusEn  = 1u << 4;
constexpr uint32_t kIrqIntrWakeEn       = 1u << 7;
constexpr uint32_t kIrqIntrExternalMask = kIrqIntrEnable | kIrqIntrWakeEn;
constexpr uint32_t kIrqIntrEventMask    = kIrqIntrPolarity | kIrqIntrDetectMask | kIrqIntrRawStatusEn;
constexpr uint32_t kIrqIntrEventCfg     = kIrqIntrPolarity | kIrqIntrFalling | kIrqIntrRawStatusEn;

inline bool hasExternalTouchIrqOwner(uint32_t intrCfg)
{
  return (intrCfg & kIrqIntrExternalMask) != 0u;
}

enum class IrqArmStatus : uint8_t {
  Armed            = 0,  // Falling-edge raw-status latch active (INTR_EN=0, WAKE_EN=0)
  Unavailable      = 1,  // Register did not accept event-config bits (no external owner)
  ExternalConflict = 2,  // External GIC/PDC routing (INTR_EN or WAKE_EN) active: fail closed!
};

template <typename RdCfg, typename WrCfg, typename WrStatus>
inline IrqArmStatus armTouchIrqEdgeLatchOps(RdCfg rdCfg, WrCfg wrCfg, WrStatus wrStatus,
                                            uint32_t *savedEventCfg)
{
  const uint32_t cur = rdCfg();
  if ((cur & kIrqIntrExternalMask) != 0u) {
    return IrqArmStatus::ExternalConflict;  // External GIC/PDC IRQ already enabled; ZERO writes.
  }
  const uint32_t saved = cur & kIrqIntrEventMask;
  if (savedEventCfg) *savedEventCfg = saved;
  const uint32_t next = (cur & ~kIrqIntrEventMask) | kIrqIntrEventCfg;
  wrCfg(next);
  const uint32_t rb = rdCfg();
  if ((rb & kIrqIntrExternalMask) != 0u) {
    // External code enabled GIC/PDC routing concurrently: DO NOT overwrite INTR_CFG; fail closed!
    return IrqArmStatus::ExternalConflict;
  }
  if ((rb & kIrqIntrEventMask) != kIrqIntrEventCfg) {
    wrCfg((rb & ~kIrqIntrEventMask) | saved);
    return IrqArmStatus::Unavailable;
  }
  // Enabling RAW_STATUS_EN can latch a spurious edge; clear INTR_STATUS cleanly.
  wrStatus(0u);
  return IrqArmStatus::Armed;
}

// Returns 1 if a hardware falling edge was latched (and cleared before SPI read),
// 0 if no edge is pending, or -1 if external code altered INTR_CFG.
template <typename RdCfg, typename RdStatus, typename WrStatus>
inline int takeTouchIrqEdgeOps(RdCfg rdCfg, RdStatus rdStatus, WrStatus wrStatus)
{
  const uint32_t cfg = rdCfg();
  if ((cfg & (kIrqIntrEventMask | kIrqIntrExternalMask)) != kIrqIntrEventCfg) {
    return -1;
  }
  if ((rdStatus() & 1u) == 0u) {
    return 0;
  }
  wrStatus(0u);
  return 1;
}

template <typename RdCfg, typename WrCfg, typename WrStatus>
inline bool disarmTouchIrqEdgeLatchOps(RdCfg rdCfg, WrCfg wrCfg, WrStatus wrStatus, uint32_t savedEventCfg)
{
  const uint32_t cur = rdCfg();
  // Fail closed with ZERO writes if external code either enabled GIC/PDC routing OR
  // changed the event-detection bits away from our armed kIrqIntrEventCfg configuration.
  if ((cur & (kIrqIntrEventMask | kIrqIntrExternalMask)) != kIrqIntrEventCfg) {
    return false;
  }
  const uint32_t next = (cur & ~kIrqIntrEventMask) | (savedEventCfg & kIrqIntrEventMask);
  wrCfg(next);
  wrStatus(0u);
  return (rdCfg() & kIrqIntrEventMask) == (savedEventCfg & kIrqIntrEventMask);
}

// Exclude GPIO162 (bit 4) from TLMM pin parking whenever an external IRQ ownership conflict
// was observed so cleanup never overwrites another owner's GPIO162 pin configuration.
inline uint8_t filterParkPinMask(uint8_t modifiedMask, bool irqOwnershipConflict)
{
  return irqOwnershipConflict ? uint8_t(modifiedMask & ~uint8_t(1u << 4)) : modifiedMask;
}

struct BusCleanupPlan {
  bool    quiesceGeni;
  uint8_t parkPinMask;
  bool    releaseVote;
};

// Compute cleanup actions across all exit paths:
// - Never touch GENI registers unless this driver actually took ownership AND never observed active/wedged GENI.
// - Only park individually modified pins (never touch unmodified pins, never hand pins back to QUP).
// - Only release the dedicated SE4 clock vote when GENI was positively confirmed idle and never observed active.
inline BusCleanupPlan planBusCleanup(bool geniOwned, bool geniWedged, bool geniActiveObserved,
                                     bool geniConfirmedIdle, uint8_t pinsModifiedMask, bool addedVote)
{
  const bool safeGeni = !geniActiveObserved && !geniWedged;
  return {
      geniOwned && safeGeni,
      pinsModifiedMask,
      addedVote && safeGeni && geniConfirmedIdle,
  };
}

// Once GENI activity/wedge has been observed, NEVER fall back to GPIO even if status later reads idle.
inline bool canFallbackToGpio(bool allowGpio, bool geniActiveObserved,
                              bool geniWedged, bool geniOwned, bool quiesceOk)
{
  return allowGpio && !geniActiveObserved && !geniWedged && geniOwned && quiesceOk;
}

enum class FifoFastPathDecision : uint8_t {
  ProceedGeni = 0,  // Not eligible for fast-path; continue normal GENI init path
  TakeGpio    = 1,  // Narrow pre-ownership exception: bus=0, fifo_dis=1, SPI proto==1, idle on BOTH reads
  AbortActive = 2,  // Active GENI observed on either read (or previously) -> latch active & fail closed
};

// Narrow pre-ownership exception for SM8750 GPI/GSI-only SE4 (fifo_dis=1):
// - If GENI was already observed active OR either preStatus or recheckStatus shows active -> AbortActive
//   (caller MUST latch gGeniActiveObserved=true and gSpi.wedged=1 and abort with ZERO GPIO/GENI writes).
// - Returns TakeGpio ONLY when auto mode permits GPIO (allowGpio), fifoDisabled==true, fwProto==1 (SPI),
//   and BOTH preStatus and recheckStatus are positively idle.
// - Otherwise returns ProceedGeni (e.g. bus==1, fifo_dis==0, or non-SPI protocol).
inline FifoFastPathDecision evaluateFifoDisabledFastPath(
    bool allowGpio, bool fifoDisabled, uint32_t fwProto,
    bool geniActiveObserved, uint32_t preStatus, uint32_t recheckStatus,
    uint32_t activeMask)
{
  if (geniActiveObserved || ((preStatus | recheckStatus) & activeMask) != 0u) {
    return FifoFastPathDecision::AbortActive;
  }
  if (allowGpio && fifoDisabled && fwProto == 1u) {
    return FifoFastPathDecision::TakeGpio;
  }
  return FifoFastPathDecision::ProceedGeni;
}

// ----------------------------------------------------------------------------- NT36536 SRAM-only FW upload
// Ported from:
//   - 5aaee9/tb322fc-unixnu-macos@8341b1c:package/Tb322fcTouch/Tb322fcTouch.cpp
//   - yzddmr6/onepluspad-2pro-macos@403128f:drivers/board/erhai/touch/Nt36536.cpp
//
// Strict SRAM-only policy: ONLY ILM/DLM SRAM ranges and the exact 13 host-download control
// registers below are writable. Every other NT36536 address is unconditionally rejected.

inline bool nt36536SramRangeAllowed(uint32_t addr, size_t len)
{
  if (len == 0u || len > 0x30000u) return false;
  const uint64_t end = uint64_t(addr) + uint64_t(len);
  const bool inIlm = (addr >= kNvtIlmSramBase) && (end <= uint64_t(kNvtIlmSramEnd));
  const bool inDlm = (addr >= kNvtDlmSramBase) && (end <= uint64_t(kNvtDlmSramEnd));
  return inIlm || inDlm;
}

inline bool nt36536WriteAddrAllowed(uint32_t addr, size_t len, const uint8_t *data = nullptr)
{
  if (len == 0u) return false;
  if (nt36536SramRangeAllowed(addr, len)) return true;

  switch (addr) {
    case kNvtEngRst:
      return len == 1u && (!data || data[0] == 0x5au);
    case kNvtSwRstN8:
      return len == 1u && (!data || data[0] == 0x69u);
    case kNvtChipVerTrim:
      if (len != 6u) return false;
      if (data) {
        for (unsigned i = 0; i < 6u; ++i) {
          if (data[i] != 0u) return false;
        }
      }
      return true;
    case kNvtIlmDes:
    case kNvtIlmLen:
    case kNvtDlmDes:
    case kNvtDlmLen:
      return len == 3u;
    case kNvtGIlmCrc:
    case kNvtGDlmCrc:
      return len == 4u;
    case kNvtTxAutoCopyEn:
      return len == 1u && (!data || data[0] == 0x56u);
    case kNvtBootRdy:
      return len == 1u && (!data || data[0] == 0x01u);
    case kNvtEventBuf + kNvtResetStateOff:
      if (len != 6u) return false;
      if (data) {
        for (unsigned i = 0; i < 6u; ++i) {
          if (data[i] != 0u) return false;
        }
      }
      return true;
    case kNvtEventBuf + kNvtHostCmdOff:
      return len == 2u && (!data || (data[0] == 0xaeu && data[1] == 0x00u));
    default:
      return false;
  }
}

struct NvtPartition {
  uint32_t binAddr;
  uint32_t sramAddr;
  uint32_t size;  // hardware register encoding: byteLen - 1
  uint32_t crc;
};

struct NvtFwInfo {
  uint8_t  ver;
  uint8_t  verComp;
  uint8_t  sub;
  uint8_t  proto;
  uint16_t pid;
  bool     wide;
  bool     sumOk;
  bool     pidOk;
  bool     ok;
};

inline NvtFwInfo nt36536ParseFwInfo(const uint8_t info[38])
{
  NvtFwInfo out{};
  if (!info) return out;
  out.ver     = info[0];
  out.verComp = info[1];
  out.proto   = info[12];
  out.sub     = info[13];
  out.pid     = uint16_t(info[34] | (uint16_t(info[35]) << 8));
  out.wide    = (out.proto == 0xf1u);
  out.sumOk   = uint8_t(out.ver + out.verComp) == 0xffu;
  out.pidOk   = (out.pid == kNvtExpectedPid);
  // Y700 elden CSOT firmware strictly uses 16-bit coordinate protocol 0xf1 (matches nt36536DecodeFrame).
  out.ok      = out.sumOk && out.pidOk && out.wide;
  return out;
}

inline uint32_t nvtGetLe32(const uint8_t *p)
{
  return uint32_t(p[0]) | (uint32_t(p[1]) << 8) |
         (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

inline bool nvtAddPartition(uint32_t fwSize, NvtPartition *parts, unsigned *numParts,
                            uint32_t binAddr, uint32_t sramAddr, uint32_t size, uint32_t crc)
{
  if (!size) return true;
  if (!parts || !numParts || *numParts >= kNvtMaxPartitions) return false;
  const uint64_t byteLen = uint64_t(size) + 1ULL;
  if (binAddr >= fwSize || byteLen > uint64_t(fwSize) - uint64_t(binAddr)) return false;
  if (!nt36536SramRangeAllowed(sramAddr, size_t(byteLen))) return false;
  NvtPartition &p = parts[(*numParts)++];
  p.binAddr  = binAddr;
  p.sramAddr = sramAddr;
  p.size     = size;
  p.crc      = crc;
  return true;
}

inline bool nvtParseFirmware(const uint8_t *data, uint32_t fwSize,
                             NvtPartition *parts, unsigned *numParts, bool *cascade)
{
  if (!data || !parts || !numParts || !cascade) return false;
  if (fwSize < 4096u) return false;
  if (data[fwSize - 3u] != 'N' || data[fwSize - 2u] != 'V' || data[fwSize - 1u] != 'T') {
    return false;
  }
  if (uint8_t(data[fwSize - 4096u] + data[fwSize - 4095u]) != 0xffu) {
    return false;
  }
  const uint32_t headerEnd = nvtGetLe32(data);
  if (headerEnd < 0x30u || headerEnd > fwSize || (headerEnd % 16u) != 0u) {
    return false;
  }
  if (data[0x28] & (1u << 4)) return false;
  *cascade = (data[0x20] & (1u << 1)) != 0u;
  if (*cascade && (data[0x29] & 1u)) return false;
  *numParts = 0u;

  uint32_t limit = headerEnd;
  for (uint32_t pos = 0x30u; pos <= headerEnd - 0x10u; pos += 0x10u) {
    if (nvtGetLe32(data + pos + 4u) && !nvtGetLe32(data + pos + 8u)) {
      limit = pos + 0x10u;
      break;
    }
  }
  if (limit < 0x30u || limit > headerEnd) return false;
  if (*cascade && limit > headerEnd / 2u) return false;

  // Partitions 0 (ILM) and 1 (DLM) are mandatory.
  for (unsigned i = 0; i < 2u; ++i) {
    const uint32_t pos      = i * 12u;
    const uint32_t binAddr  = nvtGetLe32(data + pos);
    const uint32_t sramAddr = nvtGetLe32(data + pos + 4u);
    const uint32_t size     = nvtGetLe32(data + pos + 8u);
    const uint32_t crc      = nvtGetLe32(data + 0x18u + i * 4u);
    if (!size || !nvtAddPartition(fwSize, parts, numParts, binAddr, sramAddr, size, crc)) {
      return false;
    }
  }

  for (uint32_t pos = 0x30u; pos <= limit - 0x10u; pos += 0x10u) {
    const uint32_t sramAddr = nvtGetLe32(data + pos);
    const uint32_t size     = nvtGetLe32(data + pos + 4u);
    const uint32_t binAddr  = nvtGetLe32(data + pos + 8u);
    const uint32_t crc      = nvtGetLe32(data + pos + 12u);
    if (!nvtAddPartition(fwSize, parts, numParts, binAddr, sramAddr, size, crc)) {
      return false;
    }
  }

  if (*cascade) {
    const uint32_t pos = 2u * limit - 0x10u;
    if (pos + 0x10u > headerEnd) return false;
    const uint32_t sramAddr = nvtGetLe32(data + pos);
    const uint32_t size     = nvtGetLe32(data + pos + 4u);
    const uint32_t binAddr  = nvtGetLe32(data + pos + 8u);
    const uint32_t crc      = nvtGetLe32(data + pos + 12u);
    if (!size || binAddr != limit ||
        !nvtAddPartition(fwSize, parts, numParts, binAddr, sramAddr, size, crc)) {
      return false;
    }
  }
  return *numParts >= 2u;
}

struct NvtUploadResult {
  bool        ok = false;
  const char *stage = "init";
  int         lastRc = 0;
  bool        cascade = false;
  uint8_t     cascStrap = 0;
  unsigned    numParts = 0;
  uint32_t    totalBytes = 0;
  uint8_t     trim[6] = {};
  uint8_t     autoCopyVal = 0xffu;
  uint8_t     resetState[5] = {};
  NvtFwInfo   fwInfo{};
};

// Complete NT36536 SRAM-only firmware upload & boot verification state machine.
// Callbacks:
//   writeFn(uint32_t addr, const uint8_t *data, size_t len, bool selectPage) -> int (0 ok)
//   readFn(uint32_t addr, uint8_t *out, size_t len, bool selectPage) -> int (0 ok)
//   sleepMsFn(unsigned ms)
//   cancelledFn() -> bool
template <typename WriteFn, typename ReadFn, typename SleepFn, typename CancelFn>
inline NvtUploadResult nt36536UploadSramOps(const uint8_t *fwData, uint32_t fwLen,
                                            WriteFn writeFn, ReadFn readFn,
                                            SleepFn sleepMsFn, CancelFn cancelledFn)
{
  NvtUploadResult res{};
  NvtPartition parts[kNvtMaxPartitions] = {};
  if (!nvtParseFirmware(fwData, fwLen, parts, &res.numParts, &res.cascade)) {
    res.stage = "parse";
    res.lastRc = -1;
    return res;
  }

  auto wrChecked = [&](uint32_t addr, const uint8_t *data, size_t len, bool selPage = true) -> int {
    if (!nt36536WriteAddrAllowed(addr, len, data)) return -22;
    return writeFn(addr, data, len, selPage);
  };
  auto wrU8 = [&](uint32_t addr, uint8_t val) -> int {
    return wrChecked(addr, &val, 1u, true);
  };
  auto wrLe24 = [&](uint32_t addr, uint32_t val) -> int {
    const uint8_t b[3] = {uint8_t(val & 0xffu), uint8_t((val >> 8) & 0xffu), uint8_t((val >> 16) & 0xffu)};
    return wrChecked(addr, b, 3u, true);
  };
  auto wrLe32 = [&](uint32_t addr, uint32_t val) -> int {
    const uint8_t b[4] = {
        uint8_t(val & 0xffu), uint8_t((val >> 8) & 0xffu),
        uint8_t((val >> 16) & 0xffu), uint8_t((val >> 24) & 0xffu),
    };
    return wrChecked(addr, b, 4u, true);
  };
  auto fail = [&](const char *stage, int rc) -> NvtUploadResult {
    res.ok = false;
    res.stage = stage;
    res.lastRc = rc;
    return res;
  };

  if (cancelledFn()) return fail("cancelled", -4);

  // 1. Engineering reset -> bootloader reset.
  int rc = wrU8(kNvtEngRst, 0x5au);
  if (rc) return fail("eng_rst", rc);
  sleepMsFn(12u);
  if (cancelledFn()) return fail("cancelled", -4);

  rc = wrU8(kNvtSwRstN8, 0x69u);
  if (rc) return fail("bl_rst1", rc);
  sleepMsFn(6u);
  if (cancelledFn()) return fail("cancelled", -4);

  // 2. Verify NT36536 silicon TRIM_ID (dummy 6-zero write then same-page 6-byte read).
  const uint8_t zeros6[6] = {};
  rc = wrChecked(kNvtChipVerTrim, zeros6, sizeof zeros6, true);
  if (rc) return fail("trim_wr", rc);
  rc = readFn(kNvtChipVerTrim, res.trim, sizeof res.trim, false);
  if (rc) return fail("trim_rd", rc);
  if (!nt36536TrimIdMatches(res.trim)) return fail("trim_id", -5);

  // Read cascade strap for diagnostics (read-only); propagate transport failures immediately.
  rc = readFn(kNvtEnbCasc, &res.cascStrap, 1u, true);
  if (rc) return fail("casc_rd", rc);
  if (cancelledFn()) return fail("cancelled", -4);

  // 3. Second bootloader reset immediately before SRAM download.
  rc = wrU8(kNvtSwRstN8, 0x69u);
  if (rc) return fail("bl_rst2", rc);
  sleepMsFn(6u);
  if (cancelledFn()) return fail("cancelled", -4);

  // 4. Program hardware ILM & DLM golden CRC banks.
  if ((rc = wrLe24(kNvtIlmDes, parts[0].sramAddr)) ||
      (rc = wrLe24(kNvtIlmLen, parts[0].size)) ||
      (rc = wrLe32(kNvtGIlmCrc, parts[0].crc)) ||
      (rc = wrLe24(kNvtDlmDes, parts[1].sramAddr)) ||
      (rc = wrLe24(kNvtDlmLen, parts[1].size)) ||
      (rc = wrLe32(kNvtGDlmCrc, parts[1].crc))) {
    return fail("crc_bank", rc);
  }

  if (res.cascade) {
    rc = wrU8(kNvtTxAutoCopyEn, 0x56u);
    if (rc) return fail("auto_copy_en", rc);
  }

  // 5. Block-by-block write of all SRAM partitions (strictly validated ILM/DLM SRAM).
  for (unsigned i = 0; i < res.numParts; ++i) {
    size_t rem = size_t(parts[i].size) + 1u;
    uint32_t binAddr  = parts[i].binAddr;
    uint32_t sramAddr = parts[i].sramAddr;
    while (rem > 0u) {
      if (cancelledFn()) return fail("cancelled", -4);
      const size_t chunk = rem > kNvtFwChunkLen ? kNvtFwChunkLen : rem;
      rc = wrChecked(sramAddr, fwData + binAddr, chunk, true);
      if (rc) return fail("sram_wr", rc);
      sramAddr += uint32_t(chunk);
      binAddr  += uint32_t(chunk);
      res.totalBytes += uint32_t(chunk);
      rem -= chunk;
    }
  }

  if (cancelledFn()) return fail("cancelled", -4);

  // 6. Wait for cascade TX auto-copy DMA completion (0x1fc825 -> 0x00).
  if (res.cascade) {
    bool dmaOk = false;
    for (unsigned tries = 0; tries < 200u; ++tries) {
      if (cancelledFn()) return fail("cancelled", -4);
      uint8_t val = 0xffu;
      rc = readFn(kNvtTxAutoCopyEn, &val, 1u, true);
      if (rc) return fail("auto_copy_rd", rc);
      res.autoCopyVal = val;
      if (val == 0u) {
        dmaOk = true;
        break;
      }
      sleepMsFn(2u);
    }
    if (!dmaOk) return fail("auto_copy_wait", -110);
  }

  // 7. Clear reset state, trigger hardware CRC verify/boot (0xae), assert BOOT_RDY (1),
  //    checking cancellation right before each boot-stage write so a late stop never asserts BOOT_RDY.
  if (cancelledFn()) return fail("cancelled", -4);
  rc = wrChecked(kNvtEventBuf + kNvtResetStateOff, zeros6, sizeof zeros6, true);
  if (rc) return fail("boot_rdy", rc);
  if (cancelledFn()) return fail("cancelled", -4);
  const uint8_t crcCmd[2] = {0xaeu, 0x00u};
  rc = wrChecked(kNvtEventBuf + kNvtHostCmdOff, crcCmd, sizeof crcCmd, false);
  if (rc) return fail("boot_rdy", rc);
  if (cancelledFn()) return fail("cancelled", -4);
  rc = wrU8(kNvtBootRdy, 0x01u);
  if (rc) return fail("boot_rdy", rc);

  // 8. Poll RESET_STATE (0x130960) until firmware reaches [0xa0..0xaf].
  bool booted = false;
  for (unsigned tries = 0; tries < 100u; ++tries) {
    if (cancelledFn()) return fail("cancelled", -4);
    sleepMsFn(10u);
    if (cancelledFn()) return fail("cancelled", -4);
    rc = readFn(kNvtEventBuf + kNvtResetStateOff, res.resetState, sizeof res.resetState, true);
    if (rc) return fail("reset_rd", rc);
    if (res.resetState[0] >= kNvtResetInitMin && res.resetState[0] <= kNvtResetInitMax) {
      booted = true;
      break;
    }
  }
  if (!booted) return fail("reset_wait", -110);

  // 9. Read & verify FW_INFO (0x130978): checksum (ver + ~ver == 0xff), PID == 0x6097, and proto == 0xf1.
  if (cancelledFn()) return fail("cancelled", -4);
  uint8_t info[38] = {};
  rc = readFn(kNvtEventBuf + kNvtFwInfoOff, info, sizeof info, true);
  if (rc) return fail("fw_info_rd", rc);
  res.fwInfo = nt36536ParseFwInfo(info);
  if (!res.fwInfo.ok) return fail("fw_info_chk", -2);

  res.ok = true;
  res.stage = "ok";
  res.lastRc = 0;
  return res;
}

// During runtime polling, a wedged or active-observed GENI controller must immediately abort
// polling and enter safe teardown instead of spinning indefinitely.
inline bool shouldAbortPollingOnSpiError(bool isGeniBus, int spiWedged, bool geniActiveObserved)
{
  return isGeniBus && (spiWedged != 0 || geniActiveObserved);
}

constexpr uint64_t kTouchTimeoutMs    = 150ULL;
constexpr uint64_t kTouchTimeoutMaxMs = 500ULL;
constexpr unsigned kTouchMaxDrainBurst = 8U;

// Adaptive cancel timeout derived from real measured SPI frame read duration:
// keeps at least kTouchTimeoutMs (150 ms) so normal 8-16 ms swipe intervals never
// split drags under WindowServer/IOSleep jitter, while scaling safely if SPI slows down.
inline uint64_t touchCancelTimeoutMs(uint64_t lastSpiReadUs)
{
  const uint64_t spiMs = (lastSpiReadUs + 999ULL) / 1000ULL;
  const uint64_t adaptive = spiMs * 4ULL + 80ULL;
  uint64_t t = adaptive > kTouchTimeoutMs ? adaptive : kTouchTimeoutMs;
  if (t > kTouchTimeoutMaxMs) t = kTouchTimeoutMaxMs;
  return t;
}

inline bool touchTimedOut(uint64_t nowMs, uint64_t lastPacketMs, uint64_t timeoutMs = kTouchTimeoutMs)
{
  return nowMs >= lastPacketMs && (nowMs - lastPacketMs) >= timeoutMs;
}

// Map panel pixel coordinates (0..panelW-1, 0..panelH-1) with optional axis flip bitmask
// (bit 0 = flip X, bit 1 = flip Y; default 0 matches Y700 1904x3040 portrait origin top-left).
inline void nt36536ApplyFlip(int32_t &x, int32_t &y, uint32_t flipMask,
                             int32_t panelW = kPanelW, int32_t panelH = kPanelH)
{
  if (x < 0) x = 0;
  if (y < 0) y = 0;
  if (panelW > 0 && x >= panelW) x = panelW - 1;
  if (panelH > 0 && y >= panelH) y = panelH - 1;
  if ((flipMask & 1u) && panelW > 0) x = (panelW - 1) - x;
  if ((flipMask & 2u) && panelH > 0) y = (panelH - 1) - y;
}

inline uint32_t geniFwProtocol(uint32_t fwRev)
{
  return (fwRev >> 8) & 0xffu;
}

// Track cached NT36536 SPI page selection so consecutive 65-byte event reads skip redundant
// set_page transactions, while any non-event page write, SPI error, bad checksum, ESD recovery,
// firmware upload, or bus cleanup invalidates the cache.
struct NvtPageCache {
  uint32_t page = 0;
  bool     valid = false;

  void invalidate() { valid = false; }
  bool needsSelect(uint32_t addr) const { return !valid || page != (addr >> 7); }
  void markSelected(uint32_t addr) { page = (addr >> 7); valid = true; }
};

// Track successfully delivered HID pointer button state so a failed release report (alloc or
// handleReport error) can NEVER leave a mouse button stuck pressed in WindowServer.
struct HidButtonTracker {
  uint8_t deliveredButtons = 0;
  bool    releasePending = false;
  int32_t lastX = 0;
  int32_t lastY = 0;

  void reset()
  {
    deliveredButtons = 0;
    releasePending = false;
    lastX = 0;
    lastY = 0;
  }

  template <typename SendFn, typename SleepFn>
  bool flushPendingRelease(SendFn sendFn, SleepFn sleepMsFn, unsigned maxRetries = 3U)
  {
    if (!releasePending && deliveredButtons == 0) return true;
    for (unsigned attempt = 0; attempt < maxRetries; ++attempt) {
      if (sendFn(0u, lastX, lastY)) {
        deliveredButtons = 0;
        releasePending = false;
        return true;
      }
      if (attempt + 1U < maxRetries) sleepMsFn(2U);
    }
    releasePending = true;
    return false;
  }

  template <typename SendFn, typename SleepFn>
  bool sendTracked(uint8_t buttons, int32_t x, int32_t y, SendFn sendFn, SleepFn sleepMsFn,
                   unsigned releaseRetries = 3U)
  {
    // If an earlier release failed, clear it BEFORE accepting any new button press.
    if (releasePending) {
      if (!flushPendingRelease(sendFn, sleepMsFn, releaseRetries)) {
        return false;
      }
    }
    if (buttons == 0u && deliveredButtons != 0u) {
      lastX = x;
      lastY = y;
      for (unsigned attempt = 0; attempt < releaseRetries; ++attempt) {
        if (sendFn(0u, x, y)) {
          deliveredButtons = 0u;
          releasePending = false;
          return true;
        }
        if (attempt + 1U < releaseRetries) sleepMsFn(2U);
      }
      releasePending = true;
      return false;
    }
    if (sendFn(buttons, x, y)) {
      deliveredButtons = buttons;
      lastX = x;
      lastY = y;
      if (buttons == 0u) releasePending = false;
      return true;
    }
    return false;
  }
};

// Per-window SPI frame latency & packet-rate tracker (pure, host-testable).
// Window starts on the FIRST packet of an active interaction so idle time before a swipe
// never depresses the reported packets-per-second (pps).
struct TouchRateStats {
  uint64_t windowStartMs = 0;
  uint32_t packets = 0;
  uint64_t minUs = ~0ULL;
  uint64_t maxUs = 0;
  uint64_t sumUs = 0;

  void reset()
  {
    windowStartMs = 0;
    packets = 0;
    minUs = ~0ULL;
    maxUs = 0;
    sumUs = 0;
  }

  void record(uint64_t spiReadUs, uint64_t nowMs)
  {
    if (packets == 0) windowStartMs = nowMs;
    ++packets;
    if (spiReadUs < minUs) minUs = spiReadUs;
    if (spiReadUs > maxUs) maxUs = spiReadUs;
    sumUs += spiReadUs;
  }

  // Record only during active touch interactions (and the terminal lift frame) so idle
  // zero-contact packets never contaminate the windowStartMs or reported PPS.
  void recordIfActive(bool hadContacts, unsigned frameCount, uint64_t spiReadUs, uint64_t nowMs)
  {
    if (hadContacts || frameCount > 0u) {
      record(spiReadUs, nowMs);
    }
  }

  uint64_t avgUs() const { return packets ? (sumUs / packets) : 0ULL; }

  uint32_t packetsPerSec(uint64_t nowMs) const
  {
    if (!packets || nowMs <= windowStartMs) return 0u;
    const uint64_t dtMs = nowMs - windowStartMs;
    return uint32_t((uint64_t(packets) * 1000ULL + (dtMs / 2ULL)) / dtMs);
  }
};

// Decode SM8750 GCC QUP1 SE4 RCG frequency (Hz) from CFG/M/N registers.
inline uint32_t decodeSe4RcgHz(uint32_t cfg, uint32_t m, uint32_t notNMinusM)
{
  static constexpr uint32_t kParents[8] = {
      19200000U, 600000000U, 500000000U, 0U, 0U, 0U, 300000000U, 0U
  };
  uint64_t hz = kParents[(cfg >> 8) & 7u];
  if (!hz) return 0;
  const uint32_t div  = cfg & 0x1fu;
  const uint32_t mode = (cfg >> 12) & 3u;
  if (div) hz = (hz * 2ULL) / (div + 1u);
  if (mode) {
    const uint32_t mm = m & 0xffffu;
    const uint32_t n  = ((~notNMinusM) & 0xffffu) + mm;
    if (!mm || !n || mm > n) return 0;
    hz = (hz * mm) / n;
  }
  return uint32_t(hz);
}

}  // namespace y700touch
