// SPDX-License-Identifier: BSD-2-Clause-Patent
// Task U3 H1: host test of Y700UsbHostSurvey.h and the allowlist of Y700UsbHostHw.h, built and run by compile.py on the build machine
// (also: g++ -std=c++17 -Wall -Wextra -Werror -I.. survey_test.cpp). A fake register file answers every load; each load is recorded and
// must be in the allowlist; the gates are checked by which blocks were loaded at all.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <utility>
#include <vector>
#include "Y700UsbHostSurvey.h"

using namespace y700usbhost;

static int failures = 0, checks = 0;
#define CHECK(c)                                                                  \
  do {                                                                            \
    ++checks;                                                                     \
    if (!(c)) { ++failures; std::printf ("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } \
  } while (0)

struct Fake {
  std::map<std::pair<int, uint32_t>, uint32_t> regs;
  std::vector<std::pair<int, uint32_t>> loads;
  bool refusedAny = false;
  void set (Block b, uint32_t off, uint32_t v) { regs[{int (b), off}] = v; }
  uint32_t operator() (Block b, uint32_t off)
  {
    loads.push_back ({int (b), off});
    if (!usbAllowed (b, off)) { refusedAny = true; return 0xffffffffu; }   // as the kext's accessor: refused, not loaded
    auto it = regs.find ({int (b), off});
    return it == regs.end () ? 0u : it->second;
  }
  bool touched (Block b) const
  {
    for (auto &l : loads) if (l.first == int (b)) return true;
    return false;
  }
  bool touchedAt (Block b, uint32_t off) const
  {
    for (auto &l : loads) if (l.first == int (b) && l.second == off) return true;
    return false;
  }
};

// The hand-off state the tablet showed (docs/usb-host-plan.md section 2): device mode, clocks on, QMP unknown (here off), slot 3 / bank 3
// VA64 bypass. The xHCI capability words are made up but plausible for a DWC_usb31 (two ports, AC64, PPC).
static void tablet (Fake &f)
{
  f.set (Block::Gcc, kGccUsb30Gdsc, 0xfa22f800);   // PWR_ON, not collapsed
  for (uint32_t b : {kGccUsb30Master, kGccUsb30Sleep, kGccUsb30MockUtmi, kGccCfgNocUsb3Axi, kGccAggreUsb3Axi}) f.set (Block::Gcc, b, 0x00000001);
  f.set (Block::Gcc, kGccUsb3PhyGdsc, 0x00000001);   // collapsed, off
  for (uint32_t b : {kGccUsb3PhyAux, kGccUsb3PhyComAux, kGccUsb3PhyPipe}) f.set (Block::Gcc, b, 0x80000000);
  f.set (Block::Tcsr, kTcsrUsb2ClkRef, 1);
  f.set (Block::Dwc3, kGsnpsid, 0x33313130);
  f.set (Block::Dwc3, kGversion, 0x3230302a);
  f.set (Block::Dwc3, kGctl, 0x00102005);
  f.set (Block::Dwc3, kDsts, 0x00d2bc3c);
  f.set (Block::Qscratch, kQsGeneralCfg, 0x0000000d);
  f.set (Block::Dwc3, kCapLength, 0x01100020);
  f.set (Block::Dwc3, kHcsParams1, 0x02000140);
  f.set (Block::Dwc3, kHcsParams2, 0x0c0000f1);
  f.set (Block::Dwc3, kHccParams1, 0x0220fe6d);
  f.set (Block::Dwc3, kDbOff, 0x00000480);
  f.set (Block::Dwc3, kRtsOff, 0x00000440);
  f.set (Block::Tlmm, kGpio29Ctl, 0x00000001);
  f.set (Block::Tlmm, kGpio29Io, 0x00000000);
  f.set (Block::Smmu, kSmmuIdr0, 0x40000000u | 64);       // stage 1 AArch64, 64 groups
  f.set (Block::Smmu, kSmmuIdr1, (6u << 28) | 64);        // 4 KiB pages, 2^(6+1) = 128 global pages, 64 banks
  f.set (Block::Smmu, kSmmuIdr2, 1u << 12);
  f.set (Block::Smmu, kSmmuSmr + 4 * 3, 0x80000040);
  f.set (Block::Smmu, kSmmuS2cr + 4 * 3, 0x00000003);
  f.set (Block::Smmu, kSmmuGr1Cba2r + 4 * 3, 1);
  f.set (Block::Smmu, kSmmuGr1Cbar + 4 * 3, 0x00000000);
}

static void allLoadsAllowed (const Fake &f) { CHECK (!f.refusedAny); }

static void testTablet ()
{
  Fake f; tablet (f);
  const Clocks c = surveyClocks (f);
  CHECK (c.coreOn); CHECK (!c.phyOn);
  const Core k = surveyCore (c, f);
  CHECK (k.read); CHECK (prtcap (k.gctl) == kPrtcapDevice); CHECK (!std::strcmp (ipName (k.gsnpsid), "DWC_usb31"));
  CHECK (needsCoreSoftReset (k) == 0); CHECK (needsClockGatingOff (k) == 1);
  CHECK (k.dsts & kDstsDevCtrlHlt); CHECK (vbusOverride (k) == 0); CHECK (utmiAsPipe (k));
  const Xhci x = surveyXhci (c, k, f);
  CHECK (x.caps); CHECK (x.sane); CHECK (x.maxPorts == 2); CHECK (x.maxSlots == 64); CHECK (x.hciVersion == 0x110); CHECK (x.ac64); CHECK (x.ppc);
  CHECK (x.scratchpads == 1); CHECK (x.erstMax == 2 * 2 * 2 * 2 * 2 * 2 * 2 * 2 * 2 * 2 * 2 * 2 * 2 * 2 * 2);
  const Qmp q = surveyQmp (c, f);
  CHECK (!q.read); CHECK (!f.touched (Block::Qmp));
  const Smmu s = surveySmmu (kUsbStream, f);
  CHECK (s.geometry); CHECK (s.matches == 1); CHECK (s.slot == 3); CHECK (s.bankKnown); CHECK (s.bank == 3); CHECK (s.bankPage == (128 + 3) * 4096u);
  const SmmuBank b = surveySmmuBank (s, f);
  CHECK (b.read); CHECK (!std::strcmp (smmuRoute (s, b), "bypass-bank"));
  const Pin p29 = decodePin (f (Block::Tlmm, kGpio29Ctl), f (Block::Tlmm, kGpio29Io));
  CHECK (p29.pull == 1); CHECK (!p29.outputEnable); CHECK (!std::strcmp (portName (p29), "long-edge port"));
  // Nothing beyond the capability words of the xHCI, nothing of the device event buffers.
  for (auto &l : f.loads) if (l.first == int (Block::Dwc3)) CHECK (l.second <= kHccParams2 || l.second >= 0xc100);
  CHECK (!f.touchedAt (Block::Dwc3, 0x20)); CHECK (!f.touchedAt (Block::Dwc3, 0x420)); CHECK (!f.touchedAt (Block::Dwc3, 0xc408));
  allLoadsAllowed (f);
}

static void testCoreGate ()
{
  // The GDSC off, collapsing, all ones, and each of the four branches off: no DWC3, QSCRATCH or xHCI load at all.
  const uint32_t branches[] = {kGccUsb30Master, kGccUsb30Sleep, kGccCfgNocUsb3Axi, kGccAggreUsb3Axi};
  for (int variant = 0; variant < 7; ++variant) {
    Fake f; tablet (f);
    if (variant == 0) f.set (Block::Gcc, kGccUsb30Gdsc, 0x7a22f800);
    else if (variant == 1) f.set (Block::Gcc, kGccUsb30Gdsc, 0xfa22f801);
    else if (variant == 2) f.set (Block::Gcc, kGccUsb30Gdsc, 0xffffffff);
    else f.set (Block::Gcc, branches[variant - 3], 0x80000001);
    const Clocks c = surveyClocks (f);
    CHECK (!c.coreOn);
    const Core k = surveyCore (c, f);
    const Xhci x = surveyXhci (c, k, f);
    CHECK (!k.read); CHECK (!x.caps);
    CHECK (!f.touched (Block::Dwc3)); CHECK (!f.touched (Block::Qscratch));
    allLoadsAllowed (f);
  }
  // The mock UTMI clock is not part of the gate (reference A and Y700Usb leave it out too).
  Fake f; tablet (f); f.set (Block::Gcc, kGccUsb30MockUtmi, 0x80000000);
  CHECK (surveyClocks (f).coreOn);
}

static void testUnknownIp ()
{
  for (uint32_t id : {0u, 0xffffffffu, 0x12340000u}) {
    Fake f; tablet (f); f.set (Block::Dwc3, kGsnpsid, id);
    const Clocks c = surveyClocks (f); const Core k = surveyCore (c, f); const Xhci x = surveyXhci (c, k, f);
    CHECK (k.read); CHECK (!x.caps);
    for (uint32_t i = 0; i <= kHccParams2; i += 4) CHECK (!f.touchedAt (Block::Dwc3, i));
    CHECK (needsCoreSoftReset (k) == 2); CHECK (needsClockGatingOff (k) == 2);
  }
}

static void testCaps ()
{
  Xhci x = {};
  x.cap[0] = 0xffffffff; x.cap[1] = 0xffffffff; x.cap[4] = 0xffffffff; x.cap[5] = 0xffffffff; x.cap[6] = 0xffffffff;
  decodeCaps (x); CHECK (!x.sane);
  Xhci z = {}; decodeCaps (z); CHECK (!z.sane);
}

static void testQmp ()
{
  Fake f; tablet (f);
  f.set (Block::Gcc, kGccUsb3PhyGdsc, 0x80000000);
  f.set (Block::Gcc, kGccUsb3PhyAux, 1); f.set (Block::Gcc, kGccUsb3PhyComAux, 1); f.set (Block::Gcc, kGccUsb3PhyPipe, 1);
  f.set (Block::Qmp, kDpComPhyMode, 3); f.set (Block::Qmp, kDpComTypec, 3); f.set (Block::Qmp, kPcs + kPcsStatus1, 0);
  const Clocks c = surveyClocks (f);
  CHECK (c.phyOn);
  const Qmp q = surveyQmp (c, f);
  CHECK (q.read); CHECK (!std::strcmp (qmpModeName (q.phyMode), "USB3 + DP")); CHECK (qmpOrientation (q.typec) == 2); CHECK (qmpPcsReady (q));
  allLoadsAllowed (f);
  // com_aux off, then pipe off: no QMP load.
  for (uint32_t off : {kGccUsb3PhyComAux, kGccUsb3PhyPipe}) {
    Fake g; tablet (g);
    g.set (Block::Gcc, kGccUsb3PhyGdsc, 0x80000000); g.set (Block::Gcc, kGccUsb3PhyAux, 1); g.set (Block::Gcc, kGccUsb3PhyComAux, 1);
    g.set (Block::Gcc, kGccUsb3PhyPipe, 1); g.set (Block::Gcc, off, 0x80000001);
    const Clocks d = surveyClocks (g); surveyQmp (d, g);
    CHECK (!d.phyOn); CHECK (!g.touched (Block::Qmp));
  }
}

static void testSmmu ()
{
  { // a bypass S2CR: no GR1, no bank page
    Fake f; tablet (f); f.set (Block::Smmu, kSmmuS2cr + 4 * 3, 0x00010000);
    const Smmu s = surveySmmu (kUsbStream, f); const SmmuBank b = surveySmmuBank (s, f);
    CHECK (!s.bankKnown); CHECK (!b.read); CHECK (!std::strcmp (smmuRoute (s, b), "bypass-s2cr"));
    for (auto &l : f.loads) if (l.first == int (Block::Smmu)) CHECK (l.second < 0x1000);
    allLoadsAllowed (f);
  }
  { // two exact groups
    Fake f; tablet (f); f.set (Block::Smmu, kSmmuSmr + 4 * 9, 0x80000040);
    const Smmu s = surveySmmu (kUsbStream, f);
    CHECK (s.matches == 2); CHECK (!s.bankKnown); CHECK (!f.touchedAt (Block::Smmu, kSmmuS2cr + 4 * 3));
  }
  { // a masked group
    Fake f; tablet (f); f.set (Block::Smmu, kSmmuSmr + 4 * 3, 0x80ff0040);
    const Smmu s = surveySmmu (kUsbStream, f); CHECK (!s.bankKnown);
    for (auto &l : f.loads) if (l.first == int (Block::Smmu)) CHECK (l.second < 0x1000);
  }
  { // no group
    Fake f; tablet (f); f.set (Block::Smmu, kSmmuSmr + 4 * 3, 0);
    const Smmu s = surveySmmu (kUsbStream, f); CHECK (!s.matches); CHECK (!s.bankKnown);
  }
  { // a bank outside the geometry
    Fake f; tablet (f); f.set (Block::Smmu, kSmmuS2cr + 4 * 3, 0x000000ff);
    const Smmu s = surveySmmu (kUsbStream, f); CHECK (!s.bankKnown); CHECK (!f.touchedAt (Block::Smmu, kSmmuGr1Cbar + 4 * 255));
  }
  { // 64 KiB pages, too many banks, unreadable IDs: no stream-match group read at all
    for (int v = 0; v < 3; ++v) {
      Fake f; tablet (f);
      if (v == 0) f.set (Block::Smmu, kSmmuIdr1, (1u << 31) | (6u << 28) | 64);
      else if (v == 1) f.set (Block::Smmu, kSmmuIdr1, (6u << 28) | 200);
      else f.set (Block::Smmu, kSmmuIdr1, 0xffffffff);
      const Smmu s = surveySmmu (kUsbStream, f);
      CHECK (!s.geometry);
      for (auto &l : f.loads) if (l.first == int (Block::Smmu)) CHECK (l.second == kSmmuIdr0 || l.second == kSmmuIdr1 || l.second == kSmmuIdr2);
    }
  }
  { // a translated bank, its TTBRs read
    Fake f; tablet (f);
    const uint32_t page = (128 + 3) * 4096u;
    f.set (Block::Smmu, page + kCbSctlr, 0x00000001); f.set (Block::Smmu, page + kCbTtbr0Lo, 0x89000000); f.set (Block::Smmu, page + kCbTtbr0Hi, 0x00010008);
    const Smmu s = surveySmmu (kUsbStream, f); const SmmuBank b = surveySmmuBank (s, f);
    CHECK (b.read); CHECK (b.ttbr0Lo == 0x89000000); CHECK (b.ttbr0Hi == 0x00010008); CHECK (!std::strcmp (smmuRoute (s, b), "translated"));
    allLoadsAllowed (f);
  }
  { // an unreadable CBA2R or CBAR: no bank page, route unknown
    for (uint32_t r : {kSmmuGr1Cba2r, kSmmuGr1Cbar}) {
      Fake f; tablet (f); f.set (Block::Smmu, r + 4 * 3, 0xffffffff);
      const Smmu s = surveySmmu (kUsbStream, f); const SmmuBank b = surveySmmuBank (s, f);
      CHECK (!s.bankKnown); CHECK (!b.read); CHECK (!std::strcmp (smmuRoute (s, b), "unknown"));
      for (auto &l : f.loads) if (l.first == int (Block::Smmu)) CHECK (l.second < 0x2000);
    }
  }
  { // groups above 128 are clamped: no SMR load past group 127
    Fake f; tablet (f); f.set (Block::Smmu, kSmmuIdr0, 0x40000000u | 255);
    surveySmmu (kUsbStream, f);
    CHECK (!f.touchedAt (Block::Smmu, kSmmuSmr + 4 * 128)); CHECK (f.touchedAt (Block::Smmu, kSmmuSmr + 4 * 127)); allLoadsAllowed (f);
  }
}

static void testDecoders ()
{
  Core k = {}; k.read = true;
  k.gsnpsid = 0x33313130; k.gversion = 0x3138302a; CHECK (needsCoreSoftReset (k) == 1);
  k.gversion = 0x3139302a; CHECK (needsCoreSoftReset (k) == 0); CHECK (needsClockGatingOff (k) == 0);
  k.gversion = 0xffffffff; CHECK (needsCoreSoftReset (k) == 2);
  k.gsnpsid = 0x5533290a; CHECK (needsCoreSoftReset (k) == 1);
  k.gsnpsid = 0x33320100; k.gversion = 0x3230302a; CHECK (needsCoreSoftReset (k) == 0); CHECK (needsClockGatingOff (k) == 0);
  k.qsHsPhy = kQsUtmiOtgVbusValid | kQsSwSessvldSel; k.qsSsPhy = kQsLane0PwrPresent; CHECK (vbusOverride (k) == 3);
  CHECK (prtcap (0x00102005) == kPrtcapDevice); CHECK (prtcap (0x00101005) == kPrtcapHost);
  const Pin out = decodePin (0x200, 0x2); CHECK (!std::strcmp (portName (out), "short-edge port"));
  const Pin func = decodePin (0x204, 0x2); CHECK (!std::strcmp (portName (func), "long-edge port"));   // not a GPIO output: the input level
  CHECK (!gdscOn (0xffffffff)); CHECK (!branchOn (0xffffffff));
  Core v = {}; v.read = true; v.gsnpsid = 0x33313130; v.gctl = 0x00102005; CHECK (coreValid (v));
  v.gctl = 0xffffffff; CHECK (!coreValid (v)); v.gctl = 0x00102005; v.gsnpsid = 0xffffffff; CHECK (!coreValid (v)); v.read = false; CHECK (!coreValid (v));
}

static void testAllowlist ()
{
  // Outside: unaligned words, the xHCI operational/port/runtime/doorbell registers, the device event buffer, DWC3 device endpoint registers,
  // the SMMU's sCR0 and the global pages' other words, a context bank's other words, anything at or past 1 MiB.
  const std::pair<Block, uint32_t> no[] = {
    {Block::Dwc3, 0x02}, {Block::Dwc3, 0x20}, {Block::Dwc3, 0x24}, {Block::Dwc3, 0x420}, {Block::Dwc3, 0x440}, {Block::Dwc3, 0x480},
    {Block::Dwc3, 0xc408}, {Block::Dwc3, 0xc400}, {Block::Dwc3, 0xc800}, {Block::Dwc3, 0xc700}, {Block::Dwc3, 0xc710}, {Block::Dwc3, 0x8000},
    {Block::Gcc, 0x39000}, {Block::Gcc, 0x39030}, {Block::Gcc, 0x50014}, {Block::Gcc, 0}, {Block::Tcsr, 0}, {Block::Tcsr, 0x2004},
    {Block::Qscratch, 0}, {Block::Qscratch, 0x0c}, {Block::Qmp, 0x20}, {Block::Qmp, 0x1000}, {Block::Qmp, 0x1e04}, {Block::Qmp, 0x3c00},
    {Block::Tlmm, 0x1d008}, {Block::Tlmm, 0x0}, {Block::Smmu, 0x0}, {Block::Smmu, 0x10}, {Block::Smmu, 0x60}, {Block::Smmu, 0xa00},
    {Block::Smmu, 0x800 + 4 * 128}, {Block::Smmu, 0xc00 + 4 * 128}, {Block::Smmu, 0x1000 + 4 * 128}, {Block::Smmu, 0x1800 + 4 * 128},
    {Block::Smmu, 0x1c00}, {Block::Smmu, 0x83004}, {Block::Smmu, 0x83030}, {Block::Smmu, 0x83058}, {Block::Smmu, 0x83800},
    {Block::Smmu, 0x100000}, {Block::Smmu, 0x100020}, {Block::Smmu, 0x83022},
  };
  for (auto &n : no) CHECK (!usbAllowed (n.first, n.second));
  const std::pair<Block, uint32_t> yes[] = {
    {Block::Dwc3, 0x00}, {Block::Dwc3, 0x1c}, {Block::Dwc3, kGversion}, {Block::Dwc3, kDsts}, {Block::Smmu, 0x83000}, {Block::Smmu, 0x8302c},
    {Block::Smmu, 0x80c}, {Block::Smmu, 0x180c}, {Block::Qmp, 0x1e14}, {Block::Tlmm, kGpio61Io},
  };
  for (auto &y : yes) CHECK (usbAllowed (y.first, y.second));
}

int main ()
{
  testTablet ();
  testCoreGate ();
  testUnknownIp ();
  testCaps ();
  testQmp ();
  testSmmu ();
  testDecoders ();
  testAllowlist ();
  std::printf ("%s   Y700UsbHost survey_test: %d checks, %d failed\n", failures ? "FAIL" : "ok", checks, failures);
  return failures ? 1 : 0;
}
