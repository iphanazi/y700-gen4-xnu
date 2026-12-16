// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for Y700Touch: NT36536 report checksum, multi-slot decode,
// coordinate scaling (19040x30400 -> 1904x3040), trim ID validation, GCC RCG
// frequency decode, TouchRotation, TouchGesture, and TouchHid 7-byte pointer report.
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>

#include "../drivers/Y700Touch/Y700TouchHw.h"
#include "../drivers/Y700Touch/TouchHid.h"
#include "../drivers/Y700Touch/TouchGesture.h"
#include "../drivers/Y700Touch/TouchPointer.h"
extern "C" {
#include "../drivers/Y700Touch/GeniSpi.h"
}

using namespace y700touch;

static void finalizeChecksum(uint8_t report[kNvtReportBytes])
{
  uint8_t sum = 0;
  for (unsigned i = 0; i < kNvtChecksumBytes - 1; ++i) sum = uint8_t(sum + report[i]);
  report[kNvtChecksumBytes - 1] = uint8_t(0u - sum);
}

static void putSlot(uint8_t report[kNvtReportBytes], unsigned idx, uint8_t id1Based,
                    uint8_t state, uint16_t rx, uint16_t ry, uint8_t width)
{
  uint8_t *r = report + idx * kNvtRecordBytes;
  r[0] = uint8_t((id1Based << 3) | (state & 7u));
  r[1] = uint8_t(rx >> 8);
  r[2] = uint8_t(rx & 0xffu);
  r[3] = uint8_t(ry >> 8);
  r[4] = uint8_t(ry & 0xffu);
  r[5] = width;
}

int main()
{
  // 1. Trim ID validation (byte 2 unmasked)
  const uint8_t goodTrim[6] = {0x15, 0x0e, 0x99, 0x23, 0x65, 0x03};
  const uint8_t badTrim[6]  = {0x15, 0x0e, 0x00, 0x23, 0x65, 0x04};
  assert(nt36536TrimIdMatches(goodTrim));
  assert(!nt36536TrimIdMatches(badTrim));

  // 2. Recovery frame (0x77 x 6)
  uint8_t recov[kNvtReportBytes] = {};
  memset(recov, 0x77, 6);
  DecodedFrame rf = nt36536DecodeFrame(recov, sizeof recov);
  assert(rf.recoveryReq && !rf.checksumOk && rf.count == 0);

  // 3. Valid 2-finger packet at center and bottom-right corner
  uint8_t pkt[kNvtReportBytes] = {};
  putSlot(pkt, 0, 1, kNvtStateEnter, 9520, 15200, 12);
  putSlot(pkt, 1, 2, kNvtStateMove, 19040, 30400, 8);
  finalizeChecksum(pkt);
  DecodedFrame f = nt36536DecodeFrame(pkt, sizeof pkt);
  assert(f.checksumOk && !f.recoveryReq && f.count == 2);
  assert(f.points[0].slot == 0 && f.points[0].panelX == 951 && f.points[0].panelY == 1519);
  assert(f.points[1].slot == 1 && f.points[1].panelX == 1903 && f.points[1].panelY == 3039);

  // 4. Corrupted checksum must be rejected
  pkt[10] ^= 0x01;
  DecodedFrame bad = nt36536DecodeFrame(pkt, sizeof pkt);
  assert(!bad.checksumOk && bad.count == 0);

  // 5. Out-of-bounds coordinates ignored even with valid checksum
  uint8_t oob[kNvtReportBytes] = {};
  putSlot(oob, 0, 1, kNvtStateEnter, 20000, 1000, 5);
  finalizeChecksum(oob);
  DecodedFrame of = nt36536DecodeFrame(oob, sizeof oob);
  assert(of.checksumOk && of.count == 0);

  // 6. GCC SE4 RCG rate decoding + CBCR CLK_OFF strict check
  assert(decodeSe4RcgHz(0x001u, 0, 0) == 19200000u);
  assert(decodeSe4RcgHz((1u << 8) | 11u, 0, 0) == 100000000u);
  assert(!cbcrIsOn(0x80000002u));  // CLK_OFF=1 must ALWAYS be OFF even with bit 1 set
  assert(!cbcrIsOn(0x80000000u));
  assert(cbcrIsOn(0x00000000u));
  assert(cbcrIsOn(0x00000002u));

  // 7. Gesture -> 7-byte absolute pointer HID report (tap produces move + left press + left release)
  pianotouch::Gesture g;
  pianotouch::GestureConfig cfg;
  cfg.gestures = true;
  pianotouch::gestureReset(g, cfg);

  pianotouch::GestureContact c1{1, false, 952, 1520, 1};
  pianotouch::GestureContact c2{1, false, 952, 1520, 2};
  pianotouch::GestureOut out{};
  pianotouch::gestureUpdate(g, &c1, 1, 100, out);
  pianotouch::gestureUpdate(g, &c2, 1, 110, out);
  pianotouch::gestureUpdate(g, nullptr, 0, 140, out);
  assert(out.n >= 2);
  bool sawDown = false, sawUp = false;
  for (unsigned i = 0; i < out.n; ++i) {
    uint8_t wire[pianotouch::kMaxReportBytes] = {};
    unsigned len = pianotouch::pointerReport(out.r[i], kPanelW, kPanelH, false, wire);
    assert(len == pianotouch::kPointerBytes);
    if (wire[0] & pianotouch::kButtonLeft) sawDown = true;
    else if (sawDown) sawUp = true;
    uint16_t hx = uint16_t(wire[1] | (uint16_t(wire[2]) << 8));
    uint16_t hy = uint16_t(wire[3] | (uint16_t(wire[4]) << 8));
    assert(hx > 15000 && hx < 18000);
    assert(hy > 15000 && hy < 18000);
  }
  assert(sawDown && sawUp);

  // 8. Dropped frame / timeout cancel must NOT synthesize a false click on tap, and MUST release a held drag
  pianotouch::gestureReset(g, cfg);
  pianotouch::gestureUpdate(g, &c1, 1, 200, out);
  pianotouch::gestureCancel(g, out, 250);
  for (unsigned i = 0; i < out.n; ++i) {
    assert((out.r[i].buttons & pianotouch::kButtonLeft) == 0);
  }
  // Start a drag (move past drag threshold) then cancel -> button must be released
  pianotouch::GestureConfig dragCfg;
  dragCfg.gestures = false;  // plain pointer holds left button while touching
  pianotouch::gestureReset(g, dragCfg);
  pianotouch::gestureUpdate(g, &c1, 1, 300, out);
  assert(out.n >= 1 && (out.r[out.n - 1].buttons & pianotouch::kButtonLeft) != 0);
  pianotouch::gestureCancel(g, out, 350);
  assert(out.n >= 1 && out.r[out.n - 1].buttons == 0);

  // 9. 90-degree rotated tap + lift uses rotated 3040x1904 desktop dimensions even on empty lift frame
  pianotouch::gestureReset(g, cfg);
  const PatPoint desk90 = pat_rotate(90, 0, 0, kPanelW, kPanelH);
  assert(desk90.width == kPanelH && desk90.height == kPanelW);
  const PatPoint rp = pat_rotate(90, 200, 240, kPanelW, kPanelH);  // x = 3039 - 240 = 2799 in 3040-wide desktop
  assert(rp.x == 2799 && rp.y == 200);
  pianotouch::GestureContact rc1{1, false, rp.x, rp.y, 1};
  pianotouch::GestureContact rc2{1, false, rp.x, rp.y, 2};
  pianotouch::gestureUpdate(g, &rc1, 1, 400, out);
  pianotouch::gestureUpdate(g, &rc2, 1, 410, out);
  pianotouch::gestureUpdate(g, nullptr, 0, 440, out);
  assert(out.n >= 2);
  for (unsigned i = 0; i < out.n; ++i) {
    uint8_t wire[pianotouch::kMaxReportBytes] = {};
    unsigned len = pianotouch::pointerReport(out.r[i], desk90.width, desk90.height, false, wire);
    assert(len == pianotouch::kPointerBytes);
    uint16_t hx = uint16_t(wire[1] | (uint16_t(wire[2]) << 8));
    // rp.x = 2799 out of 3040 -> ~30179 (would clamp to 32767 if mistakenly scaled against 1904!)
    assert(hx > 28000 && hx < 31500);
  }

  // 10. Post-SPI adaptive timeout helper: default 150 ms floor survives normal IOSleep jitter,
  //     scales up for slow SPI reads (capped at 500 ms), and never underflows.
  assert(!touchTimedOut(1149, 1000));
  assert(touchTimedOut(1150, 1000));
  assert(touchTimedOut(1505, 1000));
  assert(!touchTimedOut(999, 1000));
  assert(touchCancelTimeoutMs(500ULL) == 150ULL);
  assert(touchCancelTimeoutMs(1000ULL) == 150ULL);
  assert(touchCancelTimeoutMs(20000ULL) == 160ULL);
  assert(touchCancelTimeoutMs(200000ULL) == 500ULL);

  // 11. GeniSpi timeout snapshot, error-bit preservation before IRQ clear, DELAY_COUNTERS=0,
  //     and SE_IRQ_EN never written 0xffffffff (poll_only=1 keeps SE_IRQ_EN=0).
  struct FakeGeni {
    uint32_t reg[0x1000 / 4];
    uint32_t qupVer;
    bool recoverFails;
    bool loopbackEcho;
    uint32_t maxSeIrqEnWritten;
    uint32_t txWord;
    uint32_t injectErrOnCmd;
    bool setActiveOnCmd;
    bool setActiveOnIrqClear;
    bool clearActiveAfterStatusRead;
    unsigned wrCount;
  };
  auto fakeRd = [](void *ctx, uint32_t off) -> uint32_t {
    auto *f = static_cast<FakeGeni *>(ctx);
    if (off == SE_GENI_RX_FIFOn && f->loopbackEcho) return f->txWord;
    const uint32_t v = (off < 0x1000u) ? f->reg[off / 4] : 0u;
    if (off == SE_GENI_STATUS && f->clearActiveAfterStatusRead && (v & GENI_STATUS_ACTIVE)) {
      f->reg[SE_GENI_STATUS / 4] &= ~GENI_STATUS_ACTIVE;
    }
    return v;
  };
  auto fakeWr = [](void *ctx, uint32_t off, uint32_t val) {
    auto *f = static_cast<FakeGeni *>(ctx);
    if (off >= 0x1000u) return;
    ++f->wrCount;
    if (off == SE_IRQ_EN) {
      if (val > f->maxSeIrqEnWritten) f->maxSeIrqEnWritten = val;
      f->reg[off / 4] = val;
      return;
    }
    if (off == SE_GENI_M_IRQ_CLEAR) {
      f->reg[SE_GENI_M_IRQ_STATUS / 4] &= ~val;
      if (f->setActiveOnIrqClear) f->reg[SE_GENI_STATUS / 4] |= GENI_STATUS_M_ACTIVE;
      return;
    }
    if (off == SE_GENI_TX_FIFOn) {
      f->txWord = val;
      if (f->loopbackEcho) {
        f->reg[SE_GENI_RX_FIFO_STATUS / 4] = 1u;  // 1 full 32-bit word ready
        f->reg[SE_GENI_M_IRQ_STATUS / 4] |= GENI_M_RX_FIFO_LAST | GENI_M_CMD_DONE;
      }
      return;
    }
    if (off == SE_GENI_M_CMD_CTRL_REG && (val & (GENI_M_CMD_CANCEL | GENI_M_CMD_ABORT))) {
      if (!f->recoverFails) {
        f->reg[SE_GENI_M_IRQ_STATUS / 4] |= GENI_M_CMD_CANCEL_DONE | GENI_M_CMD_ABORT_DONE;
        f->reg[SE_GENI_STATUS / 4] &= ~GENI_STATUS_ACTIVE;
      }
      return;
    }
    if (off == SE_GENI_M_CMD0) {
      f->reg[off / 4] = val;
      if (f->injectErrOnCmd) f->reg[SE_GENI_M_IRQ_STATUS / 4] |= f->injectErrOnCmd;
      if (f->setActiveOnCmd) f->reg[SE_GENI_STATUS / 4] |= GENI_STATUS_M_ACTIVE;
      return;
    }
    f->reg[off / 4] = val;
  };
  auto fakeQupRd = [](void *ctx, uint32_t off) -> uint32_t {
    auto *f = static_cast<FakeGeni *>(ctx);
    return off == QUPV3_HW_VER_REG ? f->qupVer : 0u;
  };

  FakeGeni fg{};
  fg.qupVer = 0x40000000u;
  fg.reg[GENI_FW_REVISION_RO / 4] = 0x00000102u;
  fg.reg[GENI_IF_DISABLE_RO / 4]  = GENI_FIFO_IF_DISABLE;
  fg.reg[SE_HW_PARAM_0 / 4]       = (32u << 24) | (16u << 16);
  fg.reg[SE_SPI_DELAY_COUNTERS / 4] = 0x12345678u;
  fg.reg[SE_GENI_S_IRQ_STATUS / 4]  = 0x00000042u;
  fg.reg[SE_GENI_TX_FIFO_STATUS / 4] = 0x00000001u;

  geni_spi spi{};
  spi.se = {&fg, fakeRd, fakeWr, nullptr};
  spi.wrapper = {&fg, fakeQupRd, nullptr, nullptr};
  spi.allow_fifo_disabled = 1;
  spi.poll_only = 1;
  spi.poll_limit = 8;
  assert(geni_spi_init(&spi) == 0);
  assert(spi.info.fifo_disabled == 1);
  assert(fg.reg[SE_SPI_DELAY_COUNTERS / 4] == 0u);
  assert(fg.maxSeIrqEnWritten == 0u);  // poll_only=1 never enables SE_IRQ_EN
  assert(geni_spi_setup(&spi, 0, 0) == 0);
  assert(geni_spi_set_clock(&spi, 8000000u, 19200000u, 0) == 0);

  const uint8_t tx[4] = {0xa5, 0x5a, 0x3c, 0xc3};
  uint8_t rx[4] = {};
  assert(geni_spi_transfer(&spi, tx, rx, sizeof tx, 0) == GENI_ERR_TIMEOUT);
  assert(spi.snap_valid == 1 && !spi.wedged);
  assert(spi.snap_if_disable == GENI_FIFO_IF_DISABLE);
  assert(spi.snap_s_irq == 0x00000042u);
  assert(spi.snap_m_cmd0 == (uint32_t(GENI_M_CMD_TX_RX) << GENI_M_OPCODE_SHIFT));
  assert(spi.snap_post_status == 0u);

  // Error IRQ bits captured BEFORE M_IRQ_CLEAR wipes them
  fg.injectErrOnCmd = GENI_M_CMD_FAILURE;
  assert(geni_spi_transfer(&spi, tx, rx, sizeof tx, 0) == GENI_ERR_IO);
  assert(spi.snap_valid == 1 && (spi.snap_irq & GENI_M_CMD_FAILURE) != 0);
  fg.injectErrOnCmd = 0;

  // 12. Active controller refusal produces ZERO GENI writes; failed cancel/abort wedges engine
  //     and geni_spi_quiesce() on active/wedged controller produces ZERO GENI writes.
  FakeGeni fgBusy{};
  fgBusy.qupVer = 0x40000000u;
  fgBusy.reg[GENI_FW_REVISION_RO / 4] = 0x00000102u;
  fgBusy.reg[SE_HW_PARAM_0 / 4] = (32u << 24) | (16u << 16);
  fgBusy.reg[SE_GENI_STATUS / 4] = GENI_STATUS_M_ACTIVE;
  fgBusy.reg[SE_IRQ_EN / 4] = GENI_IRQ_M;
  fgBusy.reg[SE_GENI_TX_WATERMARK_REG / 4] = 7u;
  geni_spi spiBusy{};
  spiBusy.se = {&fgBusy, fakeRd, fakeWr, nullptr};
  spiBusy.wrapper = {&fgBusy, fakeQupRd, nullptr, nullptr};
  spiBusy.poll_only = 1;
  assert(geni_spi_init(&spiBusy) == GENI_ERR_IO && spiBusy.wedged == 1);
  assert(fgBusy.wrCount == 0u);  // Refused ownership -> ZERO writes to active GENI!
  assert(geni_spi_quiesce(&spiBusy) == GENI_ERR_IO);
  assert(fgBusy.wrCount == 0u);  // Quiesce on active/wedged GENI -> ZERO writes!
  assert(fgBusy.reg[SE_IRQ_EN / 4] == GENI_IRQ_M && fgBusy.reg[SE_GENI_TX_WATERMARK_REG / 4] == 7u);

  fg.recoverFails = true;
  fg.setActiveOnCmd = true;
  fg.reg[SE_GENI_STATUS / 4] = 0;
  fg.reg[SE_GENI_M_IRQ_STATUS / 4] = 0;
  assert(geni_spi_setup(&spi, GENI_SPI_LOOP, 0) == 0);
  // Timeout where cancel+abort both fail -> wedges controller and returns GENI_ERR_IO
  assert(geni_spi_transfer(&spi, tx, rx, sizeof tx, 0) == GENI_ERR_IO && spi.wedged == 1);
  assert((spi.snap_post_status & GENI_STATUS_ACTIVE) != 0u);
  const unsigned wrAfterWedge = fg.wrCount;
  assert(geni_spi_setup(&spi, 0, 0) == GENI_ERR_IO);          // blocked while wedged
  assert(geni_spi_quiesce(&spi) == GENI_ERR_IO);              // still active -> ZERO writes
  fg.reg[SE_GENI_STATUS / 4] = 0;
  fg.recoverFails = false;
  fg.setActiveOnCmd = false;
  // Once wedged, quiesce performs ZERO GENI writes and stays fail-closed (GENI_ERR_IO)
  assert(geni_spi_quiesce(&spi) == GENI_ERR_IO);
  assert(fg.wrCount == wrAfterWedge);

  // 13. Loopback PASS + poll_only=2 uses defined SE_IRQ_EN mask and quiesce masks it back to 0
  FakeGeni fgLoop{};
  fgLoop.qupVer = 0x40000000u;
  fgLoop.reg[GENI_FW_REVISION_RO / 4] = 0x00000102u;
  fgLoop.reg[SE_HW_PARAM_0 / 4] = (32u << 24) | (16u << 16);
  fgLoop.loopbackEcho = true;
  geni_spi spiLoop{};
  spiLoop.se = {&fgLoop, fakeRd, fakeWr, nullptr};
  spiLoop.wrapper = {&fgLoop, fakeQupRd, nullptr, nullptr};
  spiLoop.poll_only = 2;
  spiLoop.poll_limit = 8;
  assert(geni_spi_init(&spiLoop) == 0);
  assert(fgLoop.reg[SE_IRQ_EN / 4] == (GENI_IRQ_M | GENI_IRQ_S | GENI_IRQ_DMA_TX | GENI_IRQ_DMA_RX));
  assert(geni_spi_setup(&spiLoop, GENI_SPI_LOOP, 0) == 0);
  assert(geni_spi_set_clock(&spiLoop, 8000000u, 19200000u, 0) == 0);
  memset(rx, 0, sizeof rx);
  assert(geni_spi_transfer(&spiLoop, tx, rx, sizeof tx, 0) == 0);
  assert(memcmp(tx, rx, sizeof tx) == 0);
  assert(geni_spi_quiesce(&spiLoop) == 0);
  assert(fgLoop.reg[SE_IRQ_EN / 4] == 0u && fgLoop.reg[SE_GENI_M_IRQ_EN / 4] == 0u);

  // 14. Failed cancel+abort acknowledgements with idle final SE_GENI_STATUS still latch wedged
  FakeGeni fgUnacked{};
  fgUnacked.qupVer = 0x40000000u;
  fgUnacked.reg[GENI_FW_REVISION_RO / 4] = 0x00000102u;
  fgUnacked.reg[SE_HW_PARAM_0 / 4] = (32u << 24) | (16u << 16);
  fgUnacked.recoverFails = true;
  fgUnacked.setActiveOnCmd = false;  // SE_GENI_STATUS stays 0 (idle) despite unacked cancel+abort
  geni_spi spiUnacked{};
  spiUnacked.se = {&fgUnacked, fakeRd, fakeWr, nullptr};
  spiUnacked.wrapper = {&fgUnacked, fakeQupRd, nullptr, nullptr};
  spiUnacked.poll_only = 1;
  spiUnacked.poll_limit = 4;
  assert(geni_spi_init(&spiUnacked) == 0);
  assert(geni_spi_setup(&spiUnacked, 0, 0) == 0);
  assert(geni_spi_set_clock(&spiUnacked, 8000000u, 19200000u, 0) == 0);
  assert(geni_spi_transfer(&spiUnacked, tx, rx, sizeof tx, 0) == GENI_ERR_IO);
  assert(spiUnacked.wedged == 1 && spiUnacked.snap_post_status == 0u);
  assert(geni_spi_transfer(&spiUnacked, tx, rx, sizeof tx, 0) == GENI_ERR_IO);
  assert(geni_spi_quiesce(&spiUnacked) == GENI_ERR_IO);

  // 15. Forced GPIO takeover decision: GCC/SE4 mapping failures, ambiguous clocks, active status all fail closed
  {
    const uint32_t allOff[5]   = {0x80000000u, 0x80000000u, 0x80000000u, 0x80000000u, 0x80000000u};
    const uint32_t allOn[5]    = {0x00000001u, 0x00000001u, 0x00000001u, 0x00000001u, 0x00000001u};
    const uint32_t partial[5]  = {0x00000001u, 0x80000000u, 0x80000000u, 0x80000000u, 0x00000001u};
    const uint32_t enabling[5] = {0x80000001u, 0x80000000u, 0x80000000u, 0x80000000u, 0x80000000u};
    assert(classifyQup1Se4Clocks(allOff) == QupClockState::AllOff);
    assert(classifyQup1Se4Clocks(allOn) == QupClockState::AllOn);
    assert(classifyQup1Se4Clocks(partial) == QupClockState::Ambiguous);
    assert(classifyQup1Se4Clocks(enabling) == QupClockState::Ambiguous);

    assert(!forcedGpioTakeoverAllowed(false, allOff, false, 0u, GENI_STATUS_ACTIVE));
    assert(forcedGpioTakeoverAllowed(true, allOff, false, 0u, GENI_STATUS_ACTIVE));
    assert(!forcedGpioTakeoverAllowed(true, partial, true, 0u, GENI_STATUS_ACTIVE));
    assert(!forcedGpioTakeoverAllowed(true, enabling, true, 0u, GENI_STATUS_ACTIVE));
    assert(!forcedGpioTakeoverAllowed(true, allOn, false, 0u, GENI_STATUS_ACTIVE));
    assert(!forcedGpioTakeoverAllowed(true, allOn, true, GENI_STATUS_M_ACTIVE, GENI_STATUS_ACTIVE));
    assert(!forcedGpioTakeoverAllowed(true, allOn, true, GENI_STATUS_S_ACTIVE, GENI_STATUS_ACTIVE));
    assert(forcedGpioTakeoverAllowed(true, allOn, true, 0u, GENI_STATUS_ACTIVE));
  }

  // 16. Cleanup plan: unowned/active/wedged GENI is NEVER touched; vote only released when confirmed idle
  {
    const BusCleanupPlan activePreInit = planBusCleanup(false, false, true, false, 0u, true);
    assert(!activePreInit.quiesceGeni && activePreInit.parkPinMask == 0u && !activePreInit.releaseVote);
    const BusCleanupPlan initRefusedActive = planBusCleanup(false, true, true, false, 0u, true);
    assert(!initRefusedActive.quiesceGeni && initRefusedActive.parkPinMask == 0u && !initRefusedActive.releaseVote);
    const BusCleanupPlan runtimeWedged = planBusCleanup(true, true, true, false, 0x1fu, true);
    assert(!runtimeWedged.quiesceGeni && runtimeWedged.parkPinMask == 0x1fu && !runtimeWedged.releaseVote);
    const BusCleanupPlan geniOnlyActiveObserved = planBusCleanup(true, false, true, true, 0u, true);
    assert(!geniOnlyActiveObserved.quiesceGeni && geniOnlyActiveObserved.parkPinMask == 0u && !geniOnlyActiveObserved.releaseVote);
    const BusCleanupPlan idleClean = planBusCleanup(true, false, false, true, 0x1fu, true);
    assert(idleClean.quiesceGeni && idleClean.parkPinMask == 0x1fu && idleClean.releaseVote);
    const BusCleanupPlan unknownClock = planBusCleanup(false, false, false, false, 0x1fu, true);
    assert(!unknownClock.quiesceGeni && unknownClock.parkPinMask == 0x1fu && !unknownClock.releaseVote);
  }

  // 17. CS-first GPIO SPI mux + safe pin parking across ALL exit paths:
  //     (a) stuck-low CS -> ONLY GPIO 51 parked Hi-Z pull-up HIGH; ZERO writes to MISO/MOSI/CLK/IRQ
  //     (b) CS ctl readback mismatch -> ONLY GPIO 51 parked; ZERO writes to MISO/MOSI/CLK/IRQ
  //     (c) GPIO SPI teardown / wedged GENI teardown -> CS parked HIGH FIRST (func=0, OE=0, pull-up),
  //         MOSI/CLK/MISO parked non-driving input (func=0, OE=0, pull-down), NEVER returns pins to QUP,
  //         and NEVER restores an unsafe saved OE=1/out=0 CS state!
  //     (d) healthy CS -> all 5 pins configure & verify cleanly
  {
    const uint32_t csSafeHiZ   = tlmmCtl(1, 0, 6, false);
    const uint32_t dataSafeIn  = tlmmCtl(-1, 0, 6, false);
    const uint32_t irqSafeInUp = tlmmCtl(1, 0, 2, false);

    // (a) CS electrically stuck low
    uint32_t ctl[5] = {0x84u, 0x84u, 0x84u, 0x84u, 0x03u};
    uint32_t io[5]  = {0u, 0u, 0u, 0u, 0u};
    uint32_t writes[5] = {};
    uint8_t modMask = 0;
    auto rdCtl = [&](unsigned i) { return ctl[i]; };
    auto rdIoLowCs = [&](unsigned i) { return (i == 3u) ? 0u : ((io[i] & 2u) ? 1u : 0u); };
    auto wrCtl = [&](unsigned i, uint32_t v) { ctl[i] = v; ++writes[i]; };
    auto wrIo  = [&](unsigned i, uint32_t v) { io[i] = v; ++writes[i]; };
    assert(!muxPinsToGpioSpiOps(rdCtl, rdIoLowCs, wrCtl, wrIo, &modMask));
    assert(modMask == (1u << 3));
    const BusCleanupPlan cp = planBusCleanup(false, false, false, false, modMask, false);
    parkModifiedPinsOps(cp.parkPinMask, wrCtl, wrIo);
    assert(writes[3] > 0u && ctl[3] == csSafeHiZ && io[3] == 2u);
    assert(writes[0] == 0u && writes[1] == 0u && writes[2] == 0u && writes[4] == 0u);

    // (b) CS control readback mismatch
    memset(writes, 0, sizeof writes);
    modMask = 0;
    auto rdCtlBadCs = [&](unsigned i) { return (i == 3u) ? 0x84u : ctl[i]; };
    auto rdIoGood = [&](unsigned i) { return (io[i] & 2u) ? 1u : 0u; };
    assert(!muxPinsToGpioSpiOps(rdCtlBadCs, rdIoGood, wrCtl, wrIo, &modMask));
    assert(modMask == (1u << 3));
    parkModifiedPinsOps(modMask, wrCtl, wrIo);
    assert(ctl[3] == csSafeHiZ && io[3] == 2u);
    assert(writes[0] == 0u && writes[1] == 0u && writes[2] == 0u && writes[4] == 0u);

    // (c) Wedged GENI / GPIO teardown: verify CS (3) is parked FIRST before MOSI/CLK/MISO,
    //     all final pins have func=0, OE=0 (never handed back to QUP, never driving low CS or MOSI/CLK).
    ctl[0] = ctl[1] = ctl[2] = ctl[3] = tlmmCtl(0, 1, 6, false);  // QUP func=1
    ctl[4] = irqSafeInUp;
    io[0] = io[1] = io[2] = io[3] = io[4] = 0u;                   // even if CS latch was 0!
    unsigned firstPinWritten = 99u;
    bool csParkedBeforeData = true;
    bool csWasParked = false;
    auto wrCtlOrder = [&](unsigned i, uint32_t v) {
      if (firstPinWritten == 99u) firstPinWritten = i;
      if (i == 3u && v == csSafeHiZ) csWasParked = true;
      if ((i == 0u || i == 1u || i == 2u) && !csWasParked) csParkedBeforeData = false;
      ctl[i] = v;
    };
    auto wrIoOrder = [&](unsigned i, uint32_t v) {
      if (firstPinWritten == 99u) firstPinWritten = i;
      io[i] = v;
    };
    parkModifiedPinsOps(0x1fu, wrCtlOrder, wrIoOrder);
    assert(firstPinWritten == 3u && csWasParked && csParkedBeforeData);
    assert(ctl[3] == csSafeHiZ && io[3] == 2u);         // CS: func=0, OE=0, pull-up, latch=HIGH
    assert(ctl[0] == dataSafeIn && io[0] == 0u);        // MISO: func=0, OE=0, pull-down
    assert(ctl[1] == dataSafeIn && io[1] == 0u);        // MOSI: func=0, OE=0, pull-down (not driving)
    assert(ctl[2] == dataSafeIn && io[2] == 0u);        // CLK:  func=0, OE=0, pull-down (not driving)
    assert(ctl[4] == irqSafeInUp && io[4] == 0u);       // IRQ:  func=0, OE=0, pull-up
    for (unsigned i = 0; i < 5u; ++i) {
      assert(((ctl[i] >> 2) & 0xfu) == 0u);             // ZERO pins handed back to QUP (func=0)
      assert(((ctl[i] >> 9) & 1u) == 0u);               // ZERO pins driving output (OE=0)
    }

    // (d) Healthy CS and pins -> mux succeeds
    memset(ctl, 0, sizeof ctl);
    memset(io, 0, sizeof io);
    memset(writes, 0, sizeof writes);
    modMask = 0;
    assert(muxPinsToGpioSpiOps(rdCtl, rdIoGood, wrCtl, wrIo, &modMask));
    assert(modMask == 0x1fu);
    assert(writes[0] > 0u && writes[1] > 0u && writes[2] > 0u && writes[3] > 0u && writes[4] > 0u);
  }

  // 18. Loopback error teardown: transient active observation latched before SE_GENI_STATUS returns idle,
  //     and once active is observed GPIO fallback is permanently denied even if status later reads idle.
  {
    FakeGeni fgLb{};
    fgLb.qupVer = 0x40000000u;
    fgLb.reg[GENI_FW_REVISION_RO / 4] = 0x00000102u;
    fgLb.reg[SE_HW_PARAM_0 / 4] = (32u << 24) | (16u << 16);
    geni_spi spiLb{};
    spiLb.se = {&fgLb, fakeRd, fakeWr, nullptr};
    spiLb.wrapper = {&fgLb, fakeQupRd, nullptr, nullptr};
    spiLb.poll_only = 1;
    spiLb.poll_limit = 4;
    assert(geni_spi_init(&spiLb) == 0);
    assert(geni_spi_setup(&spiLb, GENI_SPI_LOOP, 0) == 0);
    assert(geni_spi_set_clock(&spiLb, 8000000u, 19200000u, 0) == 0);

    // Transfer fails, then sequencer transiently shows active when teardown runs -> latch BOTH activeObserved & wedged
    assert(geni_spi_transfer(&spiLb, tx, rx, sizeof tx, 0) == GENI_ERR_TIMEOUT);
    fgLb.reg[SE_GENI_STATUS / 4] = GENI_STATUS_S_ACTIVE;
    bool activeObserved = false;
    if (spiLb.wedged || (fgLb.reg[SE_GENI_STATUS / 4] & GENI_STATUS_ACTIVE)) {
      spiLb.wedged = 1;
      activeObserved = true;
    } else if (geni_spi_setup(&spiLb, 0, 0) != 0) {
      spiLb.wedged = 1;
      activeObserved = true;
    }
    assert(activeObserved && spiLb.wedged == 1);
    // Even if sequencer subsequently returns to idle before retry/fallback/cleanup:
    fgLb.reg[SE_GENI_STATUS / 4] = 0u;
    assert(!canFallbackToGpio(true, activeObserved, false, true, true));
    assert(!canFallbackToGpio(true, false, spiLb.wedged != 0, true, true));
    assert(!canFallbackToGpio(true, false, false, false, true));
    assert(canFallbackToGpio(true, false, false, true, true));
    const BusCleanupPlan cp = planBusCleanup(true, spiLb.wedged != 0, activeObserved, true, 0u, true);
    assert(!cp.quiesceGeni && cp.parkPinMask == 0u && !cp.releaseVote);
    const unsigned wrBefore = fgLb.wrCount;
    assert(geni_spi_quiesce(&spiLb) == GENI_ERR_IO);
    assert(fgLb.wrCount == wrBefore);  // ZERO writes to wedged GENI
  }

  // 19. Runtime wedge immediately aborts polling loop (never spins indefinitely with held pins/clocks)
  {
    assert(shouldAbortPollingOnSpiError(true, 1, false));
    assert(shouldAbortPollingOnSpiError(true, 0, true));
    assert(!shouldAbortPollingOnSpiError(true, 0, false));
    assert(!shouldAbortPollingOnSpiError(false, 1, true));  // GPIO mode does not use GENI
  }

  // 20. Independent quiesce & incomplete-transfer active-latch coverage:
  //     (a) Initially UNWEDGED (wedged==0) active controller -> geni_spi_quiesce() performs ZERO writes & wedges
  //     (b) Initially idle controller becomes active during quiesce -> post-quiesce check returns GENI_ERR_IO & wedges
  //     (c) Incomplete FIFO transfer with CMD_DONE + active post-status -> latches wedged=1 even if status later returns idle
  {
    // (a) Unwedged + active before quiesce -> ZERO writes
    FakeGeni fgAct{};
    fgAct.qupVer = 0x40000000u;
    fgAct.reg[GENI_FW_REVISION_RO / 4] = 0x00000102u;
    fgAct.reg[SE_HW_PARAM_0 / 4] = (32u << 24) | (16u << 16);
    geni_spi spiAct{};
    spiAct.se = {&fgAct, fakeRd, fakeWr, nullptr};
    spiAct.wrapper = {&fgAct, fakeQupRd, nullptr, nullptr};
    spiAct.poll_only = 1;
    assert(geni_spi_init(&spiAct) == 0 && spiAct.wedged == 0);
    fgAct.reg[SE_GENI_STATUS / 4] = GENI_STATUS_S_ACTIVE;  // controller became active while unwedged
    const unsigned wrBefore = fgAct.wrCount;
    assert(geni_spi_quiesce(&spiAct) == GENI_ERR_IO);
    assert(spiAct.wedged == 1);
    assert(fgAct.wrCount == wrBefore);  // ZERO GENI writes when newly active!

    // (b) Idle before quiesce, transitions to active during irq_clear -> post-quiesce catches & wedges
    FakeGeni fgPost{};
    fgPost.qupVer = 0x40000000u;
    fgPost.reg[GENI_FW_REVISION_RO / 4] = 0x00000102u;
    fgPost.reg[SE_HW_PARAM_0 / 4] = (32u << 24) | (16u << 16);
    geni_spi spiPost{};
    spiPost.se = {&fgPost, fakeRd, fakeWr, nullptr};
    spiPost.wrapper = {&fgPost, fakeQupRd, nullptr, nullptr};
    spiPost.poll_only = 1;
    assert(geni_spi_init(&spiPost) == 0 && spiPost.wedged == 0);
    fgPost.setActiveOnIrqClear = true;
    assert(geni_spi_quiesce(&spiPost) == GENI_ERR_IO);
    assert(spiPost.wedged == 1);

    // (c) Incomplete FIFO transfer with CMD_DONE (rx_rem > 0) while SE_GENI_STATUS stays active -> latches wedged
    FakeGeni fgInc{};
    fgInc.qupVer = 0x40000000u;
    fgInc.reg[GENI_FW_REVISION_RO / 4] = 0x00000102u;
    fgInc.reg[SE_HW_PARAM_0 / 4] = (32u << 24) | (16u << 16);
    fgInc.injectErrOnCmd = GENI_M_CMD_DONE;  // CMD_DONE fires with 0 RX bytes -> rx_rem > 0 -> GENI_ERR_IO
    fgInc.setActiveOnCmd = true;             // SE_GENI_STATUS has M_ACTIVE on post-status read
    geni_spi spiInc{};
    spiInc.se = {&fgInc, fakeRd, fakeWr, nullptr};
    spiInc.wrapper = {&fgInc, fakeQupRd, nullptr, nullptr};
    spiInc.poll_only = 1;
    spiInc.poll_limit = 4;
    assert(geni_spi_init(&spiInc) == 0 && spiInc.wedged == 0);
    assert(geni_spi_setup(&spiInc, 0, 0) == 0);
    assert(geni_spi_set_clock(&spiInc, 8000000u, 19200000u, 0) == 0);
    assert(geni_spi_transfer(&spiInc, tx, rx, sizeof tx, 0) == GENI_ERR_IO);
    assert(spiInc.wedged == 1 && (spiInc.snap_post_status & GENI_STATUS_ACTIVE) != 0u);
    // Even if status returns idle before next decision, wedged stays latched and blocks fallback/quiesce
    fgInc.reg[SE_GENI_STATUS / 4] = 0u;
    const unsigned wrIncBefore = fgInc.wrCount;
    assert(geni_spi_quiesce(&spiInc) == GENI_ERR_IO);
    assert(fgInc.wrCount == wrIncBefore);
    assert(!canFallbackToGpio(true, false, spiInc.wedged != 0, true, false));

    // (d) Incomplete CMD_DONE where snap_status reads active and snap_post_status transitions to idle
    FakeGeni fgTrans{};
    fgTrans.qupVer = 0x40000000u;
    fgTrans.reg[GENI_FW_REVISION_RO / 4] = 0x00000102u;
    fgTrans.reg[SE_HW_PARAM_0 / 4] = (32u << 24) | (16u << 16);
    fgTrans.injectErrOnCmd = GENI_M_CMD_DONE;
    fgTrans.setActiveOnCmd = true;
    fgTrans.clearActiveAfterStatusRead = true;  // snap_status=ACTIVE, then snap_post_status=0!
    geni_spi spiTrans{};
    spiTrans.se = {&fgTrans, fakeRd, fakeWr, nullptr};
    spiTrans.wrapper = {&fgTrans, fakeQupRd, nullptr, nullptr};
    spiTrans.poll_only = 1;
    spiTrans.poll_limit = 4;
    assert(geni_spi_init(&spiTrans) == 0 && spiTrans.wedged == 0);
    assert(geni_spi_setup(&spiTrans, 0, 0) == 0);
    assert(geni_spi_set_clock(&spiTrans, 8000000u, 19200000u, 0) == 0);
    assert(geni_spi_transfer(&spiTrans, tx, rx, sizeof tx, 0) == GENI_ERR_IO);
    assert((spiTrans.snap_status & GENI_STATUS_ACTIVE) != 0u);
    assert(spiTrans.snap_post_status == 0u);
    assert(spiTrans.wedged == 1);  // Latched from snap_status despite idle snap_post_status!
    assert(geni_spi_quiesce(&spiTrans) == GENI_ERR_IO);
  }

  // 21. CS-first QUP SPI4 mux (muxPinsToQupSpi4Ops):
  //     (a) CS stuck low -> stops immediately; ZERO writes to MISO(0)/MOSI(1)/CLK(2)/IRQ(4)
  //     (b) MOSI(1) readback mismatch -> stops immediately before CLK(2)/IRQ(4)/CS-QUP
  //     (c) GENI becomes active before CS handoff -> CS stays GPIO HIGH (never muxed to QUP), sets outGeniBusy
  //     (d) Healthy QUP mux -> CS driven HIGH first, MISO/MOSI/CLK/IRQ muxed, CS handed to QUP LAST!
  {
    const uint32_t wantSpi = tlmmCtl(0, 1, 6, false);
    const uint32_t csInUp  = tlmmCtl(1, 0, 6, false);
    const uint32_t csOutHi = tlmmCtl(1, 0, 6, true);
    const uint32_t wantIrq = tlmmCtl(1, 0, 2, false);

    // (a) CS stuck low
    uint32_t ctl[5] = {}, io[5] = {}, wr[5] = {};
    uint8_t modMask = 0;
    bool geniBusy = false;
    auto rdCtl = [&](unsigned i) { return ctl[i]; };
    auto rdIoLowCs = [&](unsigned i) { return (i == 3u) ? 0u : ((io[i] & 2u) ? 1u : 0u); };
    auto rdIoGood  = [&](unsigned i) { return (io[i] & 2u) ? 1u : 0u; };
    auto wrCtl = [&](unsigned i, uint32_t v) { ctl[i] = v; ++wr[i]; };
    auto wrIo  = [&](unsigned i, uint32_t v) { io[i] = v; ++wr[i]; };
    auto idleTrue  = []() { return true; };
    auto idleFalse = []() { return false; };
    assert(!muxPinsToQupSpi4Ops(rdCtl, rdIoLowCs, wrCtl, wrIo, idleTrue, &modMask, &geniBusy));
    assert(!geniBusy && modMask == (1u << 3));
    assert(wr[3] > 0u && wr[0] == 0u && wr[1] == 0u && wr[2] == 0u && wr[4] == 0u);

    // (b) MOSI(1) readback mismatch stops before CLK(2)/IRQ(4) and leaves CS as GPIO HIGH
    memset(ctl, 0, sizeof ctl); memset(io, 0, sizeof io); memset(wr, 0, sizeof wr);
    modMask = 0; geniBusy = false;
    auto rdCtlBadMosi = [&](unsigned i) { return (i == 1u) ? 0x0u : ctl[i]; };
    assert(!muxPinsToQupSpi4Ops(rdCtlBadMosi, rdIoGood, wrCtl, wrIo, idleTrue, &modMask, &geniBusy));
    assert(!geniBusy && modMask == ((1u << 3) | (1u << 0) | (1u << 1)));
    assert(wr[2] == 0u && wr[4] == 0u && ctl[3] == csOutHi);

    // (c) GENI busy right before final CS handoff -> CS stays GPIO HIGH, never handed to QUP
    memset(ctl, 0, sizeof ctl); memset(io, 0, sizeof io); memset(wr, 0, sizeof wr);
    modMask = 0; geniBusy = false;
    assert(!muxPinsToQupSpi4Ops(rdCtl, rdIoGood, wrCtl, wrIo, idleFalse, &modMask, &geniBusy));
    assert(geniBusy && ctl[3] == csOutHi);  // CS never switched to wantSpi (QUP)!

    // (d) CS drops physically low during IRQ(4) configuration -> fails immediately, CS NEVER handed to QUP
    memset(ctl, 0, sizeof ctl); memset(io, 0, sizeof io); memset(wr, 0, sizeof wr);
    modMask = 0; geniBusy = false;
    auto rdIoDropOnIrq = [&](unsigned i) -> uint32_t {
      if (i == 3u && wr[4] > 0u) return 0u;  // CS dropped while IRQ was configured
      return (io[i] & 2u) ? 1u : 0u;
    };
    assert(!muxPinsToQupSpi4Ops(rdCtl, rdIoDropOnIrq, wrCtl, wrIo, idleTrue, &modMask, &geniBusy));
    assert(!geniBusy && ctl[3] == csOutHi);  // CS NOT handed to QUP!

    // (e) Healthy QUP mux: verify COMPLETE exact write sequence (CS HIGH first -> MISO -> MOSI -> CLK -> IRQ -> CS->QUP LAST)
    memset(ctl, 0, sizeof ctl); memset(io, 0, sizeof io); memset(wr, 0, sizeof wr);
    modMask = 0; geniBusy = false;
    unsigned seqIdx[16] = {};
    uint32_t seqVal[16] = {};
    unsigned seqN = 0;
    auto wrCtlTrack = [&](unsigned i, uint32_t v) {
      if (seqN < 16u) { seqIdx[seqN] = i; seqVal[seqN] = v; ++seqN; }
      ctl[i] = v; ++wr[i];
    };
    assert(muxPinsToQupSpi4Ops(rdCtl, rdIoGood, wrCtlTrack, wrIo, idleTrue, &modMask, &geniBusy));
    assert(!geniBusy && modMask == 0x1fu);
    // Exact ctl write order: [3:csInUp, 3:csOutHi, 0:wantSpi, 1:wantSpi, 2:wantSpi, 4:wantIrq, 3:wantSpi]
    assert(seqN == 7u);
    assert(seqIdx[0] == 3u && seqVal[0] == csInUp);
    assert(seqIdx[1] == 3u && seqVal[1] == csOutHi);
    assert(seqIdx[2] == 0u && seqVal[2] == wantSpi);
    assert(seqIdx[3] == 1u && seqVal[3] == wantSpi);
    assert(seqIdx[4] == 2u && seqVal[4] == wantSpi);
    assert(seqIdx[5] == 4u && seqVal[5] == wantIrq);
    assert(seqIdx[6] == 3u && seqVal[6] == wantSpi);
    assert(ctl[0] == wantSpi && ctl[1] == wantSpi && ctl[2] == wantSpi && ctl[3] == wantSpi && ctl[4] == wantIrq);
  }

  // 22. Timeout with S_ACTIVE in snap_status + cancel succeeds + post-status idle STILL latches wedged!
  {
    FakeGeni fgSAct{};
    fgSAct.qupVer = 0x40000000u;
    fgSAct.reg[GENI_FW_REVISION_RO / 4] = 0x00000102u;
    fgSAct.reg[SE_HW_PARAM_0 / 4] = (32u << 24) | (16u << 16);
    fgSAct.recoverFails = false;  // Cancel WILL succeed and clear GENI_STATUS_ACTIVE to 0!
    geni_spi spiSAct{};
    spiSAct.se = {&fgSAct, fakeRd, fakeWr, nullptr};
    spiSAct.wrapper = {&fgSAct, fakeQupRd, nullptr, nullptr};
    spiSAct.poll_only = 1;
    spiSAct.poll_limit = 4;
    assert(geni_spi_init(&spiSAct) == 0 && spiSAct.wedged == 0);
    assert(geni_spi_setup(&spiSAct, GENI_SPI_LOOP, 0) == 0);
    assert(geni_spi_set_clock(&spiSAct, 8000000u, 19200000u, 0) == 0);

    // Inject S_ACTIVE during the stalled transfer (will be captured in snap_status before cancel clears it)
    auto fakeWrInjectS = [](void *ctx, uint32_t off, uint32_t val) {
      auto *f = static_cast<FakeGeni *>(ctx);
      if (off >= 0x1000u) return;
      ++f->wrCount;
      if (off == SE_GENI_M_IRQ_CLEAR) { f->reg[SE_GENI_M_IRQ_STATUS / 4] &= ~val; return; }
      if (off == SE_GENI_M_CMD0) {
        f->reg[off / 4] = val;
        f->reg[SE_GENI_STATUS / 4] |= GENI_STATUS_M_ACTIVE | GENI_STATUS_S_ACTIVE;
        return;
      }
      if (off == SE_GENI_M_CMD_CTRL_REG && (val & (GENI_M_CMD_CANCEL | GENI_M_CMD_ABORT))) {
        f->reg[SE_GENI_M_IRQ_STATUS / 4] |= GENI_M_CMD_CANCEL_DONE;
        f->reg[SE_GENI_STATUS / 4] = 0u;  // Idle after cancel!
        return;
      }
      f->reg[off / 4] = val;
    };
    spiSAct.se.wr = fakeWrInjectS;
    assert(geni_spi_transfer(&spiSAct, tx, rx, sizeof tx, 0) == GENI_ERR_IO);
    assert((spiSAct.snap_status & GENI_STATUS_S_ACTIVE) != 0u);
    assert(spiSAct.snap_post_status == 0u);  // Cancel succeeded and status returned idle
    assert(spiSAct.wedged == 1);             // MUST STILL latch wedged because snap_status had S_ACTIVE!
    const unsigned wrAfter = fgSAct.wrCount;
    assert(geni_spi_quiesce(&spiSAct) == GENI_ERR_IO);
    assert(fgSAct.wrCount == wrAfter);       // Zero GENI writes after wedge
    assert(!canFallbackToGpio(true, false, spiSAct.wedged != 0, true, false));
  }

  // 23. Pre-transfer active detection (snap_valid == 0, wedged == 1) performs ZERO GENI writes and
  //     promotes to permanent active latch even without a snapshot.
  {
    FakeGeni fgPre{};
    fgPre.qupVer = 0x40000000u;
    fgPre.reg[GENI_FW_REVISION_RO / 4] = 0x00000102u;
    fgPre.reg[SE_HW_PARAM_0 / 4] = (32u << 24) | (16u << 16);
    geni_spi spiPre{};
    spiPre.se = {&fgPre, fakeRd, fakeWr, nullptr};
    spiPre.wrapper = {&fgPre, fakeQupRd, nullptr, nullptr};
    spiPre.poll_only = 1;
    spiPre.poll_limit = 4;
    assert(geni_spi_init(&spiPre) == 0 && spiPre.wedged == 0);
    assert(geni_spi_setup(&spiPre, 0, 0) == 0);
    assert(geni_spi_set_clock(&spiPre, 8000000u, 19200000u, 0) == 0);
    // Foreign activity appears right before transfer starts
    fgPre.reg[SE_GENI_STATUS / 4] = GENI_STATUS_M_ACTIVE;
    const unsigned wrBefore = fgPre.wrCount;
    assert(geni_spi_transfer(&spiPre, tx, rx, sizeof tx, 0) == GENI_ERR_IO);
    assert(spiPre.wedged == 1 && spiPre.snap_valid == 0);
    assert(fgPre.wrCount == wrBefore);  // Zero writes to active GENI!
    const BusCleanupPlan cp = planBusCleanup(true, spiPre.wedged != 0, spiPre.wedged != 0, false, 0x1fu, true);
    assert(!cp.quiesceGeni && cp.parkPinMask == 0x1fu && !cp.releaseVote);
  }

  // 24. Strict NT36536 SRAM-only write allowlist (zero flash register writes permitted)
  {
    const uint8_t b5a = 0x5au, b69 = 0x69u, b56 = 0x56u, b01 = 0x01u, bBad = 0x02u;
    const uint8_t z6[6] = {}, nonZ6[6] = {1, 0, 0, 0, 0, 0};
    const uint8_t ae[2] = {0xaeu, 0x00u}, badCmd[2] = {0x7bu, 0x01u};
    const uint8_t b3[3] = {1, 2, 3}, b4[4] = {1, 2, 3, 4};

    // Allowed ILM / DLM SRAM boundaries
    assert(nt36536SramRangeAllowed(0x000000u, 0x01fc2cu));
    assert(nt36536SramRangeAllowed(0x02fc00u, 0x000400u));
    assert(nt36536SramRangeAllowed(0x100000u, 0x0158c0u));
    assert(nt36536SramRangeAllowed(0x1159c0u, 0x000100u));
    // Rejected non-SRAM / flash-bridge / wraparound ranges
    assert(!nt36536SramRangeAllowed(0x000000u, 0u));
    assert(!nt36536SramRangeAllowed(0x02fc00u, 0x000401u));  // crosses 0x030000
    assert(!nt36536SramRangeAllowed(0x03f000u, 1u));         // flash bridge
    assert(!nt36536SramRangeAllowed(0x12fc00u, 0x000401u));  // crosses 0x130000
    assert(!nt36536SramRangeAllowed(0x1f0000u, 16u));        // peripheral/flash space
    assert(!nt36536SramRangeAllowed(0xffffffffu, 4u));       // overflow wrap

    // Allowed exact SRAM-boot control registers & payloads
    assert(nt36536WriteAddrAllowed(kNvtEngRst, 1u, &b5a));
    assert(!nt36536WriteAddrAllowed(kNvtEngRst, 1u, &bBad));
    assert(nt36536WriteAddrAllowed(kNvtSwRstN8, 1u, &b69));
    assert(!nt36536WriteAddrAllowed(kNvtSwRstN8, 1u, &bBad));
    assert(nt36536WriteAddrAllowed(kNvtChipVerTrim, 6u, z6));
    assert(!nt36536WriteAddrAllowed(kNvtChipVerTrim, 6u, nonZ6));
    assert(nt36536WriteAddrAllowed(kNvtIlmDes, 3u, b3));
    assert(nt36536WriteAddrAllowed(kNvtIlmLen, 3u, b3));
    assert(nt36536WriteAddrAllowed(kNvtGIlmCrc, 4u, b4));
    assert(nt36536WriteAddrAllowed(kNvtDlmDes, 3u, b3));
    assert(nt36536WriteAddrAllowed(kNvtDlmLen, 3u, b3));
    assert(nt36536WriteAddrAllowed(kNvtGDlmCrc, 4u, b4));
    assert(nt36536WriteAddrAllowed(kNvtTxAutoCopyEn, 1u, &b56));
    assert(!nt36536WriteAddrAllowed(kNvtTxAutoCopyEn, 1u, &bBad));
    assert(nt36536WriteAddrAllowed(kNvtBootRdy, 1u, &b01));
    assert(!nt36536WriteAddrAllowed(kNvtBootRdy, 1u, &bBad));
    assert(nt36536WriteAddrAllowed(kNvtEventBuf + kNvtResetStateOff, 6u, z6));
    assert(!nt36536WriteAddrAllowed(kNvtEventBuf + kNvtResetStateOff, 6u, nonZ6));
    assert(nt36536WriteAddrAllowed(kNvtEventBuf + kNvtHostCmdOff, 2u, ae));
    assert(!nt36536WriteAddrAllowed(kNvtEventBuf + kNvtHostCmdOff, 2u, badCmd));

    // Disallowed flash / arbitrary registers MUST all fail closed
    assert(!nt36536WriteAddrAllowed(0x03f000u, 1u, &bBad));
    assert(!nt36536WriteAddrAllowed(0x03f004u, 4u, b4));
    assert(!nt36536WriteAddrAllowed(0x1f0000u, 1u, &bBad));
    assert(!nt36536WriteAddrAllowed(0x1fb12cu, 1u, &b01));  // ENB_CASC is read-only
    assert(!nt36536WriteAddrAllowed(0x1fb400u, 1u, &bBad));
    assert(!nt36536WriteAddrAllowed(kNvtEventBuf + kNvtFwInfoOff, 2u, ae));
  }

  // Helper to build a synthetic 253,952-byte cascade firmware matching Y700 CSOT 4-partition layout
  auto makeSyntheticFw = []() -> std::vector<uint8_t> {
    std::vector<uint8_t> fw(kNvtFwExpectedBytes, 0u);
    auto put32 = [&](size_t off, uint32_t v) {
      fw[off + 0] = uint8_t(v & 0xffu);
      fw[off + 1] = uint8_t((v >> 8) & 0xffu);
      fw[off + 2] = uint8_t((v >> 16) & 0xffu);
      fw[off + 3] = uint8_t((v >> 24) & 0xffu);
    };
    // Exact Y700 elden CSOT partition geometry:
    //   part 0 (ILM): bin 0x000250..0x01fe7c -> sram 0x000000..0x01fc2c (size_reg 0x01fc2b)
    //   part 1 (DLM): bin 0x022000..0x0378c0 -> sram 0x100000..0x1158c0 (size_reg 0x0158bf)
    //   part 2 (hdr0): bin 0x000000..0x000100 -> sram 0x1158c0..0x1159c0 (size_reg 0x0000ff)
    //   part 3 (hdr1): bin 0x000100..0x000200 -> sram 0x1159c0..0x115ac0 (size_reg 0x0000ff)
    put32(0x000, 0x00000250u); put32(0x004, 0x00000000u); put32(0x008, 0x0001fc2bu);
    put32(0x00c, 0x00022000u); put32(0x010, 0x00100000u); put32(0x014, 0x000158bfu);
    put32(0x018, 0xc9bbe411u); put32(0x01c, 0x47059e2fu);
    fw[0x020] = 0x03u;  // cascade bit (bit 1) set
    put32(0x0f0, 0x001158c0u); put32(0x0f4, 0x000000ffu); put32(0x0f8, 0x00000000u); put32(0x0fc, 0x90ca9805u);
    put32(0x1f0, 0x001159c0u); put32(0x1f4, 0x000000ffu); put32(0x1f8, 0x00000100u); put32(0x1fc, 0x8ccff7f5u);
    // Distinct non-zero marker bytes in ILM & DLM payloads for byte-exact upload verification
    for (size_t i = 0x250; i < 0x1fe7c; ++i) fw[i] = uint8_t((i * 13u + 7u) & 0xffu);
    for (size_t i = 0x22000; i < 0x378c0; ++i) fw[i] = uint8_t((i * 29u + 3u) & 0xffu);
    fw[kNvtFwExpectedBytes - 4096u] = 0x1au;
    fw[kNvtFwExpectedBytes - 4095u] = 0xe5u;
    fw[kNvtFwExpectedBytes - 3u] = 'N';
    fw[kNvtFwExpectedBytes - 2u] = 'V';
    fw[kNvtFwExpectedBytes - 1u] = 'T';
    return fw;
  };

  // 25. nvtParseFirmware: exact 4-partition cascade parsing + rejection of malformed/flash-targeting headers
  {
    std::vector<uint8_t> fw = makeSyntheticFw();
    NvtPartition parts[kNvtMaxPartitions] = {};
    unsigned numParts = 0;
    bool cascade = false;
    assert(nvtParseFirmware(fw.data(), uint32_t(fw.size()), parts, &numParts, &cascade));
    assert(cascade && numParts == 4u);
    assert(parts[0].binAddr == 0x250u && parts[0].sramAddr == 0x0u && parts[0].size == 0x1fc2bu && parts[0].crc == 0xc9bbe411u);
    assert(parts[1].binAddr == 0x22000u && parts[1].sramAddr == 0x100000u && parts[1].size == 0x158bfu && parts[1].crc == 0x47059e2fu);
    assert(parts[2].binAddr == 0x0u && parts[2].sramAddr == 0x1158c0u && parts[2].size == 0xffu);
    assert(parts[3].binAddr == 0x100u && parts[3].sramAddr == 0x1159c0u && parts[3].size == 0xffu);

    // Bad trailer magic rejected
    auto badMagic = fw;
    badMagic.back() = 'X';
    assert(!nvtParseFirmware(badMagic.data(), uint32_t(badMagic.size()), parts, &numParts, &cascade));

    // Bad version complement rejected
    auto badVer = fw;
    badVer[badVer.size() - 4095u] ^= 1u;
    assert(!nvtParseFirmware(badVer.data(), uint32_t(badVer.size()), parts, &numParts, &cascade));

    // Malicious partition targeting SPI-flash bridge (0x03f000) or peripheral reg (0x1f0000) MUST be rejected!
    auto badFlashPart = fw;
    badFlashPart[0x0f0] = 0x00u; badFlashPart[0x0f1] = 0xf0u; badFlashPart[0x0f2] = 0x03u; badFlashPart[0x0f3] = 0x00u;
    assert(!nvtParseFirmware(badFlashPart.data(), uint32_t(badFlashPart.size()), parts, &numParts, &cascade));

    auto badPeriPart = fw;
    badPeriPart[0x0f0] = 0x00u; badPeriPart[0x0f1] = 0x00u; badPeriPart[0x0f2] = 0x1fu; badPeriPart[0x0f3] = 0x00u;
    assert(!nvtParseFirmware(badPeriPart.data(), uint32_t(badPeriPart.size()), parts, &numParts, &cascade));
  }

  // 26. nt36536UploadSramOps: full happy-path cascade SRAM upload, byte-exact ILM/DLM reconstruction & FW_INFO verify
  {
    const std::vector<uint8_t> fw = makeSyntheticFw();
    std::vector<uint8_t> ilm(0x30000u, 0u);
    std::vector<uint8_t> dlm(0x30000u, 0u);
    std::vector<uint32_t> ctrlAddrs;
    unsigned autoCopyPolls = 0;
    unsigned resetPolls = 0;
    bool bootReadySeen = false;
    bool trimWritten = false;
    uint32_t ilmDes = 0, ilmLen = 0, ilmCrc = 0, dlmDes = 0, dlmLen = 0, dlmCrc = 0;

    auto wrFn = [&](uint32_t addr, const uint8_t *data, size_t len, bool selPage) -> int {
      assert(nt36536WriteAddrAllowed(addr, len, data));
      if (addr < kNvtIlmSramEnd) {
        assert(selPage);
        memcpy(ilm.data() + addr, data, len);
        return 0;
      }
      if (addr >= kNvtDlmSramBase && addr < kNvtDlmSramEnd) {
        assert(selPage);
        memcpy(dlm.data() + (addr - kNvtDlmSramBase), data, len);
        return 0;
      }
      ctrlAddrs.push_back(addr);
      if (addr == kNvtChipVerTrim) { trimWritten = true; }
      else if (addr == kNvtIlmDes) { ilmDes = data[0] | (uint32_t(data[1]) << 8) | (uint32_t(data[2]) << 16); }
      else if (addr == kNvtIlmLen) { ilmLen = data[0] | (uint32_t(data[1]) << 8) | (uint32_t(data[2]) << 16); }
      else if (addr == kNvtGIlmCrc) { ilmCrc = nvtGetLe32(data); }
      else if (addr == kNvtDlmDes) { dlmDes = data[0] | (uint32_t(data[1]) << 8) | (uint32_t(data[2]) << 16); }
      else if (addr == kNvtDlmLen) { dlmLen = data[0] | (uint32_t(data[1]) << 8) | (uint32_t(data[2]) << 16); }
      else if (addr == kNvtGDlmCrc) { dlmCrc = nvtGetLe32(data); }
      else if (addr == kNvtBootRdy) { bootReadySeen = (data[0] == 1u); }
      return 0;
    };
    auto rdFn = [&](uint32_t addr, uint8_t *out, size_t len, bool selPage) -> int {
      memset(out, 0, len);
      if (addr == kNvtChipVerTrim) {
        assert(trimWritten && !selPage && len == 6u);  // same-page read right after 6-zero write
        const uint8_t id[6] = {0x15u, 0x0eu, 0x00u, 0x23u, 0x65u, 0x03u};
        memcpy(out, id, 6u);
      } else if (addr == kNvtEnbCasc) {
        out[0] = 0x00u;
      } else if (addr == kNvtTxAutoCopyEn) {
        out[0] = (++autoCopyPolls >= 3u) ? 0x00u : 0x56u;
      } else if (addr == kNvtEventBuf + kNvtResetStateOff) {
        assert(bootReadySeen);
        out[0] = (++resetPolls >= 2u) ? 0xa0u : 0x00u;
      } else if (addr == kNvtEventBuf + kNvtFwInfoOff) {
        assert(len == 38u);
        out[0] = 0x1au; out[1] = 0xe5u;
        out[12] = 0xf1u; out[13] = 0x02u;
        out[34] = 0x97u; out[35] = 0x60u;
      }
      return 0;
    };

    const NvtUploadResult ur = nt36536UploadSramOps(
        fw.data(), uint32_t(fw.size()), wrFn, rdFn, [](unsigned) {}, []() { return false; });
    assert(ur.ok && strcmp(ur.stage, "ok") == 0 && ur.lastRc == 0);
    assert(ur.numParts == 4u && ur.totalBytes == 218860u && ur.cascade);
    assert(ilmDes == 0u && ilmLen == 0x1fc2bu && ilmCrc == 0xc9bbe411u);
    assert(dlmDes == 0x100000u && dlmLen == 0x158bfu && dlmCrc == 0x47059e2fu);
    assert(ur.fwInfo.ok && ur.fwInfo.ver == 0x1au && ur.fwInfo.pid == kNvtExpectedPid && ur.fwInfo.wide);
    // Exact control register order: ENG_RST -> SW_RST1 -> TRIM -> SW_RST2 -> 6 CRC regs -> AUTO_COPY -> RST_CLR -> HOST_CMD -> BOOT_RDY
    const uint32_t wantCtrl[] = {
        kNvtEngRst, kNvtSwRstN8, kNvtChipVerTrim, kNvtSwRstN8,
        kNvtIlmDes, kNvtIlmLen, kNvtGIlmCrc, kNvtDlmDes, kNvtDlmLen, kNvtGDlmCrc,
        kNvtTxAutoCopyEn, kNvtEventBuf + kNvtResetStateOff, kNvtEventBuf + kNvtHostCmdOff, kNvtBootRdy,
    };
    assert(ctrlAddrs.size() == sizeof(wantCtrl) / sizeof(wantCtrl[0]));
    for (size_t i = 0; i < ctrlAddrs.size(); ++i) assert(ctrlAddrs[i] == wantCtrl[i]);
    // Byte-for-byte SRAM verification of all 4 partitions
    assert(memcmp(ilm.data(), fw.data() + 0x250, 0x1fc2cu) == 0);
    assert(memcmp(dlm.data(), fw.data() + 0x22000, 0x158c0u) == 0);
    assert(memcmp(dlm.data() + 0x158c0, fw.data() + 0x0, 0x100u) == 0);
    assert(memcmp(dlm.data() + 0x159c0, fw.data() + 0x100, 0x100u) == 0);
  }

  // 27. nt36536UploadSramOps failure & cancellation paths (no BOOT_RDY on abort/timeout/mismatch)
  {
    const std::vector<uint8_t> fw = makeSyntheticFw();
    // (a) TRIM_ID mismatch aborts before CRC banks or SRAM writes
    bool touchedSramOrBoot = false;
    auto wrTrack = [&](uint32_t addr, const uint8_t *, size_t, bool) -> int {
      if (addr < kNvtIlmSramEnd || (addr >= kNvtDlmSramBase && addr < kNvtDlmSramEnd) ||
          addr == kNvtIlmDes || addr == kNvtBootRdy) {
        touchedSramOrBoot = true;
      }
      return 0;
    };
    auto rdBadTrim = [&](uint32_t addr, uint8_t *out, size_t len, bool) -> int {
      memset(out, 0xff, len);
      (void)addr;
      return 0;
    };
    const NvtUploadResult rTrim = nt36536UploadSramOps(
        fw.data(), uint32_t(fw.size()), wrTrack, rdBadTrim, [](unsigned) {}, []() { return false; });
    assert(!rTrim.ok && strcmp(rTrim.stage, "trim_id") == 0 && !touchedSramOrBoot);

    // (b) Cancellation mid-SRAM upload stops immediately without writing BOOT_RDY
    unsigned sramWrites = 0;
    bool sawBootRdy = false;
    auto wrCancel = [&](uint32_t addr, const uint8_t *, size_t, bool) -> int {
      if (addr < kNvtIlmSramEnd) ++sramWrites;
      if (addr == kNvtBootRdy) sawBootRdy = true;
      return 0;
    };
    auto rdGoodTrim = [&](uint32_t addr, uint8_t *out, size_t len, bool) -> int {
      memset(out, 0, len);
      if (addr == kNvtChipVerTrim) {
        const uint8_t id[6] = {0x15u, 0x0eu, 0x00u, 0x23u, 0x65u, 0x03u};
        memcpy(out, id, 6u);
      }
      return 0;
    };
    const NvtUploadResult rCancel = nt36536UploadSramOps(
        fw.data(), uint32_t(fw.size()), wrCancel, rdGoodTrim, [](unsigned) {},
        [&]() { return sramWrites >= 5u; });
    assert(!rCancel.ok && strcmp(rCancel.stage, "cancelled") == 0 && sramWrites == 5u && !sawBootRdy);

    // (c) Cascade auto-copy timeout aborts before BOOT_RDY
    sawBootRdy = false;
    auto rdAutoTimeout = [&](uint32_t addr, uint8_t *out, size_t len, bool) -> int {
      memset(out, 0, len);
      if (addr == kNvtChipVerTrim) {
        const uint8_t id[6] = {0x15u, 0x0eu, 0x00u, 0x23u, 0x65u, 0x03u};
        memcpy(out, id, 6u);
      } else if (addr == kNvtTxAutoCopyEn) {
        out[0] = 0x56u;  // never clears to 0
      }
      return 0;
    };
    const NvtUploadResult rAuto = nt36536UploadSramOps(
        fw.data(), uint32_t(fw.size()), wrCancel, rdAutoTimeout, [](unsigned) {}, []() { return false; });
    assert(!rAuto.ok && strcmp(rAuto.stage, "auto_copy_wait") == 0 && !sawBootRdy);

    // (d) Post-boot bad FW_INFO checksum fails cleanly (after BOOT_RDY + RESET_STATE)
    sawBootRdy = false;
    auto rdBadFwInfo = [&](uint32_t addr, uint8_t *out, size_t len, bool) -> int {
      memset(out, 0, len);
      if (addr == kNvtChipVerTrim) {
        const uint8_t id[6] = {0x15u, 0x0eu, 0x00u, 0x23u, 0x65u, 0x03u};
        memcpy(out, id, 6u);
      } else if (addr == kNvtEventBuf + kNvtResetStateOff) {
        out[0] = 0xa0u;
      } else if (addr == kNvtEventBuf + kNvtFwInfoOff) {
        out[0] = 0x1au; out[1] = 0x00u;  // invalid complement
        out[12] = 0xf1u;
        out[34] = 0x97u; out[35] = 0x60u;
      }
      return 0;
    };
    const NvtUploadResult rBadInfo = nt36536UploadSramOps(
        fw.data(), uint32_t(fw.size()), wrCancel, rdBadFwInfo, [](unsigned) {}, []() { return false; });
    assert(!rBadInfo.ok && strcmp(rBadInfo.stage, "fw_info_chk") == 0 && !rBadInfo.fwInfo.sumOk && sawBootRdy);

    // (e) Late cancellation boundaries: right after final SRAM chunk, right after auto_copy completion,
    //     after RESET_STATE clear, and after HOST_CMD 0xae — NONE may assert BOOT_RDY!
    {
      // Boundary 1: cancel right after final SRAM chunk (total 218,860 bytes written)
      size_t sramBytes = 0;
      bool bootRdy = false;
      auto wrLate1 = [&](uint32_t addr, const uint8_t *, size_t len, bool) -> int {
        if (addr < kNvtIlmSramEnd || (addr >= kNvtDlmSramBase && addr < kNvtDlmSramEnd)) sramBytes += len;
        if (addr == kNvtBootRdy) bootRdy = true;
        return 0;
      };
      const NvtUploadResult r1 = nt36536UploadSramOps(
          fw.data(), uint32_t(fw.size()), wrLate1, rdGoodTrim, [](unsigned) {},
          [&]() { return sramBytes >= 218860u; });
      assert(!r1.ok && strcmp(r1.stage, "cancelled") == 0 && !bootRdy);

      // Boundary 2: cancel immediately after final successful auto_copy poll read (val==0)
      bool autoDone = false;
      bootRdy = false;
      auto rdAutoOnce = [&](uint32_t addr, uint8_t *out, size_t len, bool) -> int {
        memset(out, 0, len);
        if (addr == kNvtChipVerTrim) {
          const uint8_t id[6] = {0x15u, 0x0eu, 0x00u, 0x23u, 0x65u, 0x03u};
          memcpy(out, id, 6u);
        } else if (addr == kNvtTxAutoCopyEn) {
          out[0] = 0x00u;
          autoDone = true;
        }
        return 0;
      };
      const NvtUploadResult r2 = nt36536UploadSramOps(
          fw.data(), uint32_t(fw.size()), wrLate1, rdAutoOnce, [](unsigned) {},
          [&]() { return autoDone; });
      assert(!r2.ok && strcmp(r2.stage, "cancelled") == 0 && !bootRdy);

      // Boundary 3: cancel immediately after RESET_STATE clear (before HOST_CMD 0xae and BOOT_RDY)
      bool resetCleared = false;
      bool hostCmdSent = false;
      bootRdy = false;
      auto wrLate3 = [&](uint32_t addr, const uint8_t *, size_t, bool) -> int {
        if (addr == kNvtEventBuf + kNvtResetStateOff) resetCleared = true;
        if (addr == kNvtEventBuf + kNvtHostCmdOff) hostCmdSent = true;
        if (addr == kNvtBootRdy) bootRdy = true;
        return 0;
      };
      const NvtUploadResult r3 = nt36536UploadSramOps(
          fw.data(), uint32_t(fw.size()), wrLate3, rdGoodTrim, [](unsigned) {},
          [&]() { return resetCleared; });
      assert(!r3.ok && strcmp(r3.stage, "cancelled") == 0 && resetCleared && !hostCmdSent && !bootRdy);

      // Boundary 4: cancel right after HOST_CMD 0xae (immediately before BOOT_RDY)
      resetCleared = false;
      hostCmdSent = false;
      bootRdy = false;
      const NvtUploadResult r4 = nt36536UploadSramOps(
          fw.data(), uint32_t(fw.size()), wrLate3, rdGoodTrim, [](unsigned) {},
          [&]() { return hostCmdSent; });
      assert(!r4.ok && strcmp(r4.stage, "cancelled") == 0 && resetCleared && hostCmdSent && !bootRdy);
    }

    // (f) Transport read errors propagate immediately at casc_rd, auto_copy_rd, and reset_rd
    {
      auto makeErrRd = [](uint32_t failAddr, int failRc, unsigned *pollCount) {
        return [=](uint32_t addr, uint8_t *out, size_t len, bool) -> int {
          memset(out, 0, len);
          if (addr == failAddr) {
            if (pollCount) ++(*pollCount);
            return failRc;
          }
          if (addr == kNvtChipVerTrim) {
            const uint8_t id[6] = {0x15u, 0x0eu, 0x00u, 0x23u, 0x65u, 0x03u};
            memcpy(out, id, 6u);
          }
          return 0;
        };
      };
      unsigned polls = 0;
      sawBootRdy = false;
      const NvtUploadResult rCasc = nt36536UploadSramOps(
          fw.data(), uint32_t(fw.size()), wrCancel, makeErrRd(kNvtEnbCasc, -5, &polls),
          [](unsigned) {}, []() { return false; });
      assert(!rCasc.ok && strcmp(rCasc.stage, "casc_rd") == 0 && rCasc.lastRc == -5 && polls == 1u && !sawBootRdy);

      polls = 0;
      sawBootRdy = false;
      const NvtUploadResult rAutoErr = nt36536UploadSramOps(
          fw.data(), uint32_t(fw.size()), wrCancel, makeErrRd(kNvtTxAutoCopyEn, -110, &polls),
          [](unsigned) {}, []() { return false; });
      assert(!rAutoErr.ok && strcmp(rAutoErr.stage, "auto_copy_rd") == 0 && rAutoErr.lastRc == -110 && polls == 1u && !sawBootRdy);

      polls = 0;
      const NvtUploadResult rRstErr = nt36536UploadSramOps(
          fw.data(), uint32_t(fw.size()), wrCancel, makeErrRd(kNvtEventBuf + kNvtResetStateOff, -19, &polls),
          [](unsigned) {}, []() { return false; });
      assert(!rRstErr.ok && strcmp(rRstErr.stage, "reset_rd") == 0 && rRstErr.lastRc == -19 && polls == 1u);
    }
  }

  // 28. fifo_dis=1 fast-path decision (evaluateFifoDisabledFastPath):
  //     - requires bus=0, fifo_dis=1, SPI proto==1, and BOTH status reads idle
  //     - ANY active bit on preStatus OR recheckStatus (or prior active) returns AbortActive (even on bus=1/fifo_dis=0)
  //     - integrated with planBusCleanup: AbortActive performs zero GENI quiesce and never releases vote
  {
    assert(evaluateFifoDisabledFastPath(true, true, 1u, false, 0u, 0u, GENI_STATUS_ACTIVE) == FifoFastPathDecision::TakeGpio);
    assert(evaluateFifoDisabledFastPath(false, true, 1u, false, 0u, 0u, GENI_STATUS_ACTIVE) == FifoFastPathDecision::ProceedGeni);
    assert(evaluateFifoDisabledFastPath(true, false, 1u, false, 0u, 0u, GENI_STATUS_ACTIVE) == FifoFastPathDecision::ProceedGeni);
    assert(evaluateFifoDisabledFastPath(true, true, 2u, false, 0u, 0u, GENI_STATUS_ACTIVE) == FifoFastPathDecision::ProceedGeni);  // non-SPI proto
    // Idle -> active on recheck MUST return AbortActive (never ProceedGeni!)
    assert(evaluateFifoDisabledFastPath(true, true, 1u, false, 0u, GENI_STATUS_M_ACTIVE, GENI_STATUS_ACTIVE) == FifoFastPathDecision::AbortActive);
    assert(evaluateFifoDisabledFastPath(false, false, 1u, false, 0u, GENI_STATUS_S_ACTIVE, GENI_STATUS_ACTIVE) == FifoFastPathDecision::AbortActive);
    // Active -> idle on recheck STILL returns AbortActive!
    assert(evaluateFifoDisabledFastPath(true, true, 1u, false, GENI_STATUS_S_ACTIVE, 0u, GENI_STATUS_ACTIVE) == FifoFastPathDecision::AbortActive);
    // Prior active observation ALWAYS returns AbortActive
    assert(evaluateFifoDisabledFastPath(true, true, 1u, true, 0u, 0u, GENI_STATUS_ACTIVE) == FifoFastPathDecision::AbortActive);
    // Post-mux active observation after fast-path mux: cleanup parks pins, zero GENI writes, keeps vote
    const BusCleanupPlan cp = planBusCleanup(false, true, true, false, 0x1fu, true);
    assert(!cp.quiesceGeni && cp.parkPinMask == 0x1fu && !cp.releaseVote);
  }

  // 29. nt36536ParseFwInfo checksum, PID (0x6097), AND 16-bit protocol (0xf1) verification
  {
    uint8_t info[38] = {};
    info[0] = 0x1au; info[1] = 0xe5u; info[12] = 0xf1u; info[13] = 0x03u;
    info[34] = 0x97u; info[35] = 0x60u;
    const NvtFwInfo ok = nt36536ParseFwInfo(info);
    assert(ok.ok && ok.sumOk && ok.pidOk && ok.wide && ok.ver == 0x1au && ok.sub == 0x03u && ok.pid == 0x6097u);

    // Non-0xf1 protocol MUST fail ok even when checksum & PID match (nt36536DecodeFrame requires 16-bit 0xf1)
    uint8_t badProtoInfo[38] = {};
    memcpy(badProtoInfo, info, sizeof info);
    badProtoInfo[12] = 0xf0u;
    const NvtFwInfo badProto = nt36536ParseFwInfo(badProtoInfo);
    assert(!badProto.ok && badProto.sumOk && badProto.pidOk && !badProto.wide);

    info[35] = 0x61u;
    const NvtFwInfo badPid = nt36536ParseFwInfo(info);
    assert(!badPid.ok && badPid.sumOk && !badPid.pidOk && badPid.wide);
  }

  // 30. K5f GPIO162 TLMM falling-edge latch (arm/take/disarm + fail-closed if GIC/PDC active,
  //     including concurrent external enable racing between INTR_CFG write and readback)
  {
    uint32_t intrCfg = 0x00000004u;  // level-detect default, INTR_EN=0, WAKE_EN=0
    uint32_t intrSt  = 1u;           // pre-existing stale bit
    uint32_t saved   = 0u;
    assert(armTouchIrqEdgeLatchOps(
        [&]() { return intrCfg; },
        [&](uint32_t v) { intrCfg = v; },
        [&](uint32_t v) { intrSt = v; },
        &saved) == IrqArmStatus::Armed);
    assert(saved == 0x00000004u);
    assert((intrCfg & kIrqIntrEventMask) == kIrqIntrEventCfg);
    assert((intrCfg & kIrqIntrExternalMask) == 0u);  // INTR_EN=0, WAKE_EN=0 strictly preserved
    assert(intrSt == 0u);                            // spurious latch cleared on arm
    assert(takeTouchIrqEdgeOps([&]() { return intrCfg; }, [&]() { return intrSt; }, [&](uint32_t v) { intrSt = v; }) == 0);
    // Hardware latches a falling edge -> take returns 1 and clears INTR_STATUS BEFORE SPI read
    intrSt = 1u;
    assert(takeTouchIrqEdgeOps([&]() { return intrCfg; }, [&]() { return intrSt; }, [&](uint32_t v) { intrSt = v; }) == 1);
    assert(intrSt == 0u);
    // External code modifies INTR_CFG -> take returns -1 (fail-closed ownership conflict)
    intrCfg |= kIrqIntrEnable;
    assert(takeTouchIrqEdgeOps([&]() { return intrCfg; }, [&]() { return intrSt; }, [&](uint32_t v) { intrSt = v; }) == -1);
    unsigned disarmWrs = 0;
    assert(!disarmTouchIrqEdgeLatchOps(
        [&]() { return intrCfg; },
        [&](uint32_t v) { ++disarmWrs; intrCfg = v; },
        [&](uint32_t v) { ++disarmWrs; intrSt = v; }, saved));
    assert(disarmWrs == 0u);  // Zero INTR_CFG/INTR_STATUS writes while external routing is active!
    // External code modifies event bits even without INTR_EN/WAKE_EN -> disarm refuses with ZERO writes!
    uint32_t alteredEventCfg = (intrCfg & ~kIrqIntrExternalMask & ~kIrqIntrEventMask) | 0x0cu;
    unsigned altWrs = 0;
    assert(!disarmTouchIrqEdgeLatchOps(
        [&]() { return alteredEventCfg; },
        [&](uint32_t v) { ++altWrs; alteredEventCfg = v; },
        [&](uint32_t) { ++altWrs; }, saved));
    assert(altWrs == 0u);
    // On IRQ ownership conflict, filterParkPinMask excludes GPIO162 (bit 4) so cleanup writes ZERO to GPIO162!
    assert(filterParkPinMask(0x1fu, false) == 0x1fu);
    assert(filterParkPinMask(0x1fu, true) == 0x0fu);
    unsigned pin4Wrs = 0;
    parkModifiedPinsOps(
        filterParkPinMask(0x1fu, true),
        [](unsigned) -> uint32_t { return tlmmCtl(1, 0, 6, false); },
        [](unsigned) -> uint32_t { return 1u; },
        [&](unsigned i, uint32_t) { if (i == 4u) ++pin4Wrs; },
        [&](unsigned i, uint32_t) { if (i == 4u) ++pin4Wrs; });
    assert(pin4Wrs == 0u);
    // Once external routing clears and event bits still match kIrqIntrEventCfg, cleanup disarm restores cleanly
    intrCfg &= ~kIrqIntrExternalMask;
    intrSt = 1u;
    assert(disarmTouchIrqEdgeLatchOps([&]() { return intrCfg; }, [&](uint32_t v) { intrCfg = v; }, [&](uint32_t v) { intrSt = v; }, saved));
    assert((intrCfg & kIrqIntrEventMask) == saved && intrSt == 0u);
    // Pre-existing external ownership at startup across init -> mux gate -> cleanup: ZERO GPIO162 writes!
    {
      const uint32_t preExtCfg = kIrqIntrEnable | 0x04u;
      assert(hasExternalTouchIrqOwner(preExtCfg));
      assert(!hasExternalTouchIrqOwner(0x04u));
      uint8_t modMask = 0u;
      bool irqConflict = false;
      unsigned gpio162Wrs = 0u;
      if (hasExternalTouchIrqOwner(preExtCfg)) {
        irqConflict = true;
      } else {
        (void)muxPinsToGpioSpiOps(
            [](unsigned) { return 0u; }, [](unsigned) { return 1u; },
            [&](unsigned i, uint32_t) { if (i == 4u) ++gpio162Wrs; },
            [&](unsigned i, uint32_t) { if (i == 4u) ++gpio162Wrs; },
            &modMask);
      }
      const uint8_t effMask = filterParkPinMask(modMask, irqConflict);
      parkModifiedPinsOps(
          effMask,
          [](unsigned) { return tlmmCtl(1, 0, 6, false); },
          [](unsigned) { return 1u; },
          [&](unsigned i, uint32_t) { if (i == 4u) ++gpio162Wrs; },
          [&](unsigned i, uint32_t) { if (i == 4u) ++gpio162Wrs; });
      assert(irqConflict && modMask == 0u && effMask == 0u && gpio162Wrs == 0u);
    }
    // Pre-existing external INTR_EN or WAKE_EN -> arm refuses with ExternalConflict & ZERO writes
    uint32_t extCfg = kIrqIntrWakeEn | 0x4u;
    unsigned wrs = 0;
    assert(armTouchIrqEdgeLatchOps(
        [&]() { return extCfg; }, [&](uint32_t) { ++wrs; }, [&](uint32_t) { ++wrs; }, &saved) == IrqArmStatus::ExternalConflict);
    assert(wrs == 0u);
    // Concurrent external enable racing between write and readback -> ExternalConflict with ZERO rollback write!
    uint32_t raceCfg = 0x00000004u;
    unsigned raceCfgWrs = 0, raceStWrs = 0;
    assert(armTouchIrqEdgeLatchOps(
        [&]() { return raceCfg; },
        [&](uint32_t v) {
          ++raceCfgWrs;
          raceCfg = v | kIrqIntrEnable;  // external owner turns on INTR_EN concurrently!
        },
        [&](uint32_t) { ++raceStWrs; },
        &saved) == IrqArmStatus::ExternalConflict);
    assert(raceCfgWrs == 1u && raceStWrs == 0u);  // NO rollback overwrite after external enable!
    // Unwritable register (no external owner) -> rolls back and returns Unavailable
    uint32_t roCfg = 0x00000004u;
    unsigned roWrs = 0;
    assert(armTouchIrqEdgeLatchOps(
        [&]() { return roCfg; },
        [&](uint32_t) { ++roWrs; },
        [&](uint32_t) {},
        &saved) == IrqArmStatus::Unavailable);
    assert(roWrs == 2u);
  }

  // 31. K5f TouchRateStats (idle-gap immune!) & nt36536ApplyFlip & plain-mode click/drag on 1904x3040
  {
    TouchRateStats st{};
    st.reset();
    // Idle zero-contact frames (e.g. periodic polling before any touch) MUST NOT start window or count!
    for (unsigned i = 0; i < 50u; ++i) {
      st.recordIfActive(false, 0u, 800ULL, 1000ULL + i * 8ULL);
    }
    assert(st.packets == 0u && st.windowStartMs == 0ULL);
    // Real touch interaction starts at t=60000 ms (119 active frames + 1 terminal lift frame = 120 pkts)
    for (unsigned i = 0; i < 119u; ++i) {
      st.recordIfActive(i > 0u, 1u, 800ULL + (i % 3u) * 100ULL, 60000ULL + i * 8ULL);
    }
    st.recordIfActive(true, 0u, 1000ULL, 60000ULL + 119u * 8ULL);  // terminal lift frame included!
    assert(st.windowStartMs == 60000ULL);
    assert(st.packets == 120u && st.minUs == 800ULL && st.maxUs == 1000ULL && st.avgUs() == 900ULL);
    const uint32_t pps = st.packetsPerSec(61000ULL);  // 120 pkts over 1000 ms active window = 120 pps!
    assert(pps == 120u);

    int32_t fx = 100, fy = 200;
    nt36536ApplyFlip(fx, fy, 0u);
    assert(fx == 100 && fy == 200);
    nt36536ApplyFlip(fx, fy, 1u);
    assert(fx == (kPanelW - 1 - 100) && fy == 200);
    nt36536ApplyFlip(fx, fy, 2u);
    assert(fx == (kPanelW - 1 - 100) && fy == (kPanelH - 1 - 200));

    // Plain mode (y700-touch-gestures=0 default): immediate move+press on landing, drag on move, release on lift
    pianotouch::Gesture pg;
    pianotouch::GestureConfig pcfg;
    pcfg.gestures = false;
    pianotouch::gestureReset(pg, pcfg);
    pianotouch::GestureOut pout;
    pianotouch::GestureContact pc1{1, false, 952, 1520, 1};
    pianotouch::gestureUpdate(pg, &pc1, 1, 100, pout);
    assert(pout.n == 2u);
    assert(pout.r[0].buttons == 0 && pout.r[0].x == 952 && pout.r[0].y == 1520);
    assert(pout.r[1].buttons == pianotouch::kButtonLeft && pout.r[1].x == 952 && pout.r[1].y == 1520);
    uint8_t wire[pianotouch::kMaxReportBytes] = {};
    assert(pianotouch::pointerReport(pout.r[1], kPanelW, kPanelH, false, wire) == pianotouch::kPointerBytes);
    const uint16_t wx = uint16_t(wire[1] | (uint16_t(wire[2]) << 8));
    const uint16_t wy = uint16_t(wire[3] | (uint16_t(wire[4]) << 8));
    assert(wire[0] == 1u && wx >= 16300u && wx <= 16500u && wy >= 16300u && wy <= 16500u);
    pianotouch::GestureContact pc2{1, false, 1100, 1800, 2};
    pianotouch::gestureUpdate(pg, &pc2, 1, 108, pout);
    assert(pout.n == 1u && pout.r[0].buttons == pianotouch::kButtonLeft && pout.r[0].x == 1100 && pout.r[0].y == 1800);
    pianotouch::gestureUpdate(pg, nullptr, 0, 116, pout);
    assert(pout.n == 1u && pout.r[0].buttons == 0 && pout.r[0].x == 1100 && pout.r[0].y == 1800);
  }

  // 32. K5c P1-A: ensureCsHighBeforeGeniOps isolates CS as GPIO output HIGH even if pin was
  //     physically HIGH under QUP mux (func=1); 0 writes ONLY when already csOutHi + physical HIGH;
  //     muxPinsToQupSpi4Ops rejects post-handoff CS LOW.
  {
    const uint32_t csOutHi = tlmmCtl(1, 0, 6, true);
    const uint32_t wantSpi = tlmmCtl(0, 1, 6, false);

    // Already GPIO output HIGH + physical HIGH -> 0 writes!
    uint32_t ctl[5] = {0, 0, 0, csOutHi, 0}, io[5] = {0, 0, 0, 3u, 0};
    uint8_t mask = 0;
    unsigned wrs = 0;
    assert(ensureCsHighBeforeGeniOps(
        [&](unsigned i) { return ctl[i]; }, [&](unsigned i) { return io[i]; },
        [&](unsigned i, uint32_t v) { ++wrs; ctl[i] = v; },
        [&](unsigned i, uint32_t v) { ++wrs; io[i] = v; }, &mask));
    assert(wrs == 0u && mask == 0u);

    // Physically HIGH, BUT muxed to QUP (func=1) -> MUST switch to GPIO output HIGH before GENI init/loopback!
    ctl[3] = wantSpi;
    io[3] = 1u;
    assert(ensureCsHighBeforeGeniOps(
        [&](unsigned i) { return ctl[i]; }, [&](unsigned i) { return io[i]; },
        [&](unsigned i, uint32_t v) { ++wrs; ctl[i] = v; if (i == 3u && (v & (1u << 9))) io[3] |= 1u; },
        [&](unsigned i, uint32_t v) { ++wrs; io[i] = (io[i] & ~2u) | (v & 2u); }, &mask));
    assert(wrs > 0u && mask == uint8_t(1u << 3) && (ctl[3] & 0x3ffu) == csOutHi && (io[3] & 1u) != 0u);

    // CS drops LOW when handed to QUP -> muxPinsToQupSpi4Ops rejects!
    uint32_t qctl[5] = {}, qio[5] = {};
    uint8_t qmask = 0;
    bool qbusy = false;
    const bool qok = muxPinsToQupSpi4Ops(
        [&](unsigned i) { return qctl[i]; },
        [&](unsigned i) { return qio[i]; },
        [&](unsigned i, uint32_t v) {
          qctl[i] = v;
          if (i == 3u) qio[3] = (v == wantSpi) ? 0u : ((v & (1u << 9)) ? 3u : 0u);
        },
        [&](unsigned i, uint32_t v) { qio[i] = (qio[i] & ~2u) | (v & 2u); },
        []() { return true; }, &qmask, &qbusy);
    assert(!qok && !qbusy);
  }

  // 33. K5c P1-B: parkModifiedPinsOps verifies CS Hi-Z pull-up + physical HIGH (with active-HIGH
  //     assist if slow pull-up, and returns false if CS stays stuck LOW).
  {
    uint32_t ctl[5] = {}, io[5] = {};
    bool assisted = false;
    const uint32_t csOutHi = tlmmCtl(1, 0, 6, true);
    const bool okAssist = parkModifiedPinsOps(
        0x1fu,
        [&](unsigned i) { return ctl[i]; },
        [&](unsigned i) { return io[i]; },
        [&](unsigned i, uint32_t v) {
          ctl[i] = v;
          if (i == 3u && v == csOutHi) {
            assisted = true;
            io[3] |= 1u;
          }
        },
        [&](unsigned i, uint32_t v) { io[i] = (io[i] & ~2u) | (v & 2u); });
    assert(okAssist && assisted && (ctl[3] & (1u << 9)) == 0u && (io[3] & 1u) != 0u);

    uint32_t sctl[5] = {}, sio[5] = {};
    const bool okStuck = parkModifiedPinsOps(
        uint8_t(1u << 3),
        [&](unsigned i) { return sctl[i]; },
        [&](unsigned i) { return sio[i]; },
        [&](unsigned i, uint32_t v) { sctl[i] = v; },
        [&](unsigned i, uint32_t v) { sio[i] = v & 2u; });
    assert(!okStuck && (sctl[3] & (1u << 9)) == 0u);
  }

  // 34. K5c P1-C: geni_spi_init latches wedged=1 BEFORE protocol/fifo/depth early returns when
  //     SE_GENI_STATUS is active; geni_spi_set_clock latches wedged=1 EVEN on invalid clock args!
  {
    FakeGeni fgActProto{};
    fgActProto.qupVer = 0x40000000u;
    fgActProto.reg[GENI_FW_REVISION_RO / 4] = 0x00000202u;  // non-SPI protocol=2!
    fgActProto.reg[GENI_IF_DISABLE_RO / 4]  = GENI_FIFO_IF_DISABLE;
    fgActProto.reg[SE_GENI_STATUS / 4]      = GENI_STATUS_S_ACTIVE;  // active!
    geni_spi spiAct{};
    spiAct.se = {&fgActProto, fakeRd, fakeWr, nullptr};
    spiAct.wrapper = {&fgActProto, fakeQupRd, nullptr, nullptr};
    assert(geni_spi_init(&spiAct) == GENI_ERR_IO);
    assert(spiAct.wedged == 1);
    assert(fgActProto.wrCount == 0u);

    FakeGeni fgClk{};
    fgClk.qupVer = 0x40000000u;
    fgClk.reg[GENI_FW_REVISION_RO / 4] = 0x00000102u;
    fgClk.reg[SE_HW_PARAM_0 / 4] = (32u << 24) | (16u << 16);
    geni_spi spiClk{};
    spiClk.se = {&fgClk, fakeRd, fakeWr, nullptr};
    spiClk.wrapper = {&fgClk, fakeQupRd, nullptr, nullptr};
    spiClk.poll_only = 1;
    assert(geni_spi_init(&spiClk) == 0 && spiClk.wedged == 0);
    fgClk.reg[SE_GENI_STATUS / 4] = GENI_STATUS_M_ACTIVE;
    const unsigned wrBefore = fgClk.wrCount;
    // Even with invalid speed_hz=0 / sclk_hz=0, active GENI MUST latch wedged=1 FIRST!
    assert(geni_spi_set_clock(&spiClk, 0u, 0u, 0u) == GENI_ERR_IO);
    assert(spiClk.wedged == 1 && fgClk.wrCount == wrBefore);
  }

  // 35. K5f geniFwProtocol() extraction (real tablet fw=0x00000102 -> proto=1) + NvtPageCache
  //     reuse and invalidation on non-event access / error / bad-checksum / cleanup.
  {
    assert(geniFwProtocol(0x00000102u) == 1u);
    assert(geniFwProtocol(0x00000202u) == 2u);
    assert(evaluateFifoDisabledFastPath(
        true, true, geniFwProtocol(0x00000102u), false, 0u, 0u, GENI_STATUS_ACTIVE) == FifoFastPathDecision::TakeGpio);

    NvtPageCache pc{};
    assert(pc.needsSelect(kNvtEventBuf));
    pc.markSelected(kNvtEventBuf);
    assert(!pc.needsSelect(kNvtEventBuf));
    assert(pc.needsSelect(kNvtChipVerTrim));  // different page
    pc.invalidate();
    assert(pc.needsSelect(kNvtEventBuf));
  }

  // 36. K5f HidButtonTracker: failed press leaves no stuck state; failed release retries 3x,
  //     latches releasePending on persistent failure, blocks new presses until release succeeds!
  {
    HidButtonTracker bt{};
    unsigned sleeps = 0;
    auto sleepCb = [&](unsigned ms) { sleeps += ms; };

    // (a) Press fails (e.g. alloc/handleReport failure) -> nothing stuck
    assert(!bt.sendTracked(1u, 100, 200, [](uint8_t, int32_t, int32_t) { return false; }, sleepCb));
    assert(bt.deliveredButtons == 0u && !bt.releasePending);

    // (b) Press succeeds -> release fails once, succeeds on retry #2
    assert(bt.sendTracked(1u, 100, 200, [](uint8_t, int32_t, int32_t) { return true; }, sleepCb));
    assert(bt.deliveredButtons == 1u && !bt.releasePending);
    unsigned relCalls = 0;
    assert(bt.sendTracked(0u, 100, 200, [&](uint8_t btn, int32_t, int32_t) {
      assert(btn == 0u);
      return ++relCalls == 2u;
    }, sleepCb));
    assert(bt.deliveredButtons == 0u && !bt.releasePending && relCalls == 2u && sleeps == 2u);

    // (c) Press succeeds -> all 3 release attempts fail -> releasePending=true;
    //     subsequent new press attempts flush pending release first and refuse press if still failing;
    //     next tick flushPendingRelease succeeds -> deliveredButtons=0, !releasePending!
    assert(bt.sendTracked(1u, 500, 600, [](uint8_t, int32_t, int32_t) { return true; }, sleepCb));
    unsigned failCalls = 0;
    assert(!bt.sendTracked(0u, 500, 600, [&](uint8_t btn, int32_t, int32_t) {
      assert(btn == 0u);
      ++failCalls;
      return false;
    }, sleepCb));
    assert(failCalls == 3u && bt.deliveredButtons == 1u && bt.releasePending);

    // Attempt new press while releasePending -> tries to flush release, never emits btn=1 while stuck
    bool sawPressWhilePending = false;
    assert(!bt.sendTracked(1u, 700, 800, [&](uint8_t btn, int32_t, int32_t) {
      if (btn != 0u) sawPressWhilePending = true;
      return false;
    }, sleepCb));
    assert(!sawPressWhilePending && bt.deliveredButtons == 1u && bt.releasePending);

    // Subsequent tick recovery succeeds -> clears stuck button
    bool flushedZero = false;
    assert(bt.flushPendingRelease([&](uint8_t btn, int32_t x, int32_t y) {
      flushedZero = (btn == 0u && x == 500 && y == 600);
      return true;
    }, sleepCb));
    assert(flushedZero && bt.deliveredButtons == 0u && !bt.releasePending);
  }


  // 37. K5h TouchPointer.h: the gestures' and the pointer's rotations kept apart.
  {
    const uint32_t rots[4] = {0u, 90u, 180u, 270u};
    const int32_t pts[6][2] = {{0, 0}, {kPanelW - 1, 0}, {0, kPanelH - 1}, {kPanelW - 1, kPanelH - 1}, {200, 240}, {1881, 2690}};
    for (uint32_t g : rots) {
      for (uint32_t r : rots) {
        for (const auto &q : pts) {
          const PatPoint gp = pat_rotate(g, q[0], q[1], kPanelW, kPanelH);
          const PatPoint want = pat_rotate(r, q[0], q[1], kPanelW, kPanelH);
          const PatPoint got = pointerFromGesture(PointerSpace{g, r}, gp.x, gp.y, kPanelW, kPanelH);
          assert(got.x == want.x && got.y == want.y && got.width == want.width && got.height == want.height);
        }
      }
      // equal rotations: the gesture's point unchanged, clamped to its desktop as tabletReport does (the old single rotation)
      const PatPoint d = pat_rotate(g, 0, 0, kPanelW, kPanelH);
      const PatPoint same = pointerFromGesture(PointerSpace{g, g}, d.width + 50, -7, kPanelW, kPanelH);
      assert(same.x == d.width - 1 && same.y == 0 && same.width == d.width && same.height == d.height);
    }
    // not a rotation counts as 0 on both sides
    const PatPoint bad = pointerFromGesture(PointerSpace{45u, 0u}, 100, 200, kPanelW, kPanelH);
    assert(bad.x == 100 && bad.y == 200 && bad.width == kPanelW && bad.height == kPanelH);

    // The 12-14 model (docs/status/k5h.md): macOS takes the report's X/Y as panel coordinates and rotates them with the display (CG 270,
    // the panel's right edge up). Normalized desktop position of a report = R270(report), R270(u, v) = (v, 1 - u) (TouchRotation.h).
    auto hid = [](const PatPoint &p, double &u, double &v) {
      uint8_t w[pianotouch::kTabletBytes] = {};
      pianotouch::tabletReport(1, p.x, p.y, p.width, p.height, w);
      u = double(uint16_t(w[1] | (uint16_t(w[2]) << 8))) / pianotouch::kHidMax;
      v = double(uint16_t(w[3] | (uint16_t(w[4]) << 8))) / pianotouch::kHidMax;
    };
    auto shown = [&](uint32_t pointerRot, int32_t px, int32_t py, double &du, double &dv) {
      const PatPoint gp = pat_rotate(270u, px, py, kPanelW, kPanelH);   // the gestures at the owner's 270
      double u, v;
      hid(pointerFromGesture(PointerSpace{270u, pointerRot}, gp.x, gp.y, kPanelW, kPanelH), u, v);
      du = v;
      dv = 1.0 - u;
    };
    // The physical top-left corner at 270 (right edge up) is panel (1903, 0); top-right is panel (1903, 3039) (the menu bar's right end,
    // m1's four taps at panel x 1864..1900, y ~2690). Pointer rotation 0: the pointer lands under the finger.
    double du, dv;
    shown(0u, kPanelW - 1, 0, du, dv);
    assert(du < 0.01 && dv < 0.01);
    shown(0u, kPanelW - 1, kPanelH - 1, du, dv);
    assert(du > 0.99 && dv < 0.01);
    shown(0u, 1881, 2690, du, dv);
    assert(du > 0.88 && du < 0.89 && dv < 0.02);
    // Rotated twice, the pointer lands at R_t(where the finger is): desk-wifi-join (pointer 270) a quarter turn one way (top-left ->
    // bottom-left), m1 (pointer 90) a quarter turn the other way (top-left -> top-right). Both wrong, as the owner saw.
    shown(270u, kPanelW - 1, 0, du, dv);
    assert(du < 0.01 && dv > 0.99);
    shown(90u, kPanelW - 1, 0, du, dv);
    assert(du > 0.99 && dv < 0.01);
    // The gestures still work in the owner's desktop: a finger moving up the rotated screen (panel x growing) is desktop y falling.
    const PatPoint a = pat_rotate(270u, 900, 1500, kPanelW, kPanelH), b = pat_rotate(270u, 1000, 1500, kPanelW, kPanelH);
    assert(b.y < a.y && b.x == a.x);
  }

  printf("ok   tests/touch_host.cpp: all 37 NT36536 + CBCR + cancel + rotation + adaptive-timeout + GPIO162 edge-latch + GeniSpi P1-A/B/C + HidButtonTracker + NvtPageCache + SRAM-upload + K5h pointer-space tests passed\n");
  return 0;
}
