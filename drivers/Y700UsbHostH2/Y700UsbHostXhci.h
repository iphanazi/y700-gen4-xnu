// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task U4, stage H2 of docs/usb-host-plan.md section 5): the DWC3 switched from device to host mode and our own minimal xHCI
// probe on it: halt, HCRST, a command ring and one event ring, a No-Op command that must complete with the right TRB pointer, the root
// ports' state; and the way back to device mode. Portable (tests/h2_test.cpp runs it against a register model of the core, the glue and
// the xHCI): every access goes through the Hal.
//
// Ported from yzddmr6/onepluspad-2pro-macos@403128f:drivers/soc/usb/host/PianoUsbHost/XhciHost.h (BSD-2-Clause-Patent; itself from
// lenzhang/UniXNU-xiaomipad8pro@3365412), whole: hostSwitch, backToDevice, readCaps, ringLayout, xhciReset, xhciInit, xhciRun,
// submitCommand, nextEvent, ackEvents, noop, drainEvents, portAck, xhciStop, with the namespace
// (y700usbhost), the constants' prefixes and XhciCaps (the capability words plus the supported-protocol table). knownIp is
// Y700UsbHostSurvey.h's (task U3). Added here: the constants reference A keeps in UsbHostHw.h that drivers/Y700UsbHost/Y700UsbHostHw.h
// does not have, walkProtocols (the extended capability list, loads only) and speedName. Changed after the Codex rounds (docs/status/u4.md):
// the clock checks, waitReady and storeUsbCmd (no USBCMD store while HCRST or CNR is set), CURMOD on the way back, the start role. Left out:
// portsUp (PORTSC.PP) and portReset (PORTSC.PR): H2 writes PORTSC only to clear change bits, and refuses an xHCI with PPC (Y700UsbHostH2Session.h).
//
// Reference A's own header note, kept:
// The Hal (the kext's KernelHal, the tests' model):
//   uint32_t rd(uint64_t pa); void wr(uint64_t pa, uint32_t v)   32-bit MMIO; the kernel's wr is followed by a dsb
//   void delayUs(uint32_t us); void sleepMs(uint32_t ms)
//   bool glueClocked()     the USB30 GDSC and its four branch clocks (master, sleep, cfg_noc AXI, aggre AXI) re-read, all on: the
//                          gate of every QSCRATCH store (Ubuntu's K:7dffd78b342d: a VBUS-override store with the glue clocks off
//                          reset the SoC) and of the whole switch
//   uint32_t memRd(uint32_t off); void memWr(uint32_t off, uint32_t v)   the DMA region through its non-cacheable CPU mapping
//   void memBarrier()      TRB stores visible to the controller before a doorbell (dsb st); a cycle bit read before the rest (dmb)
//   uint64_t dmaBus()      the region's bus address (physical: stream 0x40 bypasses the SMMU)
// Rules this file keeps (and the tests check): nothing is stored unless glueClocked() read true first; a QSCRATCH store only right
// after glueClocked() read true again; no xHCI register is stored before GCTL.PRTCAPDIR reads host; HCRST only while halted; every
// 64-bit register (DCBAAP, CRCR, ERSTBA, ERDP) high half first (Linux's write-64-hi-lo-quirk for every DWC3 host); a PORTSC store
// never carries PED (write-1-to-clear: it would disable the port) and clears only the change bits it means to; the rings stay inside
// the region, 64-byte aligned, the scratchpad pages page aligned, nothing crosses a 64 KiB boundary; no interrupt is enabled (USBCMD
// INTE and IMAN.IE stay 0, GEVNTSIZ masked: H2 polls, SPI 133 stays quiet).
#ifndef Y700_USB_HOST_XHCI_H
#define Y700_USB_HOST_XHCI_H
#include <stdint.h>
#include <stddef.h>
#include "../Y700UsbHost/Y700UsbHostSurvey.h"

namespace y700usbhost {

// ------------------------------------------------------------------------------------------------------------- constants
// From reference A @403128f UsbHostHw.h and PianoDwc3/PianoUsbHw.h (those drivers/Y700UsbHost/Y700UsbHostHw.h leaves out); each DWC3 and
// QSCRATCH one also in drivers/Y700Usb/Dwc3Regs.h / Y700UsbHw.h (task K3, run on this tablet).
constexpr uint64_t kXhci = kDwc3;                                       // the xHCI is the core's first 32 KiB
constexpr uint32_t kQsPipeUtmiClkDis = 1u << 8;                         // QSCRATCH GENERAL_CFG (Y700UsbHw.h kQsPipeUtmiClkDis)
constexpr uint32_t kGevntSiz = 0xc408, kGevntSizIntMask = 1u << 31;
constexpr uint32_t kDctlCsftrst = 1u << 30, kDctlUlstChngReqMask = 0xfu << 5;
constexpr uint32_t kGstsCurmodMask = 3u;                                // GSTS[1:0]: 0 device, 1 host
constexpr uint32_t kGuctlHstInAutoRetry = 1u << 14, kGuctl1ResumeOpmodeHsHost = 1u << 10;
constexpr uint32_t kIpDwc3 = 0x5533, kIpDwc31 = 0x3331, kIpDwc32 = 0x3332;   // GSNPSID[31:16]
// xHCI operational (op = base + CAPLENGTH), runtime (rt = base + RTSOFF), doorbells (base + DBOFF)
constexpr uint32_t kOpUsbCmd = 0x00, kOpUsbSts = 0x04, kOpPageSize = 0x08, kOpDnCtrl = 0x14, kOpCrcr = 0x18, kOpDcbaap = 0x30, kOpConfig = 0x38,
                   kOpPortBase = 0x400, kOpPortStride = 0x10;
constexpr uint32_t kUsbCmdRun = 1u << 0, kUsbCmdHcrst = 1u << 1, kUsbCmdInte = 1u << 2, kUsbCmdHsee = 1u << 3;
constexpr uint32_t kUsbStsHalted = 1u << 0, kUsbStsHse = 1u << 2, kUsbStsEint = 1u << 3, kUsbStsPcd = 1u << 4, kUsbStsCnr = 1u << 11,
                   kUsbStsHce = 1u << 12;
constexpr uint32_t kCrcrRcs = 1u << 0, kCrcrCrr = 1u << 3;
constexpr uint32_t kPortCcs = 1u << 0, kPortPed = 1u << 1, kPortOca = 1u << 3, kPortPr = 1u << 4, kPortPp = 1u << 9;
constexpr uint32_t kPortPlsMask = 0xfu << 5, kPortSpeedMask = 0xfu << 10, kPortPicMask = 3u << 14, kPortLws = 1u << 16,
                   kPortCsc = 1u << 17, kPortPec = 1u << 18, kPortWrc = 1u << 19, kPortOcc = 1u << 20, kPortPrc = 1u << 21,
                   kPortPlc = 1u << 22, kPortCec = 1u << 23, kPortCas = 1u << 24, kPortWce = 1u << 25, kPortWde = 1u << 26,
                   kPortWoe = 1u << 27, kPortDr = 1u << 30, kPortWpr = 1u << 31;
constexpr uint32_t kPortChangeBits = kPortCsc | kPortPec | kPortWrc | kPortOcc | kPortPrc | kPortPlc | kPortCec;
constexpr uint32_t kPortNeutral = kPortCcs | kPortOca | kPortPlsMask | kPortPp | kPortSpeedMask | kPortPicMask | kPortWce | kPortWde |
                                  kPortWoe | kPortDr;
constexpr uint32_t portLinkState(uint32_t portsc) { return (portsc >> 5) & 0xfu; }
constexpr uint32_t portSpeed(uint32_t portsc) { return (portsc >> 10) & 0xfu; }
constexpr uint32_t kRtIr0 = 0x20, kIrIman = 0x00, kIrImod = 0x04, kIrErstsz = 0x08, kIrErstba = 0x10, kIrErdp = 0x18;
constexpr uint32_t kImanIp = 1u << 0, kImanIe = 1u << 1, kErdpEhb = 1u << 3;
constexpr uint32_t hcsScratchpads(uint32_t hcs2) { return ((hcs2 >> 27) & 0x1fu) | (((hcs2 >> 21) & 0x1fu) << 5); }
constexpr uint32_t hcsErstMax(uint32_t hcs2) { return 1u << ((hcs2 >> 4) & 0xfu); }
enum : uint32_t { kTrbNormal = 1, kTrbLink = 6, kTrbNoopCmd = 23, kTrbTransferEvent = 32, kTrbCmdCompletion = 33,
                  kTrbPortStatusChange = 34, kTrbHostControllerEvent = 37 };
constexpr uint32_t kTrbCycle = 1u << 0, kTrbToggle = 1u << 1, kTrbIoc = 1u << 5;
constexpr uint32_t trbType(uint32_t control) { return (control >> 10) & 0x3fu; }
constexpr uint32_t trbTypeField(uint32_t type) { return (type & 0x3fu) << 10; }
constexpr uint32_t trbCompletion(uint32_t status) { return status >> 24; }
enum : uint32_t { kCcSuccess = 1, kCcTrbError = 5 };
constexpr uint32_t kXcapProtocol = 2, kXcapMaxWalk = 32;
inline const char *speedName(uint32_t speed)
{
  switch (speed) {
    case 1: return "full";
    case 2: return "low";
    case 3: return "high";
    case 4: return "super";
    case 5: return "super-plus";
    default: return "-";
  }
}

// ------------------------------------------------------------------------------------------------------------- capabilities + protocols
struct Protocol {
  uint8_t major, minor, portOffset, portCount;
  uint32_t ports;   // the capability's dword 2 (port offset, count, and for USB 2 HLC/BLC)
};
struct XhciCaps : Xhci {
  unsigned protocolCount = 0;
  Protocol protocols[8] = {};
};
// The supported-protocol capabilities of the extended capability list (loads only; the core in host mode). At most kXcapMaxWalk
// entries, every pointer inside the xHCI's 32 KiB.
template <class Hal> void walkProtocols(Hal &h, XhciCaps &x)
{
  x.protocolCount = 0;
  if (!x.sane || !x.xecp) return;
  uint32_t off = x.xecp * 4;
  for (unsigned n = 0; n < kXcapMaxWalk && off && off + 12 <= kXhciBytes; ++n) {
    const uint32_t d0 = h.rd(kXhci + off);
    if (d0 == 0xffffffffu) return;
    if ((d0 & 0xffu) == kXcapProtocol && x.protocolCount < 8) {
      const uint32_t d2 = h.rd(kXhci + off + 8);
      x.protocols[x.protocolCount++] = {uint8_t(d0 >> 24), uint8_t(d0 >> 16), uint8_t(d2), uint8_t(d2 >> 8), d2};
    }
    const uint32_t next = (d0 >> 8) & 0xffu;
    if (!next) return;
    off += next * 4;
  }
}


// ------------------------------------------------------------------------------------------------------------- helpers
// Poll pa until (value & mask) == want, every stepUs, for at most timeoutUs; *waited gets the time spent. True when it matched.
template <class Hal> bool waitBits(Hal &h, uint64_t pa, uint32_t mask, uint32_t want, uint32_t timeoutUs, uint32_t stepUs, uint32_t *waited)
{
  uint32_t t = 0;
  for (;;) {
    if ((h.rd(pa) & mask) == want) {
      if (waited) *waited = t;
      return true;
    }
    if (t >= timeoutUs) break;
    if (stepUs >= 1000) h.sleepMs(stepUs / 1000);
    else h.delayUs(stepUs);
    t += stepUs;
  }
  if (waited) *waited = t;
  return false;
}
// A 64-bit register as two 32-bit stores, the high half first (Linux's write-64-hi-lo-quirk, which every DWC3 host gets; SUN saw
// the same order in Xiaomi's stock kernel).
template <class Hal> void wr64(Hal &h, uint64_t pa, uint64_t v)
{
  h.wr(pa + 4, uint32_t(v >> 32));
  h.wr(pa, uint32_t(v));
}
template <class Hal> uint64_t rd64(Hal &h, uint64_t pa) { return uint64_t(h.rd(pa)) | uint64_t(h.rd(pa + 4)) << 32; }
inline bool utmiAsPipeBits(uint32_t general)
{
  return (general & kQsPipeUtmiClkSel) && (general & kQsPipe3PhystatusSw);
}

// ---------------------------------------------------------------------------------------------- DWC3: device -> host -> device
struct HostPolicy {
  unsigned coreSoftReset = 2;   // GCTL.CORESOFTRESET on the role change: 0 never, 1 always, 2 as Linux (DWC_usb3, DWC_usb31 < 1.90a)
  bool utmiAsPipe = true;       // QSCRATCH: the UTMI clock as the PIPE clock (high speed only; the QMP PHY stays off: H7)
  // U4 (Codex round 5): the session's own start, not only a core the switch could bring there: every optional store of the switch that the approved
  // table does not have is then never reached (the switch refuses before its first store). Off: reference A's switch, for its tests.
  bool tabletStart = false;
  bool autoRetry = true;        // GUCTL.HSTINAUTORETRY (SUN's host session, after mainline dwc3's host/OTG init)
};
inline bool needsGctlSoftReset(uint32_t gsnpsid, uint32_t gversion)
{
  const uint32_t ip = gsnpsid >> 16;
  return ip == kIpDwc3 || (ip == kIpDwc31 && gversion < kDwc31Version190a);
}
// GCTL.DSBLCLKGTNG while the core is a host: Linux's rule for DWC_usb31 2.00a (STAR 4846132, UsbHostHw.h).
inline bool needsClockGatingOff(uint32_t gsnpsid, uint32_t gversion)
{
  return gsnpsid >> 16 == kIpDwc31 && gversion == kDwc31Version200a;
}

struct CoreWords {
  uint32_t gctl = 0, gsts = 0, guctl = 0, guctl1 = 0, gusb2 = 0, gusb3 = 0, gevntsiz = 0, dctl = 0, dsts = 0, qsGeneral = 0, qsHs = 0, qsSs = 0;
};
template <class Hal> CoreWords readCoreWords(Hal &h)
{
    CoreWords w;
  w.gctl = h.rd(kDwc3 + kGctl);
  w.gsts = h.rd(kDwc3 + kGsts);
  w.guctl = h.rd(kDwc3 + kGuctl);
  w.guctl1 = h.rd(kDwc3 + kGuctl1);
  w.gusb2 = h.rd(kDwc3 + kGusb2PhyCfg);
  w.gusb3 = h.rd(kDwc3 + kGusb3PipeCtl);
  w.gevntsiz = h.rd(kDwc3 + kGevntSiz);
  if (prtcap(w.gctl) == kPrtcapDevice && (w.gsts & kGstsCurmodMask) == 0) {   // U4: the device registers only in device mode (else they stay 0)
    w.dctl = h.rd(kDwc3 + kDctl);
    w.dsts = h.rd(kDwc3 + kDsts);
  }
  w.qsGeneral = h.rd(kQscratch + kQsGeneralCfg);
  w.qsHs = h.rd(kQscratch + kQsHsPhyCtrl);
  w.qsSs = h.rd(kQscratch + kQsSsPhyCtrl);
  return w;
}
constexpr uint32_t kOverrideHs = kQsUtmiOtgVbusValid | kQsSwSessvldSel, kOverrideSs = kQsLane0PwrPresent;

struct SwitchResult {
  bool ok = false;
  const char *why = "";
  bool clocksOff = false;   // U4: stopped because the glue clocks read off; nothing loaded after that
  uint32_t gsnpsid = 0, gversion = 0;
  CoreWords found, now;
  bool resetStuck = false;  // U4 (Codex round 9): DCTL.CSFTRST did not clear: the core is mid-reset, nothing may be read or written any more
  bool wasRunning = false, devHalted = false, csftrst = false, gctlReset = false, overrideCleared = false, utmiSelected = false,
       hostMode = false, clockGatingOff = false;   // clockGatingOff: GCTL.DSBLCLKGTNG set by the switch (it was found clear)
  uint32_t haltUs = 0, csftrstUs = 0, curmodUs = 0;
  unsigned stores = 0, glueStores = 0;
};

// A QSCRATCH store behind its gate: the clocks re-read on right before it, or nothing is stored.
// U4 (Codex P0): read-modify-write behind the clock re-read (reference A read the word as an argument, before its check): clear, then set.
template <class Hal> bool glueStore(Hal &h, uint32_t off, uint32_t clear, uint32_t set, unsigned &stores, unsigned &glueStores)
{
  if (!h.glueClocked()) return false;
  h.wr(kQscratch + off, (h.rd(kQscratch + off) & ~clear) | set);
  ++stores;
  ++glueStores;
  return true;
}
// The UTMI clock as the PIPE clock (dwc3-qcom's sequence: the PIPE clock off, both selects, the PIPE clock on, 100 us each).
template <class Hal> bool selectUtmiAsPipe(Hal &h, unsigned &stores, unsigned &glueStores)
{
  if (!glueStore(h, kQsGeneralCfg, 0, kQsPipeUtmiClkDis, stores, glueStores)) return false;
  h.delayUs(100);
  if (!glueStore(h, kQsGeneralCfg, 0, kQsPipeUtmiClkSel | kQsPipe3PhystatusSw, stores, glueStores)) return false;
  h.delayUs(100);
  if (!glueStore(h, kQsGeneralCfg, kQsPipeUtmiClkDis, 0, stores, glueStores)) return false;
  return true;
}

// nullptr: the core is as Y700Usb's release leaves it on this tablet: H1's DWC_usb31 2.00a (no GCTL soft reset), stopped and halted (no RUN_STOP
// store), the UTMI clock already the PIPE clock (no GENERAL_CFG store). Only after the device mode was confirmed.
inline const char *tabletStartRefused(uint32_t gsnpsid, uint32_t gversion, const CoreWords &w)
{
  if (gsnpsid != 0x33313130u || gversion != kDwc31Version200a) return "GSNPSID or GVERSION is not this tablet's: nothing written";
  if ((w.dctl & kDctlRunStop) || !(w.dsts & kDstsDevCtrlHlt)) return "the device controller is not stopped and halted: nothing written";
  if (!utmiAsPipeBits(w.qsGeneral) || (w.qsGeneral & kQsPipeUtmiClkDis)) return "the UTMI clock is not the PIPE clock already: nothing written";
  return nullptr;
}

// Device (the firmware's, or PianoDwc3's before a timed hand-off) -> host. Order: the device controller stopped and its event
// interrupt masked; the glue (VBUS/session override off: the host role; the UTMI clock as PIPE clock, before the soft reset so the
// PIPE domain has a clock); the device-side soft reset (DCTL.CSFTRST, as Linux's core init from a non-host role); GCTL.CORESOFTRESET
// by the policy; the PHY suspend bits off; PRTCAPDIR = host (with the clock gating off on DWC_usb31 2.00a), HSTINAUTORETRY and
// RESUME_OPMODE_HS_HOST; GSTS.CURMOD read back as host.
template <class Hal> SwitchResult hostSwitch(Hal &h, const HostPolicy &policy)
{
    SwitchResult r;
  auto rd = [&](uint32_t off) { return h.rd(kDwc3 + off); };
  auto wr = [&](uint32_t off, uint32_t v) {
    h.wr(kDwc3 + off, v);
    ++r.stores;
  };
  if (!h.glueClocked()) {
    r.why = "the core is not powered/clocked: nothing written";
    r.clocksOff = true;   // Codex round 2 P0-3: the first check counts as well
    return r;
  }
  r.gsnpsid = rd(kGsnpsid);
  r.gversion = rd(kGversion);
  if (!knownIp(r.gsnpsid)) {
    r.why = "GSNPSID is not a DWC_usb3x core's: nothing written";
    return r;
  }
  r.found = readCoreWords(h);
  const uint32_t mode = prtcap(r.found.gctl);
  // Codex round 2 P1-7, round 3 P0-1: the way back restores the device role, so it must be what is found, asked for and reached; before the
  // first store and before any device register (readCoreWords loaded none then).
  if (mode != kPrtcapDevice || (r.found.gsts & kGstsCurmodMask) != 0) {
    r.why = "GCTL.PRTCAPDIR or GSTS.CURMOD does not read device at the start: nothing written";
    r.now = r.found;
    return r;
  }
  if (const char *why = policy.tabletStart ? tabletStartRefused(r.gsnpsid, r.gversion, r.found) : nullptr) {
    r.why = why;
    r.now = r.found;
    return r;
  }
  if (mode != kPrtcapHost) {
    wr(kGevntSiz, r.found.gevntsiz | kGevntSizIntMask);
    const uint32_t dctl = r.found.dctl & ~kDctlUlstChngReqMask;
    r.wasRunning = (dctl & kDctlRunStop) != 0;
    if (r.wasRunning) {
      wr(kDctl, dctl & ~kDctlRunStop);
      r.devHalted = waitBits(h, kDwc3 + kDsts, kDstsDevCtrlHlt, kDstsDevCtrlHlt, 100000, 100, &r.haltUs);   // Linux goes on regardless
    } else {
      r.devHalted = (rd(kDsts) & kDstsDevCtrlHlt) != 0;
    }
  }
  if (mode != kPrtcapHost && !r.devHalted) {
    r.why = "device halt unconfirmed: host switch refused";
    r.now = readCoreWords(h);
    return r;
  }
  if ((r.found.qsHs & kOverrideHs) || (r.found.qsSs & kOverrideSs)) {
    if (!glueStore(h, kQsSsPhyCtrl, kOverrideSs, 0, r.stores, r.glueStores) ||
        !glueStore(h, kQsHsPhyCtrl, kOverrideHs, 0, r.stores, r.glueStores)) {
      r.why = "the glue clocks read off before a QSCRATCH store: not written (K:7dffd78b342d)";
      r.clocksOff = true;   // U4 (Codex P0): no further load of the core or the glue: an unclocked peripheral can hang the bus
      return r;
    }
    r.overrideCleared = true;
  }
  if (policy.utmiAsPipe && !utmiAsPipeBits(r.found.qsGeneral)) {
    if (!selectUtmiAsPipe(h, r.stores, r.glueStores)) {
      r.why = "the glue clocks read off before a QSCRATCH store: not written (K:7dffd78b342d)";
      r.clocksOff = true;   // U4 (Codex P0): no further load of the core or the glue: an unclocked peripheral can hang the bus
      return r;
    }
    r.utmiSelected = true;
  }
  if (mode != kPrtcapHost) {
    const uint32_t dctl = rd(kDctl);
    if (dctl & kDctlRunStop) {   // Codex round 8: the newest look decides, here and below
      r.why = "DCTL.RUN_STOP reads set again before the soft reset: not written";
      r.now = readCoreWords(h);
      return r;
    }
    wr(kDctl, (dctl & ~(kDctlRunStop | kDctlUlstChngReqMask)) | kDctlCsftrst);
    r.csftrst = waitBits(h, kDwc3 + kDctl, kDctlCsftrst, 0, 250000, 1000, &r.csftrstUs);
    if (!r.csftrst) {
      r.why = "DCTL.CSFTRST did not clear within 250 ms (no PIPE clock?): nothing read after it";
      r.resetStuck = true;
      return r;
    }
    h.sleepMs(50);   // the PHY-domain synchronisation DWC_usb31 1.80a and before need after the soft reset; harmless later
  }
  if (policy.coreSoftReset == 1 || (policy.coreSoftReset == 2 && mode != kPrtcapHost && needsGctlSoftReset(r.gsnpsid, r.gversion))) {
    wr(kGctl, rd(kGctl) | kGctlCoreSoftReset);
    h.sleepMs(100);
    wr(kGctl, rd(kGctl) & ~kGctlCoreSoftReset);
    r.gctlReset = true;
  }
  wr(kGusb2PhyCfg, rd(kGusb2PhyCfg) & ~(kGusb2PhySusphy | kGusb2PhyEnblslpm));
  wr(kGusb3PipeCtl, rd(kGusb3PipeCtl) & ~kGusb3PipeSusphy);
  const uint32_t gating = needsClockGatingOff(r.gsnpsid, r.gversion) ? kGctlDsblClkGtng : 0;
  r.clockGatingOff = gating && !(rd(kGctl) & kGctlDsblClkGtng);
  wr(kGctl, (rd(kGctl) & ~kGctlPrtcapMask) | kPrtcapHost << kGctlPrtcapShift | gating);
  if (policy.autoRetry) wr(kGuctl, rd(kGuctl) | kGuctlHstInAutoRetry);
  wr(kGuctl1, rd(kGuctl1) | kGuctl1ResumeOpmodeHsHost);
  r.hostMode = waitBits(h, kDwc3 + kGsts, kGstsCurmodMask, 1, 10000, 100, &r.curmodUs);
  r.now = readCoreWords(h);
  if (prtcap(r.now.gctl) != kPrtcapHost) {
    r.why = "GCTL.PRTCAPDIR does not read host";
    return r;
  }
  if (!r.hostMode || (r.now.gsts & kGstsCurmodMask) != 1) {   // round 8 P0-1: also in the last look
    r.hostMode = false;
    r.why = "GSTS.CURMOD does not read host within 10 ms, or not any more";
    return r;
  }
  r.ok = true;
  return r;
}

struct BackResult {
  bool ok = false;
  const char *why = "";
  bool clocksOff = false;   // U4: as SwitchResult::clocksOff
  bool roleLost = false;    // U4 (Codex round 9 P0-3): GCTL no longer read device at the last GCTL store: not made, nothing after it
  bool gctlReset = false, overrideRestored = false, deviceMode = false;   // deviceMode: GSTS.CURMOD read device after the store
  uint32_t curmodUs = 0;
  CoreWords now;
  unsigned stores = 0, glueStores = 0;
};
// Host -> device, the xHCI halted first (xhciStop): GCTL.CORESOFTRESET by the policy, PRTCAPDIR = device, the PHY and GUCTL words,
// the clock gating and the VBUS/session override as the switch found them (the glue store behind its gate). The UTMI-as-PIPE selection stays
// (PianoDwc3 selects it for its device mode too). PianoDwc3's takeover then resets and programs the device side itself.
template <class Hal> BackResult backToDevice(Hal &h, const SwitchResult &sw, const HostPolicy &policy)
{
    BackResult b;
  auto rd = [&](uint32_t off) { return h.rd(kDwc3 + off); };
  auto wr = [&](uint32_t off, uint32_t v) {
    h.wr(kDwc3 + off, v);
    ++b.stores;
  };
  if (!h.glueClocked()) {
    b.why = "the core is not powered/clocked: nothing written";
    b.clocksOff = true;
    return b;
  }
  if (policy.coreSoftReset == 1 || (policy.coreSoftReset == 2 && needsGctlSoftReset(sw.gsnpsid, sw.gversion))) {
    wr(kGctl, rd(kGctl) | kGctlCoreSoftReset);
    h.sleepMs(100);
    wr(kGctl, rd(kGctl) & ~kGctlCoreSoftReset);
    b.gctlReset = true;
  }
  wr(kGctl, (rd(kGctl) & ~kGctlPrtcapMask) | kPrtcapDevice << kGctlPrtcapShift);
  // Codex round 2 P1-7: the role reached, not only the one asked for: else nothing more is written and nothing of the device side is read.
  b.deviceMode = waitBits(h, kDwc3 + kGsts, kGstsCurmodMask, 0, 100000, 100, &b.curmodUs);
  if (!b.deviceMode) {
    b.why = "GSTS.CURMOD does not read device within 100 ms";
    b.now = readCoreWords(h);
    return b;
  }
  wr(kGusb2PhyCfg, sw.found.gusb2);
  wr(kGusb3PipeCtl, sw.found.gusb3);
  wr(kGuctl, sw.found.guctl);
  wr(kGuctl1, sw.found.guctl1);
  if (sw.clockGatingOff) {   // as found, once the core no longer reads host: in the very load the store is made from
    const uint32_t gctl = rd(kGctl);
    if (prtcap(gctl) != kPrtcapDevice) {
      b.now.gctl = gctl;
      b.roleLost = true;
      b.why = "GCTL.PRTCAPDIR does not read device any more: the clock gating is not restored, nothing more is written";
      return b;
    }
    wr(kGctl, gctl & ~kGctlDsblClkGtng);
  }
  if (sw.overrideCleared) {
    if (!glueStore(h, kQsSsPhyCtrl, 0, sw.found.qsSs & kOverrideSs, b.stores, b.glueStores) ||
        !glueStore(h, kQsHsPhyCtrl, 0, sw.found.qsHs & kOverrideHs, b.stores, b.glueStores)) {
      b.why = "the glue clocks read off before a QSCRATCH store: the override is not restored (K:7dffd78b342d)";
      b.clocksOff = true;   // U4 (Codex P0): no further load
      return b;
    }
    b.overrideRestored = true;
  }
  b.now = readCoreWords(h);
  b.ok = prtcap(b.now.gctl) == kPrtcapDevice && (b.now.gsts & kGstsCurmodMask) == 0;
  if (!b.ok) b.why = "GCTL.PRTCAPDIR or GSTS.CURMOD does not read the device role";
  return b;
}

// ---------------------------------------------------------------------------------------------------------- the xHCI probe
struct XhciAt {
  uint64_t op = 0, rt = 0, db = 0;
};
inline XhciAt xhciAt(const Xhci &x) { return {kXhci + x.capLength, kXhci + x.rtsOff, kXhci + x.dbOff}; }

// The capability words, loaded and checked (the survey's decoder).
template <class Hal> XhciCaps readCaps(Hal &h)
{
  XhciCaps x{};
  for (unsigned i = 0; i < 8; ++i) x.cap[i] = h.rd(kXhci + 4 * i);
  x.caps = true;
  decodeCaps(x);
  return x;
}

// The DMA region: DCBAA, command ring, event ring segment, ERST, scratchpad array, scratchpad pages (offsets; 64 KiB aligned
// region, so nothing below 0x10000 crosses a 64 KiB boundary and every scratchpad page is page aligned).
struct RingLayout {
  uint32_t dcbaa = 0x0000, cmd = 0x1000, evt = 0x2000, erst = 0x3000, spArray = 0x3040, spPages = 0x4000;
  uint32_t cmdTrbs = 64, evtTrbs = 256;   // 1 KiB and 4 KiB
  uint32_t slots = 0, scratchpads = 0, bytes = 0;
  const char *error = nullptr;
};
constexpr uint32_t kMaxScratchpads = 256;   // the array's room (0x3040..0x3840)
constexpr uint32_t kRegionAlign = 0x10000;
inline RingLayout ringLayout(const Xhci &x, unsigned wantSlots)
{
  RingLayout l;
  if (!x.sane) {
    l.error = "the capability words are not an xHCI's";
    return l;
  }
  l.slots = x.maxSlots < wantSlots ? x.maxSlots : wantSlots;
  if (!l.slots) {
    l.error = "the xHCI has no device slots";
    return l;
  }
  l.scratchpads = hcsScratchpads(x.cap[2]);
  if (l.scratchpads > kMaxScratchpads) {
    l.error = "the xHCI asks for more scratchpad buffers than the region holds";
    return l;
  }
  l.bytes = l.spPages + l.scratchpads * 0x1000;
  return l;
}

struct Rings {
  RingLayout l;
  uint64_t bus = 0;
  unsigned cmdEnq = 0, evtDeq = 0;
  bool cmdCycle = true, evtCycle = true;
};

// Codex round 2 P0-4: the controller takes operational stores only with USBCMD.HCRST and USBSTS.CNR both clear. Polled for at most timeoutUs,
// the clocks re-read before each look; loads only. False: not ready (or the clocks off): the caller stores nothing.
// halted: HCHalted is required as well, in the same USBSTS load as CNR (round 8 P0-2).
template <class Hal> bool waitReady(Hal &h, const XhciAt &at, uint32_t timeoutUs, uint32_t *waited, bool halted = false)
{
  for (uint32_t t = 0;; t += 1000) {
    if (waited) *waited = t;
    if (!h.glueClocked()) return false;
    if (!(h.rd(at.op + kOpUsbCmd) & kUsbCmdHcrst)) {
      const uint32_t s = h.rd(at.op + kOpUsbSts);
      if (!(s & kUsbStsCnr) && (!halted || (s & kUsbStsHalted))) return true;
    }
    if (t >= timeoutUs) return false;
    h.sleepMs(1);
  }
}
constexpr uint32_t kReadyUs = 1000000;
// The only USBCMD store of this file: right after a look that the controller is ready. False: nothing stored. command is the whole register
// (0, RUN or HCRST, Codex round 7 P0-2): nothing of a read goes into it, so no interrupt or save/restore bit either. RUN and HCRST only
// into a controller that this very look reads halted (round 8 P0-2).
template <class Hal> bool storeUsbCmd(Hal &h, const XhciAt &at, uint32_t command)
{
  if (!waitReady(h, at, 0, nullptr, command != 0)) return false;
  h.wr(at.op + kOpUsbCmd, command);
  return true;
}

struct ResetResult {
  bool ok = false;
  const char *why = "";
  uint32_t usbcmd = 0, usbsts = 0, cnrUs = 0, haltUs = 0, resetUs = 0;
  bool wasRunning = false;
  unsigned stores = 0;
};
// Halt (RS 0, HCHalted within 100 ms; the specification allows 16 ms) and HCRST (the bit and CNR clear within 1 s each).
template <class Hal> ResetResult xhciReset(Hal &h, const Xhci &x)
{
  ResetResult r;
  const XhciAt at = xhciAt(x);
  r.usbcmd = h.rd(at.op + kOpUsbCmd);
  r.usbsts = h.rd(at.op + kOpUsbSts);
  if (!waitReady(h, at, kReadyUs, &r.cnrUs)) {
    r.why = "USBCMD.HCRST or USBSTS.CNR stays set (the controller is not ready)";
    return r;
  }
  if (!(h.rd(at.op + kOpUsbSts) & kUsbStsHalted)) {
    r.wasRunning = true;
    if (!storeUsbCmd(h, at, 0)) {
      r.why = "the controller is not ready for the halt: USBCMD not written";
      return r;
    }
    ++r.stores;
    if (!waitBits(h, at.op + kOpUsbSts, kUsbStsHalted, kUsbStsHalted, 100000, 100, &r.haltUs)) {
      r.why = "the controller does not halt within 100 ms";
      return r;
    }
  }
  if (!storeUsbCmd(h, at, kUsbCmdHcrst)) {
    r.why = "the controller is not ready for HCRST: USBCMD not written";
    return r;
  }
  ++r.stores;
  h.delayUs(1000);   // no register load right after HCRST (Linux waits on some controllers; harmless here)
  if (!waitReady(h, at, kReadyUs, &r.resetUs)) {
    r.why = "USBCMD.HCRST or USBSTS.CNR does not clear within 1 s of HCRST";
    return r;
  }
  r.usbcmd = h.rd(at.op + kOpUsbCmd);
  r.usbsts = h.rd(at.op + kOpUsbSts);
  if ((r.usbcmd & kUsbCmdHcrst) || (r.usbsts & kUsbStsCnr) || !(r.usbsts & kUsbStsHalted)) {   // round 8 P0-3: the rings follow
    r.why = "the controller does not read halted and ready after HCRST";
    return r;
  }
  r.ok = true;
  return r;
}

struct InitResult {
  bool ok = false;
  const char *why = "";
  uint32_t pageSize = 0, config = 0, usbsts = 0;
  uint64_t dcbaap = 0, crcr = 0, erstba = 0, erdp = 0;   // read back (CRCR's pointer reads as 0 by the specification)
  unsigned stores = 0;
};
// The data structures and the registers that point at them, the controller halted after HCRST. No interrupt is enabled.
template <class Hal> InitResult xhciInit(Hal &h, const Xhci &x, Rings &r)
{
  InitResult res;
  const XhciAt at = xhciAt(x);
  const RingLayout &l = r.l;
  res.pageSize = h.rd(at.op + kOpPageSize);
  if (!(res.pageSize & 1u)) {
    res.why = "the xHCI does not offer 4 KiB pages";
    return res;
  }
  if (l.error || !l.bytes || (r.bus & (kRegionAlign - 1))) {
    res.why = l.error ? l.error : "the DMA region is not 64 KiB aligned";
    return res;
  }
  for (uint32_t off = 0; off < l.spPages; off += 4) h.memWr(off, 0);
  for (uint32_t i = 0; i < l.scratchpads; ++i) {
    const uint64_t page = r.bus + l.spPages + uint64_t(i) * 0x1000;
    h.memWr(l.spArray + 8 * i, uint32_t(page));
    h.memWr(l.spArray + 8 * i + 4, uint32_t(page >> 32));
  }
  if (l.scratchpads) {
    h.memWr(l.dcbaa, uint32_t(r.bus + l.spArray));
    h.memWr(l.dcbaa + 4, uint32_t((r.bus + l.spArray) >> 32));
  }
  // The command ring's link TRB back to its start, toggle cycle; its cycle bit is given when the producer reaches it.
  const uint32_t link = l.cmd + 16 * (l.cmdTrbs - 1);
  h.memWr(link, uint32_t(r.bus + l.cmd));
  h.memWr(link + 4, uint32_t((r.bus + l.cmd) >> 32));
  h.memWr(link + 8, 0);
  h.memWr(link + 12, trbTypeField(kTrbLink) | kTrbToggle);
  // One event ring segment.
  h.memWr(l.erst, uint32_t(r.bus + l.evt));
  h.memWr(l.erst + 4, uint32_t((r.bus + l.evt) >> 32));
  h.memWr(l.erst + 8, l.evtTrbs);
  h.memWr(l.erst + 12, 0);
  h.memBarrier();
  r.cmdEnq = r.evtDeq = 0;
  r.cmdCycle = r.evtCycle = true;
  auto wr = [&](uint64_t pa, uint32_t v) {
    h.wr(pa, v);
    ++res.stores;
  };
  wr(at.op + kOpConfig, (h.rd(at.op + kOpConfig) & ~0xffu) | l.slots);
  wr64(h, at.op + kOpDcbaap, r.bus + l.dcbaa);
  wr64(h, at.op + kOpCrcr, (r.bus + l.cmd) | kCrcrRcs);
  const uint64_t ir = at.rt + kRtIr0;
  wr(ir + kIrIman, kImanIp);   // a pending flag cleared, IE off
  wr(ir + kIrErstsz, 1);
  wr64(h, ir + kIrErdp, r.bus + l.evt);
  wr64(h, ir + kIrErstba, r.bus + l.erst);
  res.stores += 8;   // the four 64-bit registers' halves
  res.config = h.rd(at.op + kOpConfig);
  res.dcbaap = rd64(h, at.op + kOpDcbaap);
  res.crcr = rd64(h, at.op + kOpCrcr);
  res.erstba = rd64(h, ir + kIrErstba);
  res.erdp = rd64(h, ir + kIrErdp);
  res.usbsts = h.rd(at.op + kOpUsbSts);
  if ((res.config & 0xffu) != l.slots || res.dcbaap != r.bus + l.dcbaa || (res.erstba & ~0x3full) != r.bus + l.erst) {
    res.why = "the xHCI does not read back CONFIG/DCBAAP/ERSTBA as written";
    return res;
  }
  if ((res.usbsts & kUsbStsCnr) || !(res.usbsts & kUsbStsHalted)) {
    res.why = "the controller does not read halted and ready after its registers were written";
    return res;
  }
  res.ok = true;
  return res;
}

struct RunResult {
  bool ok = false;
  const char *why = "";
  uint32_t usbcmd = 0, usbsts = 0, waitedUs = 0;
};
// RS = 1 (no INTE: polled), HCHalted clear within 100 ms, no HSE/HCE.
template <class Hal> RunResult xhciRun(Hal &h, const Xhci &x)
{
  RunResult r;
  const XhciAt at = xhciAt(x);
  if (!storeUsbCmd(h, at, kUsbCmdRun)) {
    r.why = "the controller is not ready for RS: USBCMD not written";
    return r;
  }
  const bool running = waitBits(h, at.op + kOpUsbSts, kUsbStsHalted, 0, 100000, 100, &r.waitedUs);
  r.usbcmd = h.rd(at.op + kOpUsbCmd);
  r.usbsts = h.rd(at.op + kOpUsbSts);
  if (!running || (r.usbsts & kUsbStsHalted)) r.why = "USBSTS.HCHalted stays set after RS, or is set again";
  else if (r.usbcmd & kUsbCmdHcrst) r.why = "USBCMD.HCRST is set after RS";
  else if (r.usbsts & kUsbStsCnr) r.why = "USBSTS.CNR is set after RS";
  else if (r.usbsts & kUsbStsHce) r.why = "USBSTS.HCE: host controller error";
  else if (r.usbsts & kUsbStsHse) r.why = "USBSTS.HSE: host system error (a DMA the bus refused: SMMU?)";
  else r.ok = true;
  return r;
}

// One command TRB on the ring (control word with the cycle bit stored last), then doorbell 0. Returns its offset in the region.
template <class Hal> uint32_t submitCommand(Hal &h, const Xhci &x, Rings &r, uint32_t d0, uint32_t d1, uint32_t d2, uint32_t control)
{
  const RingLayout &l = r.l;
  const uint32_t off = l.cmd + 16 * r.cmdEnq;
  h.memWr(off, d0);
  h.memWr(off + 4, d1);
  h.memWr(off + 8, d2);
  h.memBarrier();
  h.memWr(off + 12, (control & ~kTrbCycle) | (r.cmdCycle ? kTrbCycle : 0));
  if (++r.cmdEnq == l.cmdTrbs - 1) {   // the link: it gets the producer's cycle, the producer toggles
    const uint32_t link = l.cmd + 16 * (l.cmdTrbs - 1) + 12;
    h.memWr(link, trbTypeField(kTrbLink) | kTrbToggle | (r.cmdCycle ? kTrbCycle : 0));
    r.cmdEnq = 0;
    r.cmdCycle = !r.cmdCycle;
  }
  h.memBarrier();
  h.wr(xhciAt(x).db, 0);   // doorbell 0, target 0: the command ring
  return off;
}

struct Event {
  uint32_t d[4] = {};
  uint32_t type() const { return trbType(d[3]); }
  uint32_t code() const { return trbCompletion(d[2]); }
  uint64_t pointer() const { return uint64_t(d[0]) | uint64_t(d[1]) << 32; }
  uint32_t port() const { return d[0] >> 24; }   // port status change
  uint32_t slot() const { return d[3] >> 24; }   // command completion
};
// The next event if the controller has produced one (its cycle bit is the consumer's), advancing the dequeue index.
template <class Hal> bool nextEvent(Hal &h, Rings &r, Event &e)
{
  const RingLayout &l = r.l;
  const uint32_t off = l.evt + 16 * r.evtDeq;
  const uint32_t control = h.memRd(off + 12);
  if (((control & kTrbCycle) != 0) != r.evtCycle) return false;
  h.memBarrier();
  e.d[0] = h.memRd(off);
  e.d[1] = h.memRd(off + 4);
  e.d[2] = h.memRd(off + 8);
  e.d[3] = control;
  if (++r.evtDeq == l.evtTrbs) {
    r.evtDeq = 0;
    r.evtCycle = !r.evtCycle;
  }
  return true;
}
// ERDP to the consumer's position, EHB cleared (write-1). Codex round 2 P0-3: the clocks re-read on right before it, or nothing is stored.
template <class Hal> void ackEvents(Hal &h, const Xhci &x, const Rings &r)
{
  if (!h.glueClocked()) return;
  wr64(h, xhciAt(x).rt + kRtIr0 + kIrErdp, (r.bus + r.l.evt + 16 * r.evtDeq) | kErdpEhb);
}

struct NoopResult {
  bool ok = false;
  const char *why = "";
  uint64_t trb = 0;      // the No-Op TRB's bus address
  Event completion;
  unsigned other = 0;    // other events seen meanwhile (port status changes)
  uint32_t portEvents = 0;   // bit n: a port status change event for port n
  uint32_t waitedUs = 0, usbsts = 0;
};
// SUN's acceptance test: a No-Op command completes with completion code 1 and the No-Op TRB's address.
template <class Hal> NoopResult noop(Hal &h, const Xhci &x, Rings &r, uint32_t timeoutUs = 100000)
{
  NoopResult n;
  n.trb = r.bus + submitCommand(h, x, r, 0, 0, 0, trbTypeField(kTrbNoopCmd));
  bool done = false;
  for (;;) {
    Event e;
    while (!done && nextEvent(h, r, e)) {
      if (e.type() == kTrbCmdCompletion) {
        n.completion = e;
        done = true;
      } else {
        ++n.other;
        if (e.type() == kTrbPortStatusChange && e.port() < 32) n.portEvents |= 1u << e.port();
      }
    }
    if (done || n.waitedUs >= timeoutUs) break;
    h.delayUs(100);
    n.waitedUs += 100;
  }
  if (!h.glueClocked()) {
    n.why = "the core's clocks read off";
    return n;
  }
  n.usbsts = h.rd(xhciAt(x).op + kOpUsbSts);
  if (n.usbsts & (kUsbStsHalted | kUsbStsCnr | kUsbStsHce | kUsbStsHse)) {   // round 8: looked at before the ERDP store, not after it
    n.why = "the controller does not read running and ready after the No-Op: ERDP not written";
    return n;
  }
  ackEvents(h, x, r);
  if (!done) n.why = "no command completion event within the timeout";
  else if (n.completion.pointer() != n.trb) n.why = "the completion points at another TRB";
  else if (n.completion.code() != kCcSuccess) n.why = "the completion code is not 1 (success)";
  else n.ok = true;
  return n;
}
// Events that came in later (port status changes), drained and acknowledged; returns how many, bits of the ports in *ports.
template <class Hal> unsigned drainEvents(Hal &h, const Xhci &x, Rings &r, uint32_t *ports)
{
  unsigned count = 0;
  Event e;
  while (nextEvent(h, r, e)) {
    ++count;
    if (e.type() == kTrbPortStatusChange && e.port() < 32 && ports) *ports |= 1u << e.port();
  }
  if (count) ackEvents(h, x, r);
  return count;
}

// ------------------------------------------------------------------------------------------------------------- root ports
inline uint32_t portNeutral(uint32_t portsc) { return portsc & kPortNeutral; }
inline uint64_t portscAt(const Xhci &x, unsigned port /* 1-based */) { return xhciAt(x).op + kOpPortBase + kOpPortStride * (port - 1); }
// The protocol of a port from the survey's walk (0 unknown, else the major revision).
inline unsigned portMajor(const XhciCaps &x, unsigned port)
{
  for (unsigned i = 0; i < x.protocolCount; ++i) {
    const Protocol &p = x.protocols[i];
    if (p.portCount && port >= p.portOffset && port < unsigned(p.portOffset) + p.portCount) return p.major;
  }
  return 0;
}
// Acknowledge (clear) the change bits a PORTSC read shows, nothing else.
template <class Hal> void portAck(Hal &h, const Xhci &x, unsigned port, uint32_t portsc)
{
  if (portsc & kPortChangeBits) h.wr(portscAt(x, port), portNeutral(portsc) | (portsc & kPortChangeBits));
}
struct StopResult {
  bool ok = false;
  const char *why = "";
  uint32_t usbsts = 0, readyUs = 0;
  unsigned stores = 0;
};
// RS = 0, HCHalted, then HCRST: the controller forgets the rings before the region could be reused. Codex round 2 P0-4: after a reset that
// timed out only loads until HCRST and CNR clear (never: no store, not ok); ok only with both clear again after the HCRST, and halted.
template <class Hal> StopResult xhciStop(Hal &h, const Xhci &x)
{
  StopResult s;
  const XhciAt at = xhciAt(x);
  auto fail = [&](const char *why) {
    s.why = why;
    s.usbsts = h.glueClocked() ? h.rd(at.op + kOpUsbSts) : 0xffffffffu;
    return s;
  };
  if (!waitReady(h, at, kReadyUs, &s.readyUs)) return fail("USBCMD.HCRST or USBSTS.CNR stays set: nothing written");
  if (!storeUsbCmd(h, at, 0)) return fail("the controller is not ready for the halt: nothing written");
  ++s.stores;
  if (!waitBits(h, at.op + kOpUsbSts, kUsbStsHalted, kUsbStsHalted, 100000, 100, nullptr)) return fail("the controller does not halt within 100 ms");
  if (!storeUsbCmd(h, at, kUsbCmdHcrst)) return fail("the controller is not ready for HCRST: not written");
  ++s.stores;
  h.delayUs(1000);
  if (!waitReady(h, at, kReadyUs, nullptr)) return fail("USBCMD.HCRST or USBSTS.CNR does not clear within 1 s of HCRST");
  s.usbsts = h.rd(at.op + kOpUsbSts);
  if (!(s.usbsts & kUsbStsHalted) || (s.usbsts & kUsbStsCnr)) return fail("the controller does not read halted and ready after HCRST");
  s.ok = true;
  return s;
}

}  // namespace y700usbhost
#endif
