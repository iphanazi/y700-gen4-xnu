// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task U3, stage H1): what the read-only USB host probe reads, when it may read it, and what the readings say.
// Portable (tests/survey_test.cpp): every access goes through load(block, offset), which returns the 32-bit word there. There is no store
// in this file. The kext's load (Y700UsbHostWin.h rd) checks the allowlist (usbAllowed) before it issues one load from a read-only mapping.
//
// The rule for each block (docs/usb-host-plan.md section 5, H1):
//   always      GCC: the USB30 GDSC and its branches, USB3_PHY_GDSC and the QMP clocks; TCSR clock references; TLMM gpio29/gpio61; the
//               SMMU's ID registers, stream-match groups and stream-to-context registers
//   core on     (USB30 GDSC on and not collapsing, master, sleep, cfg_noc and aggre AXI clocks running: Y700Usb's glueClocked(), the
//               rule reference A's XhciHost.h states for its own stores) the DWC3 globals, the device-mode DCTL/DSTS, the QSCRATCH words,
//               and the eight xHCI capability words. Never the xHCI operational, runtime, port or extended-capability registers.
//   PHY on      (USB3_PHY_GDSC on, aux, com_aux and pipe clocks running: the plan's row 5; reference A gates on aux and com_aux only)
//               the QMP PHY's DP_COM, PCS and DP PHY words
//   SMMU bank   only when exactly one exact stream-match group holds stream 0x40, it points at a translation context bank inside the
//               geometry the ID registers give (4 KiB pages, at most 128 groups and banks, all inside the 1 MiB window): that bank's
//               CBAR/CBA2R, then its SCTLR and both TTBRs
// Each gate is decided from words read in the same pass; a gated block is not loaded otherwise.
// Ported: yzddmr6/onepluspad-2pro-macos@e96b233:drivers/soc/usb/host/PianoUsbHost/UsbHostSurvey.h (decodePin, surveyClocks, surveyCore,
// decodeCaps, capsSane, surveyQmp, qmpModeName, qmpOrientation; the xHCI walk is left out) and the stream lookup of
// drivers/Y700Usb/SmmuStream.h planSmmuStream (task K3; read only here, the bank choice left out). Ours: the four-branch core gate, GUCTL1,
// the soft-reset and clock-gating rules as values, the SMMU bank read with its TTBRs.
#ifndef Y700_USB_HOST_SURVEY_H
#define Y700_USB_HOST_SURVEY_H
#include "Y700UsbHostHw.h"

#if defined(__GNUC__) || defined(__clang__)
#define Y700_SURVEY inline __attribute__ ((always_inline))
#else
#define Y700_SURVEY inline
#endif

namespace y700usbhost {

// A word of all ones is what an unclocked or unmapped block, or a refused offset, reads as: never decoded as a state.
Y700_SURVEY bool allOnes (uint32_t v) { return v == 0xffffffffu; }

// ------------------------------------------------------------------------------------------------------------- TLMM pins
struct Pin {
  unsigned pull, function, driveMa;
  bool outputEnable, in, out;
};
Y700_SURVEY Pin decodePin (uint32_t cfg, uint32_t io)
{
  Pin d;
  d.pull = cfg & 3u;
  d.function = (cfg >> 2) & 0xfu;
  d.driveMa = (((cfg >> 6) & 7u) + 1) * 2;
  d.outputEnable = (cfg >> 9) & 1u;
  d.in = io & 1u;
  d.out = (io >> 1) & 1u;
  return d;
}
Y700_SURVEY const char *pullName (unsigned pull) { return pull == 0 ? "none" : pull == 1 ? "down" : pull == 2 ? "keeper" : "up"; }
// gpio29 as a port select: a GPIO output drives it; else its input level says what the mux sees (low: long-edge port).
Y700_SURVEY const char *portName (const Pin &p)
{
  const bool level = (p.function == 0 && p.outputEnable) ? p.out : p.in;
  return level ? "short-edge port" : "long-edge port";
}

// ------------------------------------------------------------------------------------------------------------- clocks (GCC, TCSR)
struct Clocks {
  uint32_t usb30Gdsc, master, sleep, mockUtmi, cfgNoc, aggre, phyGdsc, aux, comAux, pipe, clkrefUsb2, clkrefUsb3;
  bool coreOn, phyOn;
};
Y700_SURVEY bool gdscOn (uint32_t v) { return !allOnes (v) && (v & kGdscPwrOn) && !(v & kGdscSwCollapse); }
Y700_SURVEY bool branchOn (uint32_t v) { return !allOnes (v) && !(v & kCbcrClkOff); }
template <class Load> Y700_SURVEY Clocks surveyClocks (Load &&load)
{
  Clocks c;
  c.usb30Gdsc = load (Block::Gcc, kGccUsb30Gdsc);
  c.master = load (Block::Gcc, kGccUsb30Master);
  c.sleep = load (Block::Gcc, kGccUsb30Sleep);
  c.mockUtmi = load (Block::Gcc, kGccUsb30MockUtmi);
  c.cfgNoc = load (Block::Gcc, kGccCfgNocUsb3Axi);
  c.aggre = load (Block::Gcc, kGccAggreUsb3Axi);
  c.phyGdsc = load (Block::Gcc, kGccUsb3PhyGdsc);
  c.aux = load (Block::Gcc, kGccUsb3PhyAux);
  c.comAux = load (Block::Gcc, kGccUsb3PhyComAux);
  c.pipe = load (Block::Gcc, kGccUsb3PhyPipe);
  c.clkrefUsb2 = load (Block::Tcsr, kTcsrUsb2ClkRef);
  c.clkrefUsb3 = load (Block::Tcsr, kTcsrUsb3ClkRef);
  c.coreOn = gdscOn (c.usb30Gdsc) && branchOn (c.master) && branchOn (c.sleep) && branchOn (c.cfgNoc) && branchOn (c.aggre);
  c.phyOn = gdscOn (c.phyGdsc) && branchOn (c.aux) && branchOn (c.comAux) && branchOn (c.pipe);
  return c;
}

// ------------------------------------------------------------------------------------------------------------- DWC3 core
struct Core {
  bool read;
  uint32_t gsnpsid, gversion, gctl, gsts, guctl, guctl1, gsbuscfg0, gusb2phycfg, gusb3pipectl, dctl, dsts;
  uint32_t qsGeneral, qsHsPhy, qsSsPhy;
};
template <class Load> Y700_SURVEY Core surveyCore (const Clocks &c, Load &&load)
{
  Core k = {};
  if (!c.coreOn) return k;
  k.read = true;
  k.gsnpsid = load (Block::Dwc3, kGsnpsid);
  k.gversion = load (Block::Dwc3, kGversion);
  k.gctl = load (Block::Dwc3, kGctl);
  k.gsts = load (Block::Dwc3, kGsts);
  k.guctl = load (Block::Dwc3, kGuctl);
  k.guctl1 = load (Block::Dwc3, kGuctl1);
  k.gsbuscfg0 = load (Block::Dwc3, kGsbusCfg0);
  k.gusb2phycfg = load (Block::Dwc3, kGusb2PhyCfg);
  k.gusb3pipectl = load (Block::Dwc3, kGusb3PipeCtl);
  k.dctl = load (Block::Dwc3, kDctl);
  k.dsts = load (Block::Dwc3, kDsts);
  k.qsGeneral = load (Block::Qscratch, kQsGeneralCfg);
  k.qsHsPhy = load (Block::Qscratch, kQsHsPhyCtrl);
  k.qsSsPhy = load (Block::Qscratch, kQsSsPhyCtrl);
  return k;
}
Y700_SURVEY uint32_t prtcap (uint32_t gctl) { return (gctl & kGctlPrtcapMask) >> kGctlPrtcapShift; }
// A core word that reads all ones (an unmapped window or a refused offset) is no role.
Y700_SURVEY bool coreValid (const Core &k) { return k.read && !allOnes (k.gsnpsid) && !allOnes (k.gctl); }
Y700_SURVEY const char *prtcapName (uint32_t p)
{
  return p == kPrtcapHost ? "host" : p == kPrtcapDevice ? "device" : p == kPrtcapOtg ? "OTG" : "none";
}
Y700_SURVEY uint32_t ipId (uint32_t gsnpsid) { return gsnpsid >> 16; }
Y700_SURVEY const char *ipName (uint32_t gsnpsid)
{
  const uint32_t id = ipId (gsnpsid);
  return id == 0x5533 ? "DWC_usb3" : id == 0x3331 ? "DWC_usb31" : id == 0x3332 ? "DWC_usb32" : "unknown";
}
Y700_SURVEY bool knownIp (uint32_t gsnpsid) { return !allOnes (gsnpsid) && ipName (gsnpsid)[0] != 'u'; }
// H2 step 7: GCTL.CORESOFTRESET is pulsed on a role change only for DWC_usb3, and DWC_usb31 before 1.90a (Linux dwc3 core.c).
// 0 no, 1 yes, 2 unknown (the IP or GVERSION was not read).
Y700_SURVEY unsigned needsCoreSoftReset (const Core &k)
{
  if (!k.read || !knownIp (k.gsnpsid)) return 2;
  if (ipId (k.gsnpsid) == 0x5533) return 1;
  if (ipId (k.gsnpsid) == 0x3331) return allOnes (k.gversion) ? 2 : (k.gversion < kDwc31Version190a ? 1 : 0);
  return 0;
}
// H2 step 9: GCTL.DSBLCLKGTNG in host mode on DWC_usb31 2.00a (Synopsys STAR 4846132, Linux dwc3 core.c). 0 no, 1 yes, 2 unknown.
Y700_SURVEY unsigned needsClockGatingOff (const Core &k)
{
  if (!k.read || !knownIp (k.gsnpsid) || allOnes (k.gversion)) return 2;
  return (ipId (k.gsnpsid) == 0x3331 && k.gversion == kDwc31Version200a) ? 1 : 0;
}
// The QSCRATCH VBUS/session override: HS_PHY_CTRL bits 20 + 28 and SS_PHY_CTRL bit 24. Set for device, cleared for host. 0..3 bits set.
Y700_SURVEY unsigned vbusOverride (const Core &k)
{
  return unsigned ((k.qsHsPhy & kQsUtmiOtgVbusValid) != 0) + unsigned ((k.qsHsPhy & kQsSwSessvldSel) != 0) +
         unsigned ((k.qsSsPhy & kQsLane0PwrPresent) != 0);
}
Y700_SURVEY bool utmiAsPipe (const Core &k) { return (k.qsGeneral & kQsPipeUtmiClkSel) && (k.qsGeneral & kQsPipe3PhystatusSw); }

// ------------------------------------------------------------------------------------------------------------- xHCI capabilities
struct Xhci {
  bool caps, sane;
  uint32_t cap[8];
  uint32_t capLength, hciVersion, maxSlots, maxIntrs, maxPorts, ist, erstMax, scratchpads, xecp, dbOff, rtsOff;
  bool ac64, csz, ppc, pind, lhrc;
};
Y700_SURVEY bool capsSane (const Xhci &x)
{
  return x.capLength >= 0x20 && x.capLength <= 0xff && (x.capLength & 3) == 0 && x.hciVersion >= 0x0090 && x.hciVersion <= 0x0120 &&
         x.maxPorts >= 1 && x.maxPorts <= 16 && x.dbOff && x.dbOff < kXhciBytes && !(x.dbOff & 3) && x.rtsOff && x.rtsOff < kXhciBytes &&
         !(x.rtsOff & 0x1f) && x.xecp && x.xecp * 4 < kXhciBytes;
}
Y700_SURVEY void decodeCaps (Xhci &x)
{
  x.capLength = x.cap[0] & 0xffu;
  x.hciVersion = x.cap[0] >> 16;
  x.maxSlots = x.cap[1] & 0xffu;
  x.maxIntrs = (x.cap[1] >> 8) & 0x7ffu;
  x.maxPorts = x.cap[1] >> 24;
  x.ist = x.cap[2] & 0xfu;
  x.erstMax = 1u << ((x.cap[2] >> 4) & 0xfu);
  x.scratchpads = ((x.cap[2] >> 27) & 0x1fu) | (((x.cap[2] >> 21) & 0x1fu) << 5);
  x.ac64 = x.cap[4] & 1u;
  x.csz = (x.cap[4] >> 2) & 1u;
  x.ppc = (x.cap[4] >> 3) & 1u;
  x.pind = (x.cap[4] >> 4) & 1u;
  x.lhrc = (x.cap[4] >> 5) & 1u;
  x.xecp = x.cap[4] >> 16;
  x.dbOff = x.cap[5] & ~3u;
  x.rtsOff = x.cap[6] & ~0x1fu;
  x.sane = capsSane (x);
}
// The eight capability words only, in any role, when the core is clocked and its IP is known.
template <class Load> Y700_SURVEY Xhci surveyXhci (const Clocks &c, const Core &k, Load &&load)
{
  Xhci x = {};
  if (!c.coreOn || !k.read || !knownIp (k.gsnpsid)) return x;
  for (unsigned i = 0; i < 8; ++i) x.cap[i] = load (Block::Dwc3, kCapLength + 4 * i);
  x.caps = true;
  decodeCaps (x);
  return x;
}

// ------------------------------------------------------------------------------------------------------------- QMP PHY
struct Qmp {
  bool read;
  uint32_t phyMode, swReset, powerDown, swi, typec, typecPwrdn, resetOvrd, pcsSwReset, pcsStatus1, pcsPowerDown, pcsStart, dpPdCtl, dpMode;
};
template <class Load> Y700_SURVEY Qmp surveyQmp (const Clocks &c, Load &&load)
{
  Qmp q = {};
  if (!c.phyOn) return q;
  q.read = true;
  q.phyMode = load (Block::Qmp, kDpComPhyMode);
  q.swReset = load (Block::Qmp, kDpComSwReset);
  q.powerDown = load (Block::Qmp, kDpComPowerDown);
  q.swi = load (Block::Qmp, kDpComSwi);
  q.typec = load (Block::Qmp, kDpComTypec);
  q.typecPwrdn = load (Block::Qmp, kDpComTypecPwrdn);
  q.resetOvrd = load (Block::Qmp, kDpComResetOvrd);
  q.pcsSwReset = load (Block::Qmp, kPcs + kPcsSwReset);
  q.pcsStatus1 = load (Block::Qmp, kPcs + kPcsStatus1);
  q.pcsPowerDown = load (Block::Qmp, kPcs + kPcsPowerDown);
  q.pcsStart = load (Block::Qmp, kPcs + kPcsStart);
  q.dpPdCtl = load (Block::Qmp, kDpPhy + kDpPhyPdCtl);
  q.dpMode = load (Block::Qmp, kDpPhy + kDpPhyMode);
  return q;
}
Y700_SURVEY const char *qmpModeName (uint32_t phyMode)
{
  switch (phyMode & 3u) {
    case 1: return "USB3 only";
    case 2: return "DP only";
    case 3: return "USB3 + DP";
    default: return "neither";
  }
}
// 0 not software-selected, 1 normal, 2 reverse.
Y700_SURVEY unsigned qmpOrientation (uint32_t typec)
{
  if (!(typec & kTypecPortSelectMux)) return 0;
  return (typec & kTypecPortSelectVal) ? 2 : 1;
}
Y700_SURVEY bool qmpPcsReady (const Qmp &q) { return q.read && !allOnes (q.pcsStatus1) && !(q.pcsStatus1 & kPcsPhyStatus); }

// ------------------------------------------------------------------------------------------------------------- SMMU
struct Smmu {
  bool geometry;                 // the ID registers read and the geometry accepted
  uint32_t idr0, idr1, idr2;
  unsigned groups, banks, pages; // stream-match groups (at most 128 used), context banks, global pages
  unsigned matches, slot;        // exact matches of the stream and the last one's index
  uint32_t smr, s2cr;
  unsigned type;                 // S2CR type: 0 translation context, 1 bypass, 2 fault
  bool bankKnown;                // exactly one exact group, type 0, a bank inside the geometry
  unsigned bank;
  uint32_t cbar, cba2r;
  uint32_t bankPage;             // offset of the bank's page from the SMMU base (pages + bank) * 4 KiB, when bankKnown
  const char *why;               // why the walk stopped, or ""
};
// The global pages: ID registers, every stream-match group, the matching group's S2CR, and the matching bank's GR1 words.
template <class Load> Y700_SURVEY Smmu surveySmmu (uint16_t stream, Load &&load)
{
  Smmu s = {};
  s.slot = ~0u;
  s.bank = ~0u;
  s.why = "";
  s.idr0 = load (Block::Smmu, kSmmuIdr0);
  s.idr1 = load (Block::Smmu, kSmmuIdr1);
  s.idr2 = load (Block::Smmu, kSmmuIdr2);
  if (allOnes (s.idr0) || allOnes (s.idr1) || allOnes (s.idr2)) { s.why = "ID registers unreadable"; return s; }
  s.groups = s.idr0 & 0xffu;
  if (s.groups > kSmmuMaxGroups) s.groups = kSmmuMaxGroups;   // Qualcomm: groups above 128 do not behave architecturally
  s.banks = s.idr1 & 0xffu;
  s.pages = 1u << (((s.idr1 >> 28) & 7u) + 1);
  if ((s.idr1 >> 31) || !s.groups || !s.banks || s.banks > kSmmuMaxBanks || s.pages > 128 ||
      uint64_t (s.pages + s.banks) * 4096 > kSmmuBytes) {
    s.why = "unsupported SMMU geometry";
    return s;
  }
  s.geometry = true;
  for (unsigned i = 0; i < s.groups; ++i) {
    const uint32_t smr = load (Block::Smmu, kSmmuSmr + 4 * i);
    if (allOnes (smr) || !(smr & 0x80000000u)) continue;
    const uint32_t mask = (smr >> 16) & 0x7fffu;
    if (((smr ^ stream) & 0x7fffu & ~mask) == 0) {
      ++s.matches;
      s.slot = i;
      s.smr = smr;
    }
  }
  if (!s.matches) { s.why = "no stream-match group holds the stream"; return s; }
  if (s.matches > 1) { s.why = "several stream-match groups hold the stream"; return s; }
  s.s2cr = load (Block::Smmu, kSmmuS2cr + 4 * s.slot);
  if (allOnes (s.s2cr)) { s.why = "S2CR unreadable"; return s; }
  s.type = (s.s2cr >> 16) & 3u;
  if ((s.smr >> 16) & 0x7fffu) { s.why = "the stream sits in a masked group"; return s; }
  if (s.type != 0) { s.why = s.type == 1 ? "the stream bypasses (S2CR)" : "the stream faults (S2CR)"; return s; }
  s.bank = s.s2cr & 0xffu;
  if (s.bank >= s.banks) { s.why = "the S2CR names a bank outside the geometry"; return s; }
  s.cbar = load (Block::Smmu, kSmmuGr1Cbar + 4 * s.bank);
  s.cba2r = load (Block::Smmu, kSmmuGr1Cba2r + 4 * s.bank);
  if (allOnes (s.cbar) || allOnes (s.cba2r)) { s.why = "the bank's CBAR/CBA2R unreadable"; return s; }
  s.bankKnown = true;
  s.bankPage = (s.pages + s.bank) * 4096u;
  return s;
}
struct SmmuBank {
  bool read;
  uint32_t sctlr, ttbr0Lo, ttbr0Hi, ttbr1Lo, ttbr1Hi;
};
// The bank's own page: SCTLR and both TTBRs, only for a bank surveySmmu accepted.
template <class Load> Y700_SURVEY SmmuBank surveySmmuBank (const Smmu &s, Load &&load)
{
  SmmuBank b = {};
  if (!s.bankKnown) return b;
  b.read = true;
  b.sctlr = load (Block::Smmu, s.bankPage + kCbSctlr);
  b.ttbr0Lo = load (Block::Smmu, s.bankPage + kCbTtbr0Lo);
  b.ttbr0Hi = load (Block::Smmu, s.bankPage + kCbTtbr0Hi);
  b.ttbr1Lo = load (Block::Smmu, s.bankPage + kCbTtbr1Lo);
  b.ttbr1Hi = load (Block::Smmu, s.bankPage + kCbTtbr1Hi);
  return b;
}
// What the route is: "bypass-s2cr", "bypass-bank" (translation off, VA64), "bank-va32" (translation off, 32-bit), "translated", or the reason.
Y700_SURVEY const char *smmuRoute (const Smmu &s, const SmmuBank &b)
{
  if (!s.geometry || !s.matches || s.matches > 1) return "unknown";
  if (s.type == 1) return "bypass-s2cr";
  if (s.type == 2) return "fault";
  if (!s.bankKnown || !b.read || allOnes (b.sctlr) || allOnes (s.cba2r)) return "unknown";
  if (b.sctlr & 1u) return "translated";
  return (s.cba2r & 1u) ? "bypass-bank" : "bank-va32";
}

}  // namespace y700usbhost
#endif
