// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task U4, H2): host test of Y700UsbHostXhci.h, Y700UsbHostH2Policy.h and drivers/Y700Usb/UsbHandoff.h.
// Ported from yzddmr6/onepluspad-2pro-macos@403128f:drivers/soc/usb/host/PianoUsbHost/tests/xhcihost_host.cpp (the register model of the
// DWC3 core, its QSCRATCH glue, the GCC gates and an xHCI that runs a command ring into its event ring; every reference A test kept but
// the Apple DMA read-back one, whose code H2 does not have). Added here (ours): the model may keep its ports powered (PPC 0, as this
// tablet's xHCI) and answers the extended capability list; testWriteList runs every store of the whole H2 session through
// h2WriteRefused (none may be refused) and checks the refusals one by one; testTablet starts from the words the H1 probe read on this
// tablet (out/tablet/fb-usbhostprobe-20261215-065648, build host tablet-logs/usbhostprobe-h1-20261215.txt) with Y700Usb's device mode
// on top (override set, UTMI as PIPE, released: RUN_STOP 0, halted); testHandoff the hand-off's word, every interleaving of the two sides.
// Codex round 2: the whole session here is the kext's own code (Y700UsbHostH2Session.h hostSession behind ClockLatch), run on the model with
// faults at chosen times: clocks off at every wait, a reset that never ends, CURMOD stuck, a controller that stops by itself (testFaults).
//   c++ -std=c++17 -Wall -Wextra -Werror tests/h2_test.cpp -o /tmp/h2_test && /tmp/h2_test   (compile.py runs it on every build)
#include "../Y700UsbHostH2Session.h"
#include "../../Y700Usb/UsbHandoff.h"
#include <atomic>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <thread>
#include <vector>

using namespace y700usbhost;
static int failures;
static unsigned checks;
static bool gDumpStores;
#define CHECK(c) do { ++checks; if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

namespace {

constexpr uint32_t kCbcrClkEnable = 1u << 0;

struct Model {
  // GCC gates
  bool gdsc = true, master = true, sleep = true, cfgNoc = true, aggre = true;
  int dropClockAfterStores = -1;   // the aggre clock goes off after this many stores (-1: never)
  // DWC3
  uint32_t gsnpsid = 0x33310000, gversion = 0x3230302a;   // DWC_usb31 2.00a: no GCTL soft reset by Linux's rule
  uint32_t gctl = kPrtcapDevice << kGctlPrtcapShift, gsts = 0, guctl = 0x0c808010, guctl1 = 0x00040000, gusb2 = kGusb2PhySusphy | kGusb2PhyEnblslpm | 0x1400,
           gusb3 = kGusb3PipeSusphy | 0x0100000, gevntsiz = 0x1000, dctl = kDctlRunStop, dsts = 0;
  int csftrstReads = 0, haltReads = 0;
  bool deviceCanHalt = true;
  bool pipeClock = true;   // false: DCTL.CSFTRST never clears (no PIPE clock)
  uint32_t qsGeneral = 0, qsHs = kQsUtmiOtgVbusValid | kQsSwSessvldSel | 0x10, qsSs = kQsLane0PwrPresent;
  // xHCI
  uint32_t cap[8] = {0x01100020, 0x02000140, 0x0, 0x0, 0x0220fe65, 0x480, 0x440, 0x0};   // 64 slots, 1 intr, 2 ports, PPC 0
  uint32_t usbcmd = 0, usbsts = kUsbStsHalted | kUsbStsCnr, pagesize = 1, config = 0, dnctrl = 0;
  int cnrReads = 3, hcrstReads = 0;
  uint64_t crcr = 0, dcbaap = 0, erstba = 0, erdp = 0;
  uint32_t iman = 0, imod = 0, erstsz = 0;
  uint32_t portsc[2] = {kPortPp, kPortPp};
  bool deviceOnPort1 = true;
  // Faults. Times in model microseconds, 0: never; waits: the n-th delay or sleep (1-based), 0: never.
  uint64_t clockOffAt = 0, clockOnAt = 0, haltAt = 0, cnrAt = 0, hseAt = 0, eventAt = 0, port2At = 0, unstickAt = 0;
  unsigned clockOffWait = 0, clockOnWait = 0, waits = 0;
  int stuckHcrst = 0, stuckCnr = 0, resets = 0;   // the n-th HCRST's bit, or the CNR after it, stays set (until unstickAt)
  bool stuck = false, curmodStuck = false;        // curmodStuck: once host, CURMOD stays host
  bool clocksWentOff = false;
  size_t storesAtOff = 0;
  std::map<uint64_t, uint32_t> ext;   // extended capability words by address
  uint32_t completionCode = kCcSuccess;
  bool silent = false;   // the controller never answers a doorbell
  // command ring consumer and event ring producer
  uint64_t cmdDeq = 0;
  bool cmdCcs = true;
  uint64_t evtBase = 0;
  uint32_t evtSize = 0, evtEnq = 0;
  bool evtPcs = true;
  // the halves of 64-bit registers: the high half must come first
  std::map<uint64_t, bool> highWritten;
  // memory
  std::vector<uint8_t> mem;
  uint64_t bus = 0x0000000123450000ull;   // above 4 GiB: the high halves matter
  // records
  std::vector<std::string> violations;
  std::vector<std::pair<uint64_t, uint32_t>> stores;
  unsigned glueStores = 0, xhciStores = 0, doorbells = 0;
  uint64_t timeUs = 0;

  Model() : mem(0x4000 + 0x1000 * 4, 0) {}
  void advance(uint64_t us)
  {
    timeUs += us;
    ++waits;
    auto due = [&](uint64_t &at) {
      if (!at || timeUs < at) return false;
      at = 0;
      return true;
    };
    if (due(eventAt)) postEvent(1u << 24, 0, kCcSuccess << 24, trbTypeField(kTrbPortStatusChange));
    if (due(port2At)) portsc[1] |= kPortCcs | kPortCsc;
    if (due(haltAt)) usbsts |= kUsbStsHalted;
    if (due(hseAt)) usbsts |= kUsbStsHse | kUsbStsHalted;
    if (due(cnrAt)) {
      usbsts |= kUsbStsCnr;
      stuck = true;
    }
    if (due(unstickAt)) stuck = false, stuckHcrst = stuckCnr = 0;
    if (due(clockOffAt) || (clockOffWait && waits == clockOffWait)) {
      aggre = false;
      clocksWentOff = true;
      storesAtOff = stores.size();
    }
    if (due(clockOnAt) || (clockOnWait && waits == clockOnWait)) aggre = true;
  }
  bool notReady() const { return (usbcmd & kUsbCmdHcrst) || (usbsts & kUsbStsCnr); }
  bool coreOn() const { return gdsc && master && cfgNoc && aggre; }
  bool glueOn() const { return coreOn() && sleep; }
  void violation(const std::string &s) { violations.push_back(s); }
  bool inMem(uint64_t a, uint64_t n) const { return a >= bus && a + n <= bus + mem.size(); }
  uint32_t mrd(uint64_t a)
  {
    if (!inMem(a, 4)) {
      violation("controller DMA read outside the region");
      return 0;
    }
    uint32_t v;
    std::memcpy(&v, &mem[a - bus], 4);
    return v;
  }
  void mwr(uint64_t a, uint32_t v)
  {
    if (!inMem(a, 4)) {
      violation("controller DMA write outside the region");
      return;
    }
    std::memcpy(&mem[a - bus], &v, 4);
  }
  uint64_t op() const { return kXhci + (cap[0] & 0xff); }
  uint64_t rt() const { return kXhci + (cap[6] & ~0x1fu); }
  uint64_t db() const { return kXhci + (cap[5] & ~3u); }
  uint32_t gccWord(uint32_t off) const
  {
    if (off == kGccUsb30Gdsc) return gdsc ? kGdscPwrOn : 0;
    const bool on = off == kGccUsb30Master ? master : off == kGccUsb30Sleep ? sleep : off == kGccCfgNocUsb3Axi ? cfgNoc
                    : off == kGccAggreUsb3Axi ? aggre : true;
    return on ? kCbcrClkEnable : kCbcrClkOff;
  }
  void postEvent(uint32_t d0, uint32_t d1, uint32_t d2, uint32_t control)
  {
    if (!evtSize) {
      violation("an event with no event ring");
      return;
    }
    const uint64_t at = evtBase + 16ull * evtEnq;
    mwr(at, d0);
    mwr(at + 4, d1);
    mwr(at + 8, d2);
    mwr(at + 12, (control & ~kTrbCycle) | (evtPcs ? kTrbCycle : 0));
    if (++evtEnq == evtSize) {
      evtEnq = 0;
      evtPcs = !evtPcs;
    }
    usbsts |= kUsbStsEint;
    iman |= kImanIp;
  }
  void doorbell()
  {
    ++doorbells;
    if (silent) return;
    if (usbsts & kUsbStsHalted) {
      violation("a doorbell while halted");
      return;
    }
    for (unsigned guard = 0; guard < 300; ++guard) {
      const uint32_t control = mrd(cmdDeq + 12);
      if (((control & kTrbCycle) != 0) != cmdCcs) return;
      const uint32_t type = trbType(control);
      if (type == kTrbLink) {
        const uint64_t next = uint64_t(mrd(cmdDeq)) | uint64_t(mrd(cmdDeq + 4)) << 32;
        if (control & kTrbToggle) cmdCcs = !cmdCcs;
        cmdDeq = next & ~0xfull;
        continue;
      }
      if (type == kTrbNoopCmd) postEvent(uint32_t(cmdDeq), uint32_t(cmdDeq >> 32), completionCode << 24, trbTypeField(kTrbCmdCompletion));
      else postEvent(uint32_t(cmdDeq), uint32_t(cmdDeq >> 32), uint32_t(kCcTrbError) << 24, trbTypeField(kTrbCmdCompletion));
      cmdDeq += 16;
    }
    violation("the command ring never ends");
  }
  void run()
  {
    if (!dcbaap || !evtSize || !cmdDeq) {
      usbsts |= kUsbStsHce;
      violation("RS with the data structures not set");
      return;
    }
    const uint32_t sp = hcsScratchpads(cap[2]);
    if (sp) {
      const uint64_t array = uint64_t(mrd(dcbaap)) | uint64_t(mrd(dcbaap + 4)) << 32;
      if (!inMem(array, 8ull * sp) || (array & 63)) violation("scratchpad array");
      for (uint32_t i = 0; i < sp; ++i) {
        const uint64_t page = uint64_t(mrd(array + 8 * i)) | uint64_t(mrd(array + 8 * i + 4)) << 32;
        if (!inMem(page, 0x1000) || (page & 0xfff)) violation("scratchpad page");
      }
    }
    usbsts &= ~kUsbStsHalted;
    // A device on port 1 shows its connection once the controller runs and the port has power.
    if (deviceOnPort1 && (portsc[0] & kPortPp) && !(portsc[0] & kPortCcs)) {
      portsc[0] |= kPortCcs | kPortCsc;
      postEvent(1u << 24, 0, kCcSuccess << 24, trbTypeField(kTrbPortStatusChange));
    }
  }
  void hcrst()
  {
    if (!(usbsts & kUsbStsHalted)) violation("HCRST while running");
    usbcmd = kUsbCmdHcrst;
    ++resets;
    stuck = resets == stuckHcrst || resets == stuckCnr;
    hcrstReads = 2;
    cnrReads = 2;
    usbsts |= kUsbStsCnr;
    crcr = dcbaap = erstba = erdp = 0;
    evtSize = 0;
    cmdDeq = 0;
    config = 0;
    iman = 0;
    erstsz = 0;
    portsc[0] = portsc[1] = kPortPp;   // PPC 0: always powered
  }
  void write64(uint64_t base, uint64_t pa, uint32_t v, uint64_t &reg)
  {
    if (pa == base + 4) {
      highWritten[base] = true;
      reg = (reg & 0xffffffffull) | uint64_t(v) << 32;
      return;
    }
    if (!highWritten[base]) violation("a 64-bit register's low half before its high half");
    highWritten[base] = false;
    reg = (reg & ~0xffffffffull) | v;
  }

  uint32_t rd(uint64_t pa)
  {
    if (pa >= kGcc && pa < kGcc + 0x100000) return gccWord(uint32_t(pa - kGcc));
    if (!coreOn()) violation("a core load with the core unclocked");
    if (pa == kDwc3 + kGsnpsid) return gsnpsid;
    if (pa == kDwc3 + kGversion) return gversion;
    if (pa == kDwc3 + kGctl) return gctl;
    if (pa == kDwc3 + kGsts) return gsts;
    if (pa == kDwc3 + kGuctl) return guctl;
    if (pa == kDwc3 + kGuctl1) return guctl1;
    if (pa == kDwc3 + kGusb2PhyCfg) return gusb2;
    if (pa == kDwc3 + kGusb3PipeCtl) return gusb3;
    if (pa == kDwc3 + kGevntSiz) return gevntsiz;
    if ((pa == kDwc3 + kDctl || pa == kDwc3 + kDsts) && (prtcap(gctl) != kPrtcapDevice || (gsts & kGstsCurmodMask))) violation("a device register loaded outside device mode");
    if (pa == kDwc3 + kDctl) {
      if ((dctl & kDctlCsftrst) && pipeClock && --csftrstReads <= 0) dctl &= ~kDctlCsftrst;
      return dctl;
    }
    if (pa == kDwc3 + kDsts) {
      if (deviceCanHalt && !(dctl & kDctlRunStop) && --haltReads <= 0) dsts |= kDstsDevCtrlHlt;
      return dsts;
    }
    if (pa == kQscratch + kQsGeneralCfg) return qsGeneral;
    if (pa == kQscratch + kQsHsPhyCtrl) return qsHs;
    if (pa == kQscratch + kQsSsPhyCtrl) return qsSs;
    if (pa >= kXhci && pa < kXhci + 0x20) return cap[(pa - kXhci) / 4];
    const uint64_t o = op(), r = rt();
    if (pa == o + kOpUsbCmd) {
      if ((usbcmd & kUsbCmdHcrst) && !(stuck && resets == stuckHcrst) && --hcrstReads <= 0) usbcmd &= ~kUsbCmdHcrst;
      return usbcmd;
    }
    if (pa == o + kOpUsbSts) {
      if ((usbsts & kUsbStsCnr) && !(usbcmd & kUsbCmdHcrst) && !stuck && --cnrReads <= 0) usbsts &= ~kUsbStsCnr;
      return usbsts;
    }
    if (pa == o + kOpPageSize) return pagesize;
    if (pa == o + kOpConfig) return config;
    if (pa == o + kOpDnCtrl) return dnctrl;
    if (pa == o + kOpCrcr) return uint32_t(crcr & kCrcrCrr);   // the pointer reads as 0
    if (pa == o + kOpCrcr + 4) return 0;
    if (pa == o + kOpDcbaap) return uint32_t(dcbaap);
    if (pa == o + kOpDcbaap + 4) return uint32_t(dcbaap >> 32);
    for (unsigned i = 0; i < 2; ++i)
      if (pa == o + kOpPortBase + kOpPortStride * i) {
        return portsc[i];
      }
    if (pa == r + kRtIr0 + kIrIman) return iman;
    if (pa == r + kRtIr0 + kIrImod) return imod;
    if (pa == r + kRtIr0 + kIrErstsz) return erstsz;
    if (pa == r + kRtIr0 + kIrErstba) return uint32_t(erstba);
    if (pa == r + kRtIr0 + kIrErstba + 4) return uint32_t(erstba >> 32);
    if (pa == r + kRtIr0 + kIrErdp) return uint32_t(erdp);
    if (pa == r + kRtIr0 + kIrErdp + 4) return uint32_t(erdp >> 32);
    if (auto it = ext.find(pa); it != ext.end()) return it->second;
    return 0;
  }
  void wr(uint64_t pa, uint32_t v)
  {
    stores.push_back({pa, v});
    if (dropClockAfterStores >= 0 && int(stores.size()) > dropClockAfterStores) aggre = false;
    if (!coreOn()) {
      violation("a store with the core unclocked");
      return;
    }
    if (pa >= kQscratch && pa < kQscratch + 0x100) {
      ++glueStores;
      if (!glueOn()) violation("a QSCRATCH store with the glue clocks off (K:7dffd78b342d)");
      if (pa == kQscratch + kQsGeneralCfg) qsGeneral = v;
      else if (pa == kQscratch + kQsHsPhyCtrl) qsHs = v;
      else if (pa == kQscratch + kQsSsPhyCtrl) qsSs = v;
      return;
    }
    if (pa == kDwc3 + kGctl) {
      gctl = v;
      if (!curmodStuck || prtcap(v) == kPrtcapHost) gsts = (gsts & ~kGstsCurmodMask) | (prtcap(v) == kPrtcapHost ? 1u : 0u);
      return;
    }
    if (pa == kDwc3 + kGuctl) { guctl = v; return; }
    if (pa == kDwc3 + kGuctl1) { guctl1 = v; return; }
    if (pa == kDwc3 + kGusb2PhyCfg) { gusb2 = v; return; }
    if (pa == kDwc3 + kGusb3PipeCtl) { gusb3 = v; return; }
    if (pa == kDwc3 + kGevntSiz) { gevntsiz = v; return; }
    if (pa == kDwc3 + kDctl) {
      if (v & kDctlUlstChngReqMask) violation("DCTL stored with a link state change request");
      if ((dctl & kDctlRunStop) && !(v & kDctlRunStop)) haltReads = 2;
      if (v & kDctlCsftrst) csftrstReads = 3;
      dctl = v;
      return;
    }
    if (pa >= kXhci && pa < kXhci + 0x8000) {
      ++xhciStores;
      if (prtcap(gctl) != kPrtcapHost) violation("an xHCI store with the core not in host mode");
      const uint64_t o = op(), r = rt();
      if (notReady()) violation("an xHCI store while HCRST or CNR is set");
      if (pa == o + kOpUsbCmd) {
        if (v & (kUsbCmdInte | kUsbCmdHsee)) violation("an interrupt enabled");
        if (v & kUsbCmdHcrst) {
          hcrst();
          return;
        }
        const bool start = (v & kUsbCmdRun) && !(usbcmd & kUsbCmdRun);
        usbcmd = v;
        if (start) run();
        if (!(v & kUsbCmdRun)) usbsts |= kUsbStsHalted;
        return;
      }
      if (pa == o + kOpConfig) { config = v; return; }
      if (pa == o + kOpCrcr || pa == o + kOpCrcr + 4) {
        write64(o + kOpCrcr, pa, v, crcr);
        if (pa == o + kOpCrcr) {
          cmdDeq = crcr & ~0x3full;
          cmdCcs = crcr & kCrcrRcs;
          if (cmdDeq & 63) violation("command ring not 64-byte aligned");
        }
        return;
      }
      if (pa == o + kOpDcbaap || pa == o + kOpDcbaap + 4) {
        write64(o + kOpDcbaap, pa, v, dcbaap);
        if (pa == o + kOpDcbaap && (dcbaap & 63)) violation("DCBAA not 64-byte aligned");
        return;
      }
      for (unsigned i = 0; i < 2; ++i)
        if (pa == o + kOpPortBase + kOpPortStride * i) {
          if (v & (kPortPed | kPortPr | kPortWpr | kPortLws)) violation("PORTSC stored with PED, PR, WPR or LWS");
          if (!(v & kPortChangeBits) || ((v ^ portsc[i]) & kPortPp)) violation("a PORTSC store that is not an acknowledgement");
          portsc[i] &= ~(v & kPortChangeBits);
          return;
        }
      if (pa == r + kRtIr0 + kIrIman) {
        if (v & kImanIe) violation("IMAN.IE set");
        iman &= ~(v & kImanIp);
        return;
      }
      if (pa == r + kRtIr0 + kIrImod) { imod = v; return; }
      if (pa == r + kRtIr0 + kIrErstsz) { erstsz = v; return; }
      if (pa == r + kRtIr0 + kIrErstba || pa == r + kRtIr0 + kIrErstba + 4) {
        write64(r + kRtIr0 + kIrErstba, pa, v, erstba);
        if (pa == r + kRtIr0 + kIrErstba) {
          if (erstba & 63) violation("ERST not 64-byte aligned");
          if (!erstsz) violation("ERSTBA before ERSTSZ");
          evtBase = uint64_t(mrd(erstba)) | uint64_t(mrd(erstba + 4)) << 32;
          evtSize = mrd(erstba + 8) & 0xffff;
          evtEnq = 0;
          evtPcs = true;
          if (evtSize < 16 || (evtBase & 63) || !inMem(evtBase, 16ull * evtSize)) violation("event ring segment");
          if ((evtBase >> 16) != ((evtBase + 16ull * evtSize - 1) >> 16)) violation("event ring crosses 64 KiB");
        }
        return;
      }
      if (pa == r + kRtIr0 + kIrErdp || pa == r + kRtIr0 + kIrErdp + 4) {
        const uint64_t before = erdp;
        write64(r + kRtIr0 + kIrErdp, pa, v, erdp);
        if (pa == r + kRtIr0 + kIrErdp) erdp &= ~uint64_t(kErdpEhb);
        (void)before;
        return;
      }
      if (pa == db()) {
        if (v != 0) violation("doorbell 0 with a target");
        doorbell();
        return;
      }
      return;
    }
    violation("a store outside the core, the glue and the xHCI");
  }
};

struct TestHal {
  Model &m;
  uint32_t rd(uint64_t pa) { return m.rd(pa); }
  void wr(uint64_t pa, uint32_t v) { m.wr(pa, v); }
  void delayUs(uint32_t us) { m.advance(us); }
  void sleepMs(uint32_t ms) { m.advance(1000ull * ms); }
  bool glueClocked()
  {
    const uint32_t g = m.rd(kGcc + kGccUsb30Gdsc);
    return (g & kGdscPwrOn) && !(m.rd(kGcc + kGccUsb30Master) & kCbcrClkOff) && !(m.rd(kGcc + kGccUsb30Sleep) & kCbcrClkOff) &&
           !(m.rd(kGcc + kGccCfgNocUsb3Axi) & kCbcrClkOff) && !(m.rd(kGcc + kGccAggreUsb3Axi) & kCbcrClkOff);
  }
  uint32_t memRd(uint32_t off)
  {
    if (off + 4 > m.mem.size()) {
      m.violation("CPU read outside the region");
      return 0;
    }
    uint32_t v;
    std::memcpy(&v, &m.mem[off], 4);
    return v;
  }
  void memWr(uint32_t off, uint32_t v)
  {
    if (off + 4 > m.mem.size()) {
      m.violation("CPU write outside the region");
      return;
    }
    std::memcpy(&m.mem[off], &v, 4);
  }
  void memBarrier() {}
  uint64_t dmaBus() const { return m.bus; }
};

bool clean(const Model &m)
{
  for (const std::string &v : m.violations) std::printf("  violation: %s\n", v.c_str());
  return m.violations.empty();
}

// The whole level 5 path on a model; returns the pieces for the checks.
struct Run {
  SwitchResult sw;
  XhciCaps x;
  RingLayout l;
  ResetResult reset;
  InitResult init;
  RunResult run;
  NoopResult noop;
};
Run bringUp(Model &m, const HostPolicy &policy = {})
{
  TestHal h{m};
  Run r;
  r.sw = hostSwitch(h, policy);
  if (!r.sw.ok) return r;
  r.x = readCaps(h);
  r.l = ringLayout(r.x, 8);
  Rings rings;
  rings.l = r.l;
  rings.bus = m.bus;
  if (r.l.error || r.l.bytes > m.mem.size()) return r;
  r.reset = xhciReset(h, r.x);
  if (!r.reset.ok) return r;
  r.init = xhciInit(h, r.x, rings);
  if (!r.init.ok) return r;
  r.run = xhciRun(h, r.x);
  if (!r.run.ok) return r;
  r.noop = noop(h, r.x, rings);
  return r;
}

void testSwitch()
{
  // The firmware's device mode (RUN_STOP set, override on, SUSPHY set): to host.
  Model m;
  TestHal h{m};
  const SwitchResult sw = hostSwitch(h, HostPolicy{});
  CHECK(sw.ok);
  CHECK(sw.wasRunning && sw.devHalted && sw.csftrst && !sw.gctlReset && sw.overrideCleared && sw.utmiSelected && sw.hostMode);
  CHECK(prtcap(m.gctl) == kPrtcapHost && (m.gsts & 3) == 1);
  CHECK((m.gctl & kGctlDsblClkGtng) && sw.clockGatingOff && (sw.now.gctl & kGctlDsblClkGtng));   // DWC_usb31 2.00a: STAR 4846132
  CHECK(!(m.gusb2 & (kGusb2PhySusphy | kGusb2PhyEnblslpm)) && (m.gusb2 & 0x1400) && !(m.gusb3 & kGusb3PipeSusphy));
  CHECK(m.guctl & kGuctlHstInAutoRetry);
  CHECK(m.guctl1 == (0x00040000 | kGuctl1ResumeOpmodeHsHost));
  CHECK(!(m.qsHs & kOverrideHs) && (m.qsHs & 0x10) && !(m.qsSs & kOverrideSs));
  CHECK(utmiAsPipeBits(m.qsGeneral) && !(m.qsGeneral & kQsPipeUtmiClkDis));
  CHECK(m.gevntsiz & kGevntSizIntMask);
  CHECK(!(m.dctl & kDctlRunStop));
  CHECK(m.glueStores == 5 && sw.glueStores == 5);
  CHECK(m.xhciStores == 0);
  CHECK(clean(m));
  // Order: the glue before the device soft reset, PRTCAPDIR last among the core words but GUCTL.
  int glue = -1, csftrst = -1, prtcapAt = -1;
  for (size_t i = 0; i < m.stores.size(); ++i) {
    const auto &s = m.stores[i];
    if (s.first >= kQscratch && s.first < kQscratch + 0x100 && glue < 0) glue = int(i);
    if (s.first == kDwc3 + kDctl && (s.second & kDctlCsftrst)) csftrst = int(i);
    if (s.first == kDwc3 + kGctl && prtcap(s.second) == kPrtcapHost) prtcapAt = int(i);
  }
  CHECK(glue >= 0 && csftrst > glue && prtcapAt > csftrst);
  CHECK(m.stores[size_t(prtcapAt)].second & kGctlDsblClkGtng);   // the clock gating off with the host role, not after it

  // Back to device: PRTCAPDIR device, the PHY words and the override as found.
  const BackResult b = backToDevice(h, sw, HostPolicy{});
  CHECK(b.ok && b.overrideRestored && !b.gctlReset);
  CHECK(prtcap(m.gctl) == kPrtcapDevice && m.gusb2 == sw.found.gusb2 && m.gusb3 == sw.found.gusb3 && m.guctl == sw.found.guctl);
  CHECK(m.guctl1 == sw.found.guctl1 && m.guctl1 == 0x00040000);
  CHECK(!(m.gctl & kGctlDsblClkGtng) && !(b.now.gctl & kGctlDsblClkGtng));   // as found
  {   // the clock gating comes back only after PRTCAPDIR reads device
    int device = -1, gating = -1;
    for (size_t i = 0; i < m.stores.size(); ++i) {
      const auto &s = m.stores[i];
      if (s.first != kDwc3 + kGctl) continue;
      if (prtcap(s.second) == kPrtcapDevice && device < 0 && int(i) > prtcapAt) device = int(i);
      if (int(i) > prtcapAt && !(s.second & kGctlDsblClkGtng)) gating = int(i);
    }
    CHECK(device > prtcapAt && gating >= device);
  }
  CHECK((m.qsHs & kOverrideHs) == kOverrideHs && (m.qsSs & kOverrideSs));
  CHECK(clean(m));

  // PianoDwc3's device mode leaves the clock gating off already: the switch keeps it, the way back leaves it off.
  Model g;
  g.gctl |= kGctlDsblClkGtng;
  TestHal hg{g};
  const SwitchResult sg = hostSwitch(hg, HostPolicy{});
  CHECK(sg.ok && !sg.clockGatingOff && (g.gctl & kGctlDsblClkGtng));
  CHECK(backToDevice(hg, sg, HostPolicy{}).ok && prtcap(g.gctl) == kPrtcapDevice && (g.gctl & kGctlDsblClkGtng));
  CHECK(needsClockGatingOff(0x33310000, 0x3230302a) && !needsClockGatingOff(0x33310000, 0x3139302a) &&
        !needsClockGatingOff(0x5533300a, 0x3230302a) && !needsClockGatingOff(0x33320000, 0x3230302a));

  // DWC_usb31 1.80a: the GCTL soft reset by Linux's rule, there and back; policy 0 never, 1 always.
  Model o;
  o.gversion = 0x3138302a;
  TestHal ho{o};
  const SwitchResult so = hostSwitch(ho, HostPolicy{});
  CHECK(so.ok && so.gctlReset && o.timeUs >= 150000 && !so.clockGatingOff && !(o.gctl & kGctlDsblClkGtng));   // not 2.00a
  CHECK(backToDevice(ho, so, HostPolicy{}).gctlReset);
  Model p;
  p.gversion = 0x3138302a;
  TestHal hp{p};
  HostPolicy never;
  never.coreSoftReset = 0;
  CHECK(hostSwitch(hp, never).ok && !hostSwitch(hp, never).gctlReset);
  Model a;
  TestHal ha{a};
  HostPolicy always;
  always.coreSoftReset = 1;
  CHECK(hostSwitch(ha, always).gctlReset);
  CHECK(needsGctlSoftReset(0x5533290a, 0) && needsGctlSoftReset(0x33310000, 0x3138302a) && !needsGctlSoftReset(0x33310000, 0x3139302a) &&
        !needsGctlSoftReset(0x33320000, 0));
  // UTMI-as-PIPE already selected: no glue store for it; policy off: none either.
  Model u;
  u.qsGeneral = kQsPipeUtmiClkSel | kQsPipe3PhystatusSw;
  TestHal hu{u};
  CHECK(hostSwitch(hu, HostPolicy{}).ok && u.glueStores == 2);
  Model v;
  TestHal hv{v};
  HostPolicy noUtmi;
  noUtmi.utmiAsPipe = false;
  CHECK(hostSwitch(hv, noUtmi).ok && v.glueStores == 2 && !v.qsGeneral);
  // The firmware left the device controller stopped: no RUN_STOP store, the soft reset still.
  Model s;
  s.dctl = 0;
  s.dsts = kDstsDevCtrlHlt;
  TestHal hs{s};
  const SwitchResult ss = hostSwitch(hs, HostPolicy{});
  CHECK(ss.ok && !ss.wasRunning && ss.devHalted && ss.csftrst);
  CHECK(clean(s));
}

void testGates()
{
  // The core unclocked: nothing stored, nothing of the core loaded.
  Model m;
  m.master = false;
  TestHal h{m};
  const SwitchResult sw = hostSwitch(h, HostPolicy{});
  CHECK(!sw.ok && m.stores.empty() && std::strstr(sw.why, "not powered") != nullptr);
  CHECK(clean(m));
  // The sleep clock off (the glue's): the whole switch refuses (the gate reads all four branches).
  Model s;
  s.sleep = false;
  TestHal hs{s};
  CHECK(!hostSwitch(hs, HostPolicy{}).ok && s.stores.empty());
  // A clock that drops after the first stores: the switch stops before the glue store; the model sees no glue store off-clock.
  Model d;
  d.dropClockAfterStores = 2;   // GEVNTSIZ, DCTL (RUN_STOP off): then aggre off
  TestHal hd{d};
  const SwitchResult sd = hostSwitch(hd, HostPolicy{});
  CHECK(!sd.ok && std::strstr(sd.why, "K:7dffd78b342d") != nullptr);
  CHECK(d.glueStores == 0);
  bool offClockStore = false;
  for (const auto &v : d.violations) offClockStore |= v.find("QSCRATCH") != std::string::npos;
  CHECK(!offClockStore);
  // U4 (Codex P0): and no load of the core after the clocks read off (the model counts it as a violation).
  // The model drops the clock during the third store itself (a race no read can close); after that, nothing is loaded or stored.
  CHECK(sd.clocksOff && d.violations.size() == 1 && d.violations[0] == "a store with the core unclocked");
  // An unknown IP: nothing stored.
  Model i;
  i.gsnpsid = 0x12345678;
  TestHal hi{i};
  CHECK(!hostSwitch(hi, HostPolicy{}).ok && i.stores.empty());
  // No PIPE clock: the device soft reset never clears; reported, PRTCAPDIR not touched.
  Model n;
  n.pipeClock = false;
  TestHal hn{n};
  HostPolicy noUtmi;
  noUtmi.utmiAsPipe = false;
  const SwitchResult sn = hostSwitch(hn, noUtmi);
  CHECK(!sn.ok && std::strstr(sn.why, "CSFTRST") != nullptr && prtcap(n.gctl) == kPrtcapDevice && n.xhciStores == 0);
  // The back path with the clocks off: nothing.
  Model b;
  TestHal hb{b};
  const SwitchResult sb = hostSwitch(hb, HostPolicy{});
  b.cfgNoc = false;
  const size_t before = b.stores.size();
  const size_t vb = b.violations.size();
  CHECK(!backToDevice(hb, sb, HostPolicy{}).ok && b.stores.size() == before);
  CHECK(b.violations.size() == vb);   // U4: nothing loaded from the unclocked core either
}

void testXhci()
{
  Model m;
  const Run r = bringUp(m);
  CHECK(r.sw.ok && r.x.sane && !r.l.error);
  CHECK(r.l.slots == 8 && r.l.scratchpads == 0 && r.l.bytes == 0x4000);
  CHECK(r.reset.ok && r.init.ok && r.run.ok);
  CHECK(r.init.dcbaap == m.bus && (r.init.config & 0xff) == 8 && r.init.erstba == m.bus + 0x3000);
  CHECK(r.noop.ok);
  CHECK(r.noop.trb == m.bus + 0x1000 && r.noop.completion.pointer() == r.noop.trb && r.noop.completion.code() == kCcSuccess);
  CHECK(r.noop.completion.type() == kTrbCmdCompletion);
  // The port status change of the device on port 1 came in before the completion.
  CHECK(r.noop.other == 1 && (r.noop.portEvents & 2));
  CHECK(m.erdp == m.bus + 0x2000 + 2 * 16);   // ERDP after the two events
  CHECK(m.doorbells == 1);
  CHECK(clean(m));

  // The protocol table (port 1 USB 2, port 2 USB 3); a later port status change drained.
  TestHal h{m};
  XhciCaps x = r.x;
  x.protocolCount = 2;
  x.protocols[0] = {2, 0, 1, 1, 0x20425355};
  x.protocols[1] = {3, 0x10, 2, 1, 0x20425355};
  CHECK(m.portsc[0] & kPortCcs);
  CHECK(portMajor(x, 1) == 2 && portMajor(x, 2) == 3 && portMajor(x, 3) == 0);
  portAck(h, x, 1, m.portsc[0]);
  CHECK(!(m.portsc[0] & kPortChangeBits) && (m.portsc[0] & kPortPp));
  Rings rings;
  rings.l = r.l;
  rings.bus = m.bus;
  rings.evtDeq = 2;
  uint32_t ports = 0;
  m.postEvent(1u << 24, 0, kCcSuccess << 24, trbTypeField(kTrbPortStatusChange));
  CHECK(drainEvents(h, x, rings, &ports) == 1 && (ports & 2));
  CHECK(clean(m));
  // Stop: halted and reset; then back to device.
  const StopResult st = xhciStop(h, x);
  CHECK(st.ok && (m.usbsts & kUsbStsHalted) && !m.dcbaap);
  CHECK(backToDevice(h, r.sw, HostPolicy{}).ok && prtcap(m.gctl) == kPrtcapDevice);
  CHECK(clean(m));
}

void testXhciEdges()
{
  // Scratchpads: the array and the pages handed over through DCBAA[0].
  Model s;
  s.cap[2] = 2u << 27;   // two scratchpad buffers (Lo)
  const Run rs = bringUp(s);
  CHECK(rs.l.scratchpads == 2 && rs.l.bytes == 0x6000 && rs.noop.ok);
  CHECK(clean(s));
  // Too many scratchpads: refused before anything is allocated.
  Xhci many = rs.x;
  many.cap[2] = 0x1fu << 21 | 0x1fu << 27;
  CHECK(ringLayout(many, 8).error != nullptr);
  // A wrong completion code, a silent controller.
  Model c;
  c.completionCode = kCcTrbError;
  const Run rc = bringUp(c);
  CHECK(!rc.noop.ok && rc.noop.completion.code() == kCcTrbError && std::strstr(rc.noop.why, "code") != nullptr);
  Model q;
  q.silent = true;
  const Run rq = bringUp(q);
  CHECK(!rq.noop.ok && std::strstr(rq.noop.why, "no command completion") != nullptr && rq.noop.waitedUs >= 100000);
  // A controller running when the probe starts: halted before HCRST (the model flags HCRST while running).
  Model g;
  TestHal hg{g};
  CHECK(hostSwitch(hg, HostPolicy{}).ok);
  g.usbsts = 0;
  g.cnrReads = 0;
  g.usbcmd = kUsbCmdRun;
  const Xhci xg = readCaps(hg);
  const ResetResult rg = xhciReset(hg, xg);
  CHECK(rg.ok && rg.wasRunning);
  CHECK(clean(g));
  // CNR that never clears.
  Model n;
  TestHal hn{n};
  CHECK(hostSwitch(hn, HostPolicy{}).ok);
  n.cnrReads = 1 << 30;
  const ResetResult rn = xhciReset(hn, readCaps(hn));
  CHECK(!rn.ok && std::strstr(rn.why, "CNR") != nullptr && n.xhciStores == 0);
  // No 4 KiB page size; a region not 64 KiB aligned.
  Model p;
  p.pagesize = 2;
  const Run rp = bringUp(p);
  CHECK(rp.reset.ok && !rp.init.ok && std::strstr(rp.init.why, "4 KiB") != nullptr);
  Model a;
  a.bus += 0x1000;
  const Run ra = bringUp(a);
  CHECK(!ra.init.ok && std::strstr(ra.init.why, "aligned") != nullptr);
  // Insane capability words: no layout, nothing stored in the xHCI.
  Model z;
  for (uint32_t &w : z.cap) w = 0xffffffffu;
  const Run rz = bringUp(z);
  CHECK(rz.sw.ok && !rz.x.sane && rz.l.error && z.xhciStores == 0);
}

void testRings()
{
  // 70 No-Ops: the command ring wraps through its link TRB (63 usable entries), the consumer follows; the event ring's dequeue
  // index and cycle advance.
  Model m;
  m.deviceOnPort1 = false;
  TestHal h{m};
  CHECK(hostSwitch(h, HostPolicy{}).ok);
  const Xhci x = readCaps(h);
  Rings r;
  r.l = ringLayout(x, 8);
  r.bus = m.bus;
  CHECK(xhciReset(h, x).ok && xhciInit(h, x, r).ok && xhciRun(h, x).ok);
  bool all = true;
  for (unsigned i = 0; i < 70; ++i) all &= noop(h, x, r).ok;
  CHECK(all);
  CHECK(r.cmdEnq == 70 - 63 && !r.cmdCycle);
  CHECK(r.evtDeq == 70 && r.evtCycle);
  // 300 events wrap the event ring (256 entries): the consumer's cycle toggles.
  for (unsigned i = 0; i < 230; ++i) all &= noop(h, x, r).ok;
  CHECK(all && r.evtDeq == 300 - 256 && !r.evtCycle);
  CHECK(m.erdp == m.bus + 0x2000 + 16ull * r.evtDeq);
  CHECK(clean(m));
}

void testNeutral()
{
  // The PORTSC write-back mask: change bits, PED and PR/WPR never carried over.
  const uint32_t v = kPortCcs | kPortPed | kPortPp | 3u << 10 | 5u << 5 | kPortCsc | kPortPrc | kPortPr | kPortWpr | kPortWce;
  const uint32_t n = portNeutral(v);
  CHECK((n & kPortCcs) && (n & kPortPp) && (n & kPortWce) && portSpeed(n) == 3 && portLinkState(n) == 5);
  CHECK(!(n & (kPortPed | kPortCsc | kPortPrc | kPortPr | kPortWpr)));
  CHECK(hcsScratchpads(0x1fu << 27) == 31 && hcsScratchpads(1u << 21) == 32 && hcsErstMax(0x20) == 4);
}

// ---------------------------------------------------------------------------------------------------- U4 additions (ours)
// The kernel's Hal shape: every store asks h2WriteRefused first (Y700UsbHostH2.cpp KernelHal::wr).
struct CheckHal : TestHal {
  H2Bases b;
  std::vector<std::string> refused;
  unsigned xhciStores = 0;
  // Round 8: what the newest load of each state register said; every xHCI access and the device soft reset must agree with it (broken: the first
  // that did not). And a fault: the glitchAt-th load of glitchReg reads with the bits of glitchXor flipped (that one load, or from then on).
  uint32_t lastGsts = 0, lastGctl = 0, lastDctl = 0, lastDsts = 0, lastCmd = 0, lastSts = 0;
  uint64_t glitchReg = 0;
  uint32_t glitchXor = 0;
  unsigned glitchAt = 0, glitchLoads = 0;
  bool glitchStays = false, returning = false;   // returning: a GCTL store asked for the device role: no later one may ask for another
  std::string broken{};
  void must(bool ok, const char *what)
  {
    if (!ok && broken.empty()) broken = what;
  }
  uint64_t lastLoad = 0;   // of the core, not GCC
  uint32_t look(uint64_t pa, uint32_t v)
  {
    if (pa >= kXhci && pa < kXhci + 0x100000) lastLoad = pa;
    if (pa == glitchReg && ++glitchLoads && glitchAt && (glitchLoads == glitchAt || (glitchStays && glitchLoads > glitchAt))) v ^= glitchXor;
    if (pa == kDwc3 + kGsts) lastGsts = v;
    if (pa == kDwc3 + kGctl) lastGctl = v;
    if (pa == kDwc3 + kDctl) lastDctl = v;
    if (pa == kDwc3 + kDsts) lastDsts = v;
    if (b.op && pa == b.op + kOpUsbCmd) lastCmd = v;
    if (b.op && pa == b.op + kOpUsbSts) lastSts = v;
    if (pa >= kXhci && pa < kXhci + kXhciBytes) must((lastGsts & 3) == 1 && prtcap(lastGctl) == kPrtcapHost, "an xHCI load, host mode not the last look");
    return v;
  }
  void agree(uint64_t pa, uint32_t v)
  {
    if (pa == kDwc3 + kGctl) {
      if (prtcap(v) == kPrtcapDevice) returning = true;
      else must(!returning, "a GCTL store out of the device role on the way back");
    }
    if (pa == kDwc3 + kDctl) must(!(lastDctl & kDctlRunStop) && (lastDsts & kDstsDevCtrlHlt), "the soft reset of a device side not halted");
    if (pa < kXhci || pa >= kXhci + kXhciBytes) return;
    must((lastGsts & 3) == 1 && prtcap(lastGctl) == kPrtcapHost, "an xHCI store, host mode not the last look");
    must(!(lastCmd & kUsbCmdHcrst) && !(lastSts & kUsbStsCnr), "an xHCI store, HCRST or CNR in the last look");
    const bool halted = (lastSts & kUsbStsHalted) != 0;
    if (pa == b.op + kOpUsbCmd) must(!v || halted, "RUN or HCRST, not halted in the last look");
    else if (pa == b.op + kOpConfig || (pa >= b.op + kOpCrcr && pa < b.op + kOpCrcr + 8) || (pa >= b.op + kOpDcbaap && pa < b.op + kOpDcbaap + 8))
      must(halted, "CONFIG, CRCR or DCBAAP, not halted in the last look");
    else if (pa == b.db) must(!halted, "the doorbell, halted in the last look");
  }
  unsigned loads = 0, onesAt = 0;      // a fault: the onesAt-th load of the core reads all ones
  uint32_t rd(uint64_t pa)
  {
    const uint32_t v = TestHal::rd(pa);
    if (++loads != onesAt) return look(pa, v);
    m.storesAtOff = m.stores.size();
    return 0xffffffffu;
  }
  unsigned asked = 0, refuseAt = 0;   // a fault: the refuseAt-th store is refused whatever it is
  void setBases(const H2Bases &n) { b = n; }
  unsigned refusals() const { return unsigned(refused.size()); }
  void wr(uint64_t pa, uint32_t v)
  {
    if (++asked == refuseAt) {
      refused.push_back("made up");
      m.storesAtOff = m.stores.size();
      return;
    }
    const uint32_t now = h2IsPortsc(pa, b) ? rd(pa) : 0xffffffffu;
    if (const char *why = h2WriteRefused(pa, v, b, now)) {
      char line[160];
      std::snprintf(line, sizeof line, "%#llx <- %08x: %s", (unsigned long long)pa, v, why);
      refused.push_back(line);
      return;
    }
    agree(pa, v);
    TestHal::wr(pa, v);
    if (pa >= kXhci && pa < kXhci + kXhciBytes) ++xhciStores;
  }
};
// One session: the kext's hostSession (Y700UsbHostH2Session.h) on the model, with an Env that keeps what the kext prints.
struct Session {
  SwitchResult sw;
  XhciCaps x;
  RingLayout l;
  ResetResult rs;
  InitResult in;
  RunResult rr;
  NoopResult np;
  StopResult st;
  BackResult b;
  bool stopRan = false, backRan = false;
  unsigned portLines = 0, reclaims = 0, blocked = 0, loads = 0, glitchLoads = 0;
  uint64_t lastLoad = 0;
  std::string why, broken;
  Outcome o;
  std::vector<std::string> refused;
  bool is(const char *field, const char *want) const { return std::strcmp(field, want) == 0; }
};
struct TestEnv {
  Model &m;
  Session &s;
  bool dma = true;
  uint64_t nowMs() { return m.timeUs / 1000; }
  bool dmaAlloc(uint32_t bytes) { return dma && bytes == kDmaBytes; }
  const char *reclaim()
  {
    ++s.reclaims;
    return m.coreOn() && y700usb::handoffDeviceMode(m.gctl, m.gsts) ? "device" : "failed";   // Y700Usb's own look before its bring-up
  }
  void text(const char *what, const char *more) { s.why += std::string(what) + more + "\n"; }
  void pinned(const char *why) { s.why += std::string("PINNED: ") + why + "\n"; }
  void switched(const SwitchResult &v) { s.sw = v; }
  void caps(const XhciCaps &x, const RingLayout &l) { s.x = x, s.l = l; }
  void reset(const ResetResult &v) { s.rs = v; }
  void init(const InitResult &v) { s.in = v; }
  void run(const RunResult &v) { s.rr = v; }
  void noop(const NoopResult &v) { s.np = v; }
  void port(const XhciCaps &, unsigned, uint32_t, bool, uint64_t) { ++s.portLines; }
  void watched(const char *, uint32_t, const Outcome &) {}
  void stopped(const StopResult &v) { s.st = v, s.stopRan = true; }
  void back(const BackResult &v) { s.b = v, s.backRan = true; }
};
struct Glitch {
  uint64_t reg = 0;
  uint32_t flip = 0;
  unsigned at = 0;
  bool stays = false;
};
Session session(Model &m, uint32_t seconds = 5, bool dma = true, unsigned refuseAt = 0, unsigned onesAt = 0, const Glitch &g = {})
{
  ClockLatch<CheckHal> h{{{m}, {}, {}}};
  h.refuseAt = refuseAt;
  h.onesAt = onesAt;
  h.glitchReg = g.reg, h.glitchXor = g.flip, h.glitchAt = g.at, h.glitchStays = g.stays;
  Session s;
  TestEnv e{m, s, dma};
  hostSession(h, e, s.o, seconds);
  s.refused = h.refused;
  s.blocked = h.blocked;
  s.loads = h.loads;
  s.glitchLoads = h.glitchLoads;
  s.broken = h.broken;
  s.lastLoad = h.lastLoad;
  if (!s.broken.empty()) std::printf("  broken: %s (reg %#llx ^ %08x at %u%s)\n", s.broken.c_str(), (unsigned long long)g.reg, g.flip, g.at, g.stays ? " on" : "");
  CHECK(s.broken.empty());
  if (!refuseAt && !onesAt)
    for (const std::string &l : s.refused) std::printf("  refused: %s\n", l.c_str());
  return s;
}

// Reference A's model (no scratchpads) brought to the start a session needs: this tablet's IP, register layout, halted, UTMI as PIPE.
Model running()
{
  Model m;
  m.gsnpsid = 0x33313130;
  m.dctl = 0;
  m.dsts = kDstsDevCtrlHlt;
  m.qsGeneral = kQsPipeUtmiClkSel | kQsPipe3PhystatusSw;
  m.cap[0] = 0x01100030;
  m.cap[4] |= 1;   // AC64
  m.cap[5] = 0x2000;
  m.cap[6] = 0x1000;
  return m;
}

void testWriteList()
{
  // The whole session, every store in the list.
  Model m = running();
  const Session s = session(m);
  CHECK(s.sw.ok && s.np.ok && s.st.ok && s.b.ok && s.is(s.o.watch, "ok") && s.is(s.o.reclaim, "device") && !s.o.pinned);
  CHECK(s.refused.empty());
  CHECK(clean(m));
  // One by one.
  Model z = running();
  TestHal hz{z};
  const XhciCaps x = readCaps(hz);
  const H2Bases b = h2Bases(x), none;
  CHECK(b.op == 0x0a600030 && b.rt == 0x0a601000 && b.db == 0x0a602000 && b.ports == 2);
  CHECK(!h2WriteRefused(kDwc3 + kDctl, kDctlCsftrst, b) && h2WriteRefused(kDwc3 + kDctl, kDctlRunStop, b));
  CHECK(!h2WriteRefused(kDwc3 + kGevntSiz, kGevntSizIntMask | 0x1000, b) && h2WriteRefused(kDwc3 + kGevntSiz, 0x1000, b));
  CHECK(h2WriteRefused(kDwc3 + kDctl, 0, b) && h2WriteRefused(kDwc3 + kDctl, kDctlCsftrst | 1u << 5, b));   // only the soft reset
  CHECK(h2WriteRefused(kDwc3 + kGctl, 0x1000 | kGctlCoreSoftReset, b) && h2WriteRefused(kDwc3 + kGctl, 0x3000, b) && h2WriteRefused(kDwc3 + kGctl, 0, b));
  CHECK(h2WriteRefused(kQscratch + kQsGeneralCfg, 0x0d, b) != nullptr);                                    // round 5 P0-1
  CHECK(!h2WriteRefused(kDwc3 + kGctl, 0x1000, b) && !h2WriteRefused(kDwc3 + kGuctl1, 0, b) && !h2WriteRefused(kQscratch + kQsHsPhyCtrl, 0, b));
  CHECK(h2WriteRefused(kDwc3 + kGsbusCfg0, 0, b) && h2WriteRefused(kDwc3 + 0xc400, 0, b) && h2WriteRefused(kDwc3 + 0xc704 + 2, 0, b));
  CHECK(h2WriteRefused(kGcc + kGccUsb30Gdsc, 0, b) && h2WriteRefused(kTlmm + kGpio29Ctl, 0, b) && h2WriteRefused(kSmmu + 0xc00, 0, b));
  CHECK(h2WriteRefused(kQmp, 0, b) && h2WriteRefused(kQscratch + 0x00, 0, b));
  CHECK(h2WriteRefused(b.op + kOpUsbCmd, kUsbCmdRun, none) != nullptr);   // no xHCI store before the caps
  CHECK(!h2WriteRefused(b.op + kOpUsbCmd, 0, b) && !h2WriteRefused(b.op + kOpUsbCmd, kUsbCmdHcrst, b) && h2WriteRefused(b.op + kOpUsbCmd, 0xfffffff3u, b) &&
        h2WriteRefused(b.op + kOpUsbCmd, kUsbCmdRun | kUsbCmdHcrst, b) && !h2WriteRefused(b.op + kOpUsbCmd, kUsbCmdRun, b) && h2WriteRefused(b.op + kOpUsbCmd, kUsbCmdRun | kUsbCmdInte, b));
  CHECK(h2WriteRefused(b.op + kOpUsbSts, 0, b) && h2WriteRefused(b.op + kOpDnCtrl, 0, b) && h2WriteRefused(b.op + kOpPageSize, 0, b));
  // PORTSC (round 2 P0-5): change bits cleared, the kept bits as they read; no power on or off, reset, disable, link request.
  const uint64_t ps = b.op + kOpPortBase;
  const uint32_t pp = kPortPp;
  CHECK(h2IsPortsc(ps, b) && ps == 0x0a600430 && !h2IsPortsc(ps + 0x10, b) && !h2IsPortsc(ps + 0x20, b) && !h2IsPortsc(ps + 4, b) && !h2IsPortsc(ps, none));
  CHECK(!h2WriteRefused(ps, pp | kPortCsc, b, pp | kPortCsc | kPortCcs) && h2WriteRefused(ps + 0x10, pp | kPortChangeBits, b, pp));
  CHECK(h2WriteRefused(ps, pp, b, pp) && h2WriteRefused(ps, pp, b, 0));                          // no change bit: nothing to acknowledge
  CHECK(h2WriteRefused(ps, pp | kPortCsc, b, kPortCsc) && h2WriteRefused(ps, kPortCsc, b, pp | kPortCsc));   // power on, power off
  CHECK(h2WriteRefused(ps, pp | kPortCsc | kPortWce, b, pp | kPortCsc) && h2WriteRefused(ps, pp | kPortCsc | 1u << 14, b, pp | kPortCsc));
  for (uint32_t bad : {kPortPed, kPortPr, kPortWpr, kPortLws}) CHECK(h2WriteRefused(ps, pp | kPortCsc | bad, b, pp | kPortCsc | bad) != nullptr);
  CHECK(h2WriteRefused(ps, pp | kPortCsc, b) != nullptr);                                        // the register not read
  CHECK(h2WriteRefused(ps + 0x20, pp | kPortCsc, b, pp) != nullptr);                             // port 3 of 2
  CHECK(h2WriteRefused(b.op + kOpPortBase + 4, 0, b));            // PORTPMSC
  CHECK(!h2WriteRefused(b.rt + kRtIr0 + kIrIman, kImanIp, b) && h2WriteRefused(b.rt + kRtIr0 + kIrIman, kImanIe, b));
  CHECK(h2WriteRefused(b.rt + kRtIr0 + kIrImod, 0, b) && h2WriteRefused(b.rt + kRtIr0 + 0x20 + kIrErstsz, 1, b));   // IMOD; interrupter 1
  CHECK(!h2WriteRefused(b.db, 0, b) && h2WriteRefused(b.db, 1, b) && h2WriteRefused(b.db + 4, 0, b));
  CHECK(clean(z));
}

// This tablet: the words H1 read (12-15) with Y700Usb's device mode on top, released by the hand-off.
Model tablet()
{
  Model m;
  m.gsnpsid = 0x33313130;
  m.gversion = 0x3230302a;
  m.gctl = 0x00102005;   // PRTCAPDIR 2, DSBLCLKGTNG already set (as found by H1)
  m.gsts = 0x7e800000;
  m.guctl = 0x0d014802;
  m.guctl1 = 0x81601808;
  m.gusb2 = 0x00102400;
  m.gusb3 = 0x0b081402;
  m.gevntsiz = kGevntSizIntMask | 0x1000;   // Y700Usb: polled
  m.dctl = 0x10f00000;                      // released: RUN_STOP 0
  m.dsts = 0x00d24b64;                      // DEVCTRLHLT
  m.qsGeneral = 0x0000000d;                 // Y700Usb: UTMI as PIPE
  m.qsHs = kQsUtmiOtgVbusValid | kQsSwSessvldSel;   // Y700Usb: setSessionValid
  m.qsSs = kQsLane0PwrPresent;
  const uint32_t caps[8] = {0x01200030, 0x02000340, 0x140000f1, 0x0200000a, 0x0118ffc5, 0x00002000, 0x00001000, 0x0000003f};
  std::memcpy(m.cap, caps, sizeof caps);
  m.portsc[0] = m.portsc[1] = kPortPp;
  m.ext[kXhci + 0x460] = 0x02000402;   // USB 2.00, next +0x10
  m.ext[kXhci + 0x468] = 0x00180101;   // port 1, 1 port (HLC/BLC bits as a DWC3 shows them)
  m.ext[kXhci + 0x470] = 0x03100002;   // USB 3.10, last
  m.ext[kXhci + 0x478] = 0x00000102;   // port 2, 1 port
  return m;
}

void testTablet()
{
  Model m = tablet();
  const Session s = session(m);
  CHECK(s.sw.ok && !s.sw.wasRunning && s.sw.devHalted && s.sw.csftrst);
  CHECK(!s.sw.gctlReset);                            // DWC_usb31 2.00a: no GCTL soft reset (step 7 skipped)
  CHECK(!s.sw.clockGatingOff && (s.sw.now.gctl & kGctlDsblClkGtng));   // already off: kept, not counted as the switch's
  CHECK(s.sw.overrideCleared && !s.sw.utmiSelected && s.sw.glueStores == 2);   // step 4 only; step 5 not needed
  CHECK(prtcap(s.sw.now.gctl) == kPrtcapHost && (s.sw.now.gsts & 3) == 1);
  CHECK(s.x.sane && s.x.maxSlots == 64 && s.x.maxPorts == 2 && s.x.ac64 && s.x.csz && !s.x.ppc && s.x.capLength == 0x30);
  CHECK(s.x.protocolCount == 2 && portMajor(s.x, 1) == 2 && portMajor(s.x, 2) == 3);
  CHECK(s.l.scratchpads == 2 && s.l.bytes == 0x6000 && s.l.slots == 8);
  CHECK(s.rs.ok && s.in.ok && s.rr.ok && s.np.ok);
  CHECK(s.o.usb2Port == 1 && s.o.seen == 2);         // the dock on port 1 (USB 2)
  CHECK(s.st.ok && s.b.ok && s.b.deviceMode && !s.b.gctlReset && s.b.overrideRestored);
  CHECK(s.is(s.o.watch, "ok") && s.is(s.o.stop, "ok") && s.is(s.o.back, "ok") && s.is(s.o.reclaim, "device") && !s.o.pinned && s.reclaims == 1);
  CHECK(m.gctl == 0x00102005 && m.gusb2 == 0x00102400 && m.gusb3 == 0x0b081402 && m.guctl == 0x0d014802 && m.guctl1 == 0x81601808);
  CHECK(m.qsHs == (kQsUtmiOtgVbusValid | kQsSwSessvldSel) && m.qsSs == kQsLane0PwrPresent && m.qsGeneral == 0x0000000d);
  CHECK(!(m.dctl & kDctlRunStop));                   // the device is Y700Usb's to start again (the reclaim)
  CHECK(s.refused.empty());
  CHECK(clean(m));
  // The stores of the session, in order, and nothing else: the D2 list of docs/status/u4.md.
  unsigned dwc = 0, glue = 0, xhci = 0;
  for (const auto &st : m.stores) {
    if (st.first >= kQscratch && st.first < kQscratch + 0x100) ++glue;
    else if (st.first >= kDwc3 + 0xc000) ++dwc;
    else ++xhci;
  }
  CHECK(glue == 4);   // override off (2), restored (2)
  std::printf("     tablet session: %zu stores (%u DWC3, %u QSCRATCH, %u xHCI)\n", m.stores.size(), dwc, glue, xhci);
  if (gDumpStores)
    for (const auto &st : m.stores) std::printf("     store %#llx <- %08x\n", (unsigned long long)st.first, st.second);
  // Y700Usb did not halt (unsafe would have stopped the hand-off; the switch refuses on its own too).
  Model r = tablet();
  r.dctl = kDctlRunStop | 0x00f00000;
  r.dsts = 0;
  r.deviceCanHalt = false;
  const Session sr = session(r);
  CHECK(!sr.sw.ok && sr.sw.glueStores == 0 && prtcap(r.gctl) == kPrtcapDevice && r.xhciStores == 0);
}

void testProtocols()
{
  Model m = tablet();
  TestHal h{m};
  CHECK(hostSwitch(h, HostPolicy{}).ok);
  XhciCaps x = readCaps(h);
  walkProtocols(h, x);
  CHECK(x.protocolCount == 2 && x.protocols[0].major == 2 && x.protocols[0].portOffset == 1 && x.protocols[1].major == 3 && x.protocols[1].minor == 0x10);
  // An endless chain (next = 1 dword each time) stops after kXcapMaxWalk entries.
  m.ext.clear();
  for (uint32_t i = 0; i < 100; ++i) m.ext[kXhci + 0x460 + 4 * i] = 0x00000101u;
  walkProtocols(h, x);
  CHECK(x.protocolCount == 0);
  // All ones (unclocked): nothing.
  m.ext.clear();
  m.ext[kXhci + 0x460] = 0xffffffffu;
  walkProtocols(h, x);
  CHECK(x.protocolCount == 0);
  // More than eight protocol entries: the table keeps eight.
  m.ext.clear();
  for (uint32_t i = 0; i < 12; ++i) m.ext[kXhci + 0x460 + 16 * i] = 0x02000402u;
  walkProtocols(h, x);
  CHECK(x.protocolCount == 8);
}

// Codex round 2: the kext's session under faults. After each: no violation (the model counts an access to the unclocked core, an xHCI store
// while HCRST or CNR is set, a PORTSC store that is not an acknowledgement, a device register loaded in host mode).
void testFaults()
{
  // P0-3: the clocks go off during a watch sleep with an event pending, and are back before the cleanup looks: no ERDP store, nothing at all
  // after that, pinned, no reclaim.
  {
    Model m = tablet();
    m.eventAt = m.clockOffAt = 2200000;
    m.clockOnAt = 2900000;
    const Session s = session(m);
    CHECK(s.is(s.o.watch, "clocks-off") && s.o.pinned && !s.stopRan && !s.backRan && !s.reclaims);
    CHECK(m.clocksWentOff && m.stores.size() == m.storesAtOff && clean(m));
  }
  // The latch itself: a later look that reads on does not bring the controller back.
  {
    Model m;
    ClockLatch<CheckHal> h{{{m}, {}, {}}};
    CHECK(h.glueClocked());
    m.aggre = false;
    CHECK(!h.glueClocked());
    m.aggre = true;
    CHECK(!h.glueClocked() && h.rd(kDwc3 + kGctl) == 0xffffffffu && h.blocked == 1);
    h.wr(kDwc3 + kGctl, 0);
    CHECK(m.stores.empty() && h.blocked == 2);
    // An event pending with the clocks off: drained without its ERDP store (ackEvents' own look), on a Hal without the latch too.
    Model a;
    const Run r = bringUp(a);
    TestHal ha{a};
    Rings rings;
    rings.l = r.l;
    rings.bus = a.bus;
    a.aggre = false;
    const size_t n = a.stores.size();
    ackEvents(ha, r.x, rings);
    CHECK(a.stores.size() == n && clean(a));
  }
  // The first look of the switch fails: latched as a clock loss, no reclaim.
  {
    Model m = tablet();
    m.master = false;
    const Session s = session(m);
    CHECK(!s.sw.ok && s.sw.clocksOff && s.o.pinned && !s.reclaims && m.stores.empty() && clean(m));
  }
  // The clocks off at every wait of the session in turn, on both models, and on again at the next wait or never: always pinned, not a store
  // or a load after it, no reclaim.
  for (int which = 0; which < 4; ++which) {
    auto make = [&]() { return which & 1 ? running() : tablet(); };
    Model whole = make();
    CHECK(!session(whole, 2).o.pinned);
    unsigned bad = 0;
    for (unsigned w = 1; w <= whole.waits; ++w) {
      Model m = make();
      m.clockOffWait = w;
      m.clockOnWait = which & 2 ? w + 1 : 0;
      const Session s = session(m, 2);
      if (!m.clocksWentOff || !s.o.pinned || s.reclaims || m.stores.size() != m.storesAtOff || !m.violations.empty()) {
        std::printf("  clocks off at wait %u of %u: pinned %u reclaims %u stores %zu/%zu\n", w, whole.waits, s.o.pinned, s.reclaims, m.stores.size(), m.storesAtOff);
        (void)clean(m);
        ++bad;
      }
    }
    CHECK(whole.waits >= 12 && bad == 0);
  }
  // P0-4: the first reset's HCRST (then its CNR) never clears: one USBCMD store in the whole session, the HCRST itself; pinned.
  for (int which = 0; which < 2; ++which) {
    Model m = tablet();
    (which ? m.stuckCnr : m.stuckHcrst) = 1;
    const Session s = session(m);
    unsigned cmd = 0;
    for (const auto &st : m.stores) cmd += st.first == m.op() + kOpUsbCmd;
    CHECK(!s.rs.ok && s.stopRan && !s.st.ok && s.st.stores == 0 && cmd == 1 && s.o.pinned && !s.backRan && !s.reclaims);
    CHECK(m.resets == 1 && clean(m));
    // It clears while the stop waits: then the stop runs, and the way back.
    Model l = tablet();
    (which ? l.stuckCnr : l.stuckHcrst) = 1;
    l.unstickAt = 1400000;
    const Session sl = session(l);
    CHECK(!sl.rs.ok && sl.st.ok && sl.st.readyUs > 0 && l.resets == 2 && !sl.o.pinned && sl.b.ok && sl.reclaims == 1 && clean(l));
    // The stop's own reset does not end: not ok, pinned, the DMA kept.
    Model e = tablet();
    (which ? e.stuckCnr : e.stuckHcrst) = 2;
    const Session se = session(e);
    CHECK(se.is(se.o.watch, "ok") && !se.st.ok && se.is(se.o.stop, "FAIL") && se.o.pinned && !se.backRan && !se.reclaims && clean(e));
  }
  {   // the one USBCMD store helper: nothing while CNR or HCRST is set
    Model m;
    TestHal h{m};
    CHECK(hostSwitch(h, HostPolicy{}).ok);
    const XhciAt at = xhciAt(readCaps(h));
    m.stuck = true;   // CNR stays
    CHECK(!storeUsbCmd(h, at, kUsbCmdRun) && m.xhciStores == 0);
    m.usbsts = kUsbStsHalted;
    m.usbcmd = kUsbCmdHcrst;
    m.stuckHcrst = m.resets = 1;
    CHECK(!storeUsbCmd(h, at, kUsbCmdRun) && m.xhciStores == 0 && clean(m));
  }
  {   // ok only with CNR read clear after the stop's HCRST
    Model m = tablet();
    const Session s = session(m);
    CHECK(s.st.ok && !(m.usbsts & kUsbStsCnr) && !(m.usbcmd & kUsbCmdHcrst) && (s.st.usbsts & kUsbStsHalted) && !(s.st.usbsts & kUsbStsCnr));
  }
  // P0-5: an xHCI with port power control: not one xHCI store, back to device, reclaimed.
  {
    Model m = tablet();
    m.cap[4] |= 1u << 3;
    const Session s = session(m);
    CHECK(s.sw.ok && s.x.ppc && m.xhciStores == 0 && !s.stopRan && s.b.ok && s.reclaims == 1 && s.is(s.o.noop, "-"));
    CHECK(s.why.find("PPC") != std::string::npos && clean(m));
  }
  // Round 3 P0-2: any other register layout, one word at a time: no xHCI store, and the write list lets none through.
  for (int which = 0; which < 6; ++which) {
    Model m = tablet();
    if (which == 5) m.cap[4] &= ~1u;     // AC64 clear, the model's DMA region above 4 GiB (round 4 P0-3)
    if (which == 0) m.cap[0] = 0x01200020;
    if (which == 1) m.cap[6] = 0x2000;   // the interrupter over the doorbells
    if (which == 2) m.cap[5] = 0x3000;
    if (which == 3) m.cap[1] = 0x01000340;
    if (which == 4) m.cap[1] = 0x03000340;
    const Session s = session(m);
    CHECK(s.x.sane && !h2Bases(s.x).op && s.why.find("approved write list") != std::string::npos);
    CHECK(m.xhciStores == 0 && !s.stopRan && s.b.ok && s.reclaims == 1 && clean(m));
  }
  // Round 6 P0-2: an xHCI found with HSEE (and INTE) set: the reset really runs, the bits are cleared, nothing is refused.
  {
    Model m = tablet();
    m.usbcmd = kUsbCmdHsee | kUsbCmdInte;
    const Session s = session(m);
    CHECK(s.rs.ok && m.resets == 2 && s.refused.empty() && s.is(s.o.watch, "ok") && s.reclaims == 1 && clean(m));
  }
  // Each store of the session refused in turn: not one store after it, pinned, no reclaim.
  {
    Model whole = tablet();
    (void)session(whole, 2);
    const unsigned n = unsigned(whole.stores.size());
    CHECK(n == 35);
    for (unsigned i = 1; i <= n; ++i) {
      Model m = tablet();
      const Session s = session(m, 2, true, i);
      CHECK(s.refused.size() == 1 && m.stores.size() == i - 1 && m.storesAtOff == i - 1 && s.o.pinned && !s.reclaims && m.violations.empty());
    }
  }
  // Round 7: each load of the core reading all ones in turn: not one store after it, pinned, no reclaim.
  {
    Model whole = tablet();
    const unsigned n = session(whole, 2).loads;
    unsigned bad = 0;
    for (unsigned i = 1; i <= n; ++i) {
      Model m = tablet();
      const Session s = session(m, 2, true, 0, i);
      if (m.stores.size() != m.storesAtOff || !s.o.pinned || s.reclaims || !m.violations.empty()) {
        std::printf("  all ones at load %u of %u: stores %zu/%zu pinned %u reclaims %u\n", i, n, m.stores.size(), m.storesAtOff, s.o.pinned, s.reclaims);
        ++bad;
      }
    }
    CHECK(n > 100 && bad == 0);
  }
  // Round 8: every load of a state register contradicting the one before it, once or from then on: no store and no xHCI load against the newest
  // look (CheckHal::agree, look); and after a bad look that stays the session does not call itself good.
  {
    const uint64_t op = kXhci + 0x30;
    const Glitch kinds[] = {{kDwc3 + kGsts, 1}, {kDwc3 + kGctl, 3u << 12}, {kDwc3 + kDctl, kDctlRunStop}, {kDwc3 + kDsts, kDstsDevCtrlHlt},
                            {op + kOpUsbCmd, kUsbCmdHcrst}, {op + kOpUsbSts, kUsbStsHalted}, {op + kOpUsbSts, kUsbStsCnr}, {op + kOpUsbSts, kUsbStsHalted | kUsbStsCnr}};
    unsigned runs = 0, lost = 0;
    for (bool gating : {false, true})   // round 9 P0-3: also with DSBLCLKGTNG found clear: the way back then restores it with one more GCTL store
    for (Glitch g : kinds) {
      const auto start = [&] {
        Model t = tablet();
        if (gating) t.gctl &= ~kGctlDsblClkGtng;
        return t;
      };
      Model whole = start();
      const unsigned n = session(whole, 2, true, 0, 0, g).glitchLoads;
      CHECK(n > 0);
      for (g.at = 1; g.at <= n; ++g.at)
        for (bool stays : {false, true}) {
          g.stays = stays;
          Model m = start();
          const Session s = session(m, 2, true, 0, 0, g);
          CHECK(m.violations.empty() && s.refused.empty());
          if (s.reclaims) CHECK(prtcap(m.gctl) == kPrtcapDevice);
          if (s.backRan && s.b.roleLost) {
            CHECK(gating && s.o.pinned && !s.reclaims && !s.b.overrideRestored && s.b.glueStores == 0 && m.stores.back().first != kDwc3 + kGctl);
            ++lost;
          }
          ++runs;
        }
    }
    CHECK(lost == 6);   // the restoring store's own load (the 6th of GCTL) wrong once, or wrong from any of the loads 2 to 6 on
    std::printf("     contradicting looks: %u sessions\n", runs);
    Model m = tablet();   // and without a fault: restored as found
    m.gctl &= ~kGctlDsblClkGtng;
    const uint32_t found = m.gctl;
    const Session s = session(m, 2);
    CHECK(s.sw.clockGatingOff && s.b.ok && m.gctl == found && s.reclaims == 1 && !s.o.pinned && clean(m));
  }
  // Round 9: the device soft reset never ends: pinned at once: no load, no store, no way back, no reclaim after the timeout.
  {
    Model m = tablet();
    m.pipeClock = false;
    const Session s = session(m);
    CHECK(!s.sw.ok && s.sw.resetStuck && s.o.pinned && !s.stopRan && !s.backRan && !s.reclaims && s.is(s.o.back, "-") && s.is(s.o.reclaim, "-"));
    CHECK(m.stores.back().first == kDwc3 + kDctl && m.stores.back().second & kDctlCsftrst && s.lastLoad == kDwc3 + kDctl && clean(m));
  }
  // Round 5 P0-1: any start the approved table was not made for: not one store, the controller given back.
  for (int which = 0; which < 6; ++which) {
    Model m = tablet();
    if (which == 0) m.qsGeneral = 0;
    if (which == 1) m.qsGeneral |= kQsPipeUtmiClkDis;
    if (which == 2) m.gversion = 0x3138302a;
    if (which == 3) m.gsnpsid = 0x33320000;
    if (which == 4) m.dctl |= kDctlRunStop;
    if (which == 5) m.dsts = 0, m.deviceCanHalt = false;
    const Session s = session(m);
    CHECK(!s.sw.ok && m.stores.empty() && s.is(s.o.back, "not-needed") && s.reclaims == 1 && s.refused.empty() && clean(m));
  }
  // Round 4 P0-2: a change on port 2 is reported once and never acknowledged; port 1's is.
  {
    Model m = tablet();
    m.port2At = 2200000;
    const Session s = session(m);
    unsigned one = 0, two = 0;
    for (const auto &st : m.stores) one += st.first == 0x0a600430, two += st.first == 0x0a600440;
    CHECK(s.is(s.o.watch, "ok") && one == 1 && two == 0 && s.o.changes == 1 && s.o.seen == 6 && s.refused.empty() && clean(m));
  }
  // P1-6: the controller halts, or CNR comes, by itself during the watch; also within the last interval.
  for (uint64_t at : {2200000ull, 4900000ull}) {
    Model m = tablet();
    m.haltAt = at;
    const Session s = session(m);
    CHECK(s.np.ok && s.is(s.o.watch, "halted") && s.st.ok && s.b.ok && s.reclaims == 1 && clean(m));
  }
  {
    Model m = tablet();
    m.hseAt = 2200000;
    const Session s = session(m);
    CHECK(s.is(s.o.watch, "HSE") && s.st.ok && s.b.ok && s.reclaims == 1 && clean(m));
    Model n = tablet();
    n.cnrAt = 2200000;
    const Session sn = session(n);
    CHECK(sn.is(sn.o.watch, "not-ready") && !sn.st.ok && sn.st.stores == 0 && sn.o.pinned && !sn.reclaims && clean(n));
  }
  // P1-7: GCTL takes the device role, GSTS.CURMOD stays host: not back, no further store, no device register, no reclaim.
  {
    Model m = tablet();
    m.curmodStuck = true;
    const Session s = session(m);
    CHECK(s.st.ok && s.backRan && !s.b.ok && !s.b.deviceMode && prtcap(m.gctl) == kPrtcapDevice && s.is(s.o.back, "FAIL") && !s.reclaims);
    CHECK(!m.stores.empty() && m.stores.back().first == kDwc3 + kGctl && clean(m));
    // Not the device role at the start: nothing stored.
    Model h = tablet();
    h.gctl = (h.gctl & ~kGctlPrtcapMask) | kPrtcapHost << kGctlPrtcapShift;
    h.gsts |= 1;
    const Session sh = session(h);
    CHECK(!sh.sw.ok && h.stores.empty() && sh.is(sh.o.back, "not-needed") && sh.is(sh.o.reclaim, "failed") && clean(h));
    // Round 3 P0-1: PRTCAPDIR device but CURMOD host, the halt bit set: nothing stored, no device register loaded (the model counts one).
    Model c = tablet();
    c.gsts |= 1;
    const Session sc = session(c);
    CHECK(!sc.sw.ok && c.stores.empty() && sc.is(sc.o.back, "not-needed") && sc.is(sc.o.reclaim, "failed") && clean(c));
  }
  // No DMA region; a No-Op that never completes: the way back as usual.
  {
    Model m = tablet();
    const Session s = session(m, 5, false);
    CHECK(m.xhciStores == 0 && !s.stopRan && s.b.ok && s.reclaims == 1 && clean(m));
    Model q = tablet();
    q.silent = true;
    const Session sq = session(q);
    CHECK(sq.is(sq.o.noop, "FAIL") && sq.st.ok && sq.b.ok && sq.reclaims == 1 && clean(q));
  }
}

// The worker's side of the word as Y700Usb runs it: takes a release, ends it, then takes reclaims while parked. One step per call, so the
// test can put the borrower's steps between any two. The halt is one step too.
struct Worker {
  y700usb::HandoffCell &c;
  bool halted = true;
  bool owns = true;   // the device controller runs under Y700Usb
  unsigned releases = 0, reclaims = 0;
  void step()
  {
    using namespace y700usb;
    if (c.state() == kHoReleasing) {
      owns = false;
      (void)c.finishRelease(halted);
    } else if (c.takeRelease()) {
      ++releases;
    } else if (c.takeReclaim()) {
      ++reclaims;
      owns = true;
      c.set(kHoDevice);
    }
  }
};
void testHandoff()
{
  using namespace y700usb;
  auto st = [](uint32_t s, uint32_t a) { return handoffWord(s, a); };
  // The word after an ask, in each state.
  CHECK(handoffPosted(st(kHoDevice, 0), kAskRelease) == st(kHoDevice, kAskRelease));
  for (uint32_t s : {kHoOff, kHoStarting, kHoReleased, kHoFailed, kHoUnsafe, kHoReclaiming, kHoReleasing}) CHECK(handoffPosted(st(s, 0), kAskRelease) == st(s, 0));
  CHECK(handoffPosted(st(kHoDevice, kAskRelease), kAskCancel) == st(kHoDevice, 0));
  for (uint32_t s : {kHoReleasing, kHoReleased, kHoUnsafe, kHoReclaiming}) CHECK(handoffPosted(st(s, 0), kAskCancel) == st(s, 0));
  CHECK(handoffPosted(st(kHoReleasing, 0), kAskReclaim) == st(kHoReleasing, kAskReclaim));   // round 2 P0-1: latched, not refused
  for (uint32_t s : {kHoReleased, kHoFailed, kHoUnsafe}) CHECK(handoffPosted(st(s, 0), kAskReclaim) == st(kHoReclaiming, kAskReclaim));
  CHECK(handoffPosted(st(kHoDevice, kAskRelease), kAskReclaim) == st(kHoDevice, 0) && handoffPosted(st(kHoOff, 0), kAskReclaim) == st(kHoOff, 0));
  CHECK(handoffPosted(st(kHoDevice, kAskRelease), kAskState) == st(kHoDevice, kAskRelease));   // a read withdraws nothing
  CHECK(handoffSettled(kAskRelease, kHoReleased) && handoffSettled(kAskRelease, kHoUnsafe) && !handoffSettled(kAskRelease, kHoReleasing));
  CHECK(!handoffSettled(kAskRelease, kHoDevice) && handoffSettled(kAskReclaim, kHoDevice) && handoffSettled(kAskReclaim, kHoFailed));
  CHECK(!handoffSettled(kAskReclaim, kHoReclaiming) && !handoffSettled(kAskReclaim, kHoReleased));
  CHECK(handoffPending(kAskRelease, st(kHoDevice, kAskRelease)) && handoffPending(kAskRelease, st(kHoReleasing, 0)) && !handoffPending(kAskRelease, st(kHoDevice, 0)));
  CHECK(handoffPending(kAskReclaim, st(kHoReleasing, kAskReclaim)) && handoffPending(kAskReclaim, st(kHoReclaiming, 0)) && !handoffPending(kAskReclaim, st(kHoDevice, 0)));
  // The release, the borrower's three asks with 0..4 worker steps before each deadline: released, or given back; never parked for good.
  unsigned released = 0, withdrawn = 0, latched = 0, unsafe = 0;
  for (unsigned halted = 0; halted < 2; ++halted)
    for (unsigned a = 0; a < 5; ++a)
      for (unsigned c = 0; c < 5; ++c)
        for (unsigned d = 0; d < 5; ++d) {
          HandoffCell cell;
          cell.set(kHoDevice);
          Worker w{cell, halted != 0};
          const unsigned steps[3] = {a, c, d};
          unsigned n = 0;
          const HandoffBorrow b = handoffBorrow([&](uint32_t ask, uint32_t) {
            if (n) for (unsigned i = 0; i < c; ++i) w.step();   // the worker between the deadline and the next ask
            (void)cell.post(ask);
            for (unsigned i = 0; i < steps[n]; ++i) w.step();
            ++n;
            return cell.state();
          }, 0);
          const unsigned before = w.releases;
          for (unsigned i = 0; i < 6; ++i) w.step();   // after the borrower has gone
          if (b.released) {
            ++released;
            CHECK(!w.owns && cell.state() == kHoReleased && !b.reclaimAsked);
            (void)cell.post(kAskReclaim);
            w.step();
            CHECK(w.owns && cell.state() == kHoDevice);
          } else {
            CHECK(w.owns && cell.load() == st(kHoDevice, 0));
            if (b.reclaimAsked) {
              CHECK(w.releases == 1 && w.reclaims == 1);
              b.unsafe ? ++unsafe : ++latched;
            } else {
              ++withdrawn;
              CHECK(before == 0 && w.releases == 0);   // round 2 P0-2: withdrawn: the worker never takes it
            }
          }
        }
  CHECK(released && withdrawn && latched && unsafe);
  // Round 5 P1-1: asks that never reach Y700Usb, or whose answer is lost, at each place: never parked for good, unless all five reclaims fail.
  for (unsigned lost = 0; lost < 64; ++lost)
    for (unsigned delivered = 0; delivered < 2; ++delivered)
      for (unsigned steps = 0; steps < 4; ++steps) {
        HandoffCell cell;
        cell.set(kHoDevice);
        Worker w{cell};
        unsigned n = 0;
        const HandoffBorrow b = handoffBorrow([&](uint32_t ask, uint32_t) -> uint32_t {
          const bool fails = n < 6 && (lost >> n & 1);
          ++n;
          if (!fails || delivered) (void)cell.post(ask);
          for (unsigned i = 0; i < steps; ++i) w.step();
          return fails ? uint32_t(kHoNoAnswer) : cell.state();
        }, 0);
        for (unsigned i = 0; i < 6; ++i) w.step();
        if (b.released) CHECK(!w.owns && cell.state() == kHoReleased);
        else if (b.state != kHoNoAnswer) CHECK(w.owns && cell.load() == st(kHoDevice, 0));
      }
  // Two threads: the cancel and the take race on the word; exactly one wins every time.
  unsigned both = 0, none = 0, cancels = 0;
  for (unsigned i = 0; i < 3000; ++i) {
    HandoffCell cell;
    cell.set(kHoDevice);
    (void)cell.post(kAskRelease);
    std::atomic<bool> go{false};
    bool took = false;
    std::thread t([&] {
      while (!go.load(std::memory_order_acquire)) {}
      took = cell.takeRelease();
    });
    go.store(true, std::memory_order_release);
    const bool cancelled = handoffStateOf(cell.post(kAskCancel)) == kHoDevice;
    t.join();
    both += cancelled && took;
    none += !cancelled && !took;
    cancels += cancelled;
  }
  CHECK(both == 0 && none == 0 && cancels <= 3000);
  // Round 4 P0-1: the release halts with two stores, events pending or not; a core that waits for its events is not halted, and nothing else is
  // written to get it there.
  struct Dev {
    uint32_t gctl = 0x00102005, gsts = 0x7e800000, dctl = 0x80f00000u | 3u << 5, events = 8;
    bool needsAck = false, sticky = false;
    unsigned deviceReads = 0, gstsReads = 0, hostAfter = 0, onesAt = 0, n = 0;   // onesAt: the n-th read is all ones; hostAfter: CURMOD reads host from this GSTS read on
    std::vector<std::pair<uint32_t, uint32_t>> stores;
    uint32_t rd(uint32_t off)
    {
      if (++n == onesAt) return 0xffffffffu;
      if (off == 0xc110) return gctl;
      if (off == 0xc118) return gsts | (hostAfter && ++gstsReads >= hostAfter ? 1u : 0u);
      if (off >= 0xc700) ++deviceReads;
      if (off == 0xc704) return sticky ? dctl | 1u << 31 : dctl;
      if (off == 0xc40c) return events;
      if (off == 0xc70c) return !(dctl >> 31) && !(needsAck && events) ? 1u << 22 : 0;
      return 0;
    }
    void wr(uint32_t off, uint32_t v)
    {
      stores.push_back({off, v});
      if (off == 0xc704) dctl = v;
      if (off == 0xc40c) events -= v;
    }
    void udelay(unsigned) {}
  };
  for (int which = 0; which < 5; ++which) {
    Dev d;
    if (which == 3) d.gsts |= 1;   // round 5 P0-2: PRTCAPDIR device, CURMOD host
    d.needsAck = which == 1;
    if (which == 2) d.gctl = 0x00101005;
    if (which == 4) {   // round 6 P0-1: the caller's look read device, the halt's own reads host
      d.hostAfter = 2;
      CHECK(handoffDeviceMode(d.rd(kHoGctl), d.rd(kHoGsts)));
    }
    const HandoffHalt r = handoffHalt(d, 0x1000, 100);
    CHECK(r.halted == (which == 0) && r.device == (which < 2));
    if (which >= 2) CHECK(!r.dctl && !r.dsts);
    if (which >= 2) CHECK(d.stores.empty() && !d.deviceReads);
    else CHECK(d.stores.size() == 2 && d.stores[0].first == 0xc408 && d.stores[0].second == 0x80001000 && d.stores[1].first == 0xc704 && d.stores[1].second == 0x00f00000);
  }
  // Round 7 P0-1: each read of the halt (GCTL, GSTS, DCTL, DSTS, DCTL) all ones: only the approved words are ever stored; halted only when the
  // later DSTS look, made again, is a real one.
  for (unsigned i = 1; i <= 5; ++i) {
    Dev d;
    d.onesAt = i;
    const HandoffHalt r = handoffHalt(d, 0x1000, 100);
    CHECK(r.halted == (i == 4) && d.stores.size() == (i <= 3 ? 0u : 2u));
    for (const auto &x : d.stores) CHECK((x.first == 0xc408 && x.second == 0x80001000) || (x.first == 0xc704 && x.second == 0x00f00000));
  }
  {
    Dev d;   // RUN_STOP that does not stay clear
    d.sticky = true;
    CHECK(!handoffHalt(d, 0x1000, 1).halted);
  }
  // Round 9 P0-1: a hand-off boot's snapshot: PRTCAPDIR and CURMOD, from its own loads; else no device register, no bring-up. Off: as before.
  CHECK(handoffSnapshotDevice(true, 0x00102005, 0x7e800000) && !handoffSnapshotDevice(true, 0x00102005, 0x7e800001));
  CHECK(!handoffSnapshotDevice(true, 0x00101005, 0x7e800000) && !handoffSnapshotDevice(true, 0xffffffffu, 0xffffffffu) && !handoffSnapshotDevice(true, 0x00102005, 0xffffffffu));
  CHECK(handoffSnapshotDevice(false, 0x00102005, 0x7e800001) && !handoffSnapshotDevice(false, 0x00101005, 0x7e800000));
  // Round 9 P0-2: the role step after a good snapshot: host, OTG, all ones, or CURMOD host: false, nothing stored, the recovery never run.
  {
    struct {
      uint32_t gctl, gsts;
      bool ok;
    } const looks[] = {{0x00102005, 0x7e800000, true}, {0x00101005, 0x7e800001, false}, {0x00103005, 0x7e800000, false},
                       {0xffffffffu, 0xffffffffu, false}, {0x00102005, 0x7e800001, false}, {0x00101005, 0x7e800000, false}};
    for (const auto &k : looks) {
      Dev d;
      d.gctl = k.gctl, d.gsts = k.gsts;
      unsigned recovered = 0;
      CHECK(handoffEnsureRole(d, true, [&] { ++recovered; return true; }) == k.ok && !recovered);
      CHECK(d.stores.empty() && !d.deviceReads && d.n == 2);
      CHECK(handoffEnsureRole(d, false, [&] { ++recovered; return true; }) && recovered == 1);   // without the hand-off: as before
    }
  }
  // Round 3 P0-3: every clock, SMMU, port and PMIC argument of a hand-off boot is forced off.
  struct A {
    uint64_t cold, smmu, pmicProbe, pmicReset;
    int64_t port;
  };
  for (const A &given : {A{1, 0, 0, 0, -1}, A{0, 1, 0, 0, -1}, A{0, 0, 1, 0, -1}, A{0, 0, 0, 1, -1}, A{0, 0, 0, 0, 0}, A{2, 1, 1, 1, 1}, A{0, 0, 0, 0, -1}}) {
    A x = given;
    const bool changed = handoffRestrict(x);
    CHECK(!x.cold && !x.smmu && !x.pmicProbe && !x.pmicReset && x.port == -1);
    CHECK(changed == (given.cold || given.smmu || given.pmicProbe || given.pmicReset || given.port != -1) && !handoffRestrict(x));
  }
  CHECK(handoffDeviceMode(0x00102005, 0x7e800000) && !handoffDeviceMode(0x00102005, 0x7e800001) && !handoffDeviceMode(0x00101005, 0x7e800000));
  CHECK(handoffReplayFrom(1000, 200) == 800 && handoffReplayFrom(100, 200) == 0 && handoffReplayFrom(0, 0) == 0);
  CHECK(std::strcmp(handoffStateName(kHoReleased), "released") == 0 && std::strcmp(handoffStateName(99), "?") == 0);
}
}  // namespace

int main(int argc, char **argv)
{
  gDumpStores = argc > 1 && std::strcmp(argv[1], "--stores") == 0;
  {
    Model m;
    m.deviceCanHalt = false;
    TestHal h{m};
    const SwitchResult sw = hostSwitch(h, HostPolicy());
    CHECK(!sw.ok && !sw.devHalted && m.glueStores == 0);
    CHECK(prtcap(m.gctl) == kPrtcapDevice && m.xhciStores == 0);
  }

  testSwitch();
  testGates();
  testXhci();
  testXhciEdges();
  testRings();
  testNeutral();
  testWriteList();
  testTablet();
  testProtocols();
  testFaults();
  testHandoff();
  if (failures) {
    std::printf("FAIL Y700UsbHostH2 h2_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("ok   Y700UsbHostH2 h2_test: all passed (%u checks)\n", checks);
  return 0;
}
