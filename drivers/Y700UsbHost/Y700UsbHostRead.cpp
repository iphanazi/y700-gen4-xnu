// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task U3, stage H1): y700-usbhost-probe=1, the read-only USB host probe of docs/usb-host-plan.md (section 5, H1). It records the
// state ABL (fastboot boot) left the USB controller in, as far as host mode needs it, and changes none of it:
//   GCC/TCSR   the USB30 power domain and clocks (the gate for everything of the core), USB3_PHY_GDSC and the QMP clocks (the gate for the
//              QMP PHY), the clock references
//   TLMM       gpio29 (which port the eUSB2 mux selects) and gpio61 (the Type-C orientation line)
//   DWC3       GSNPSID, GVERSION (the soft-reset and clock-gating rules of the host switch), GCTL, GSTS, GUCTL, GUCTL1, GSBUSCFG0,
//              GUSB2PHYCFG, GUSB3PIPECTL, DCTL, DSTS, the QSCRATCH glue words
//   xHCI       the eight capability words only (ports, slots, scratchpads, AC64, PPC): never the operational, port or runtime registers
//   QMP        DP_COM, PCS and DP PHY mode words, only when its power domain and clocks are on
//   SMMU       stream 0x40's group, its S2CR, and if it names a context bank: that bank's CBAR/CBA2R, SCTLR and TTBR0/1
// Not read: the PMIC Type-C block and the PTN3222 (their reads need stores: owner decision D1), anything of the GENI I2C or SPMI.
//
// This file cannot write:
//   - every window is mapped kIOMapReadOnly and uncached (Y700UsbHostWin.h), so a store would fault instead of reaching the hardware;
//   - the only access is rd(): the allowlist (usbAllowed, Y700UsbHostHw.h) first, then one 32-bit load; there is no store helper;
//   - drivers/Y700UsbHost/compile.py checks the object: no smc/hvc, every store is to the stack (sp or x29), and its undefined symbols are
//     only the mapping and logging calls listed there.
// A line comes before every block, so a hang is attributable; each block's values are read once into locals (Y700UsbHostSurvey.h) and the
// decisions are made from those. The log lines are ours; the survey is ported (see Y700UsbHostSurvey.h).
#include "Y700UsbHostWin.h"
#include "Y700UsbHostSurvey.h"
#include "Y700UsbHost.h"

using namespace y700usbhost;

namespace {
const char *yn (bool on) { return on ? "on" : "off"; }
const char *tri (unsigned v) { return v == 0 ? "no" : v == 1 ? "yes" : "unknown"; }
}

void y700usbhostProbe ()
{
  IOLog ("Y700UsbHost: probe start (read-only: no register writes; no PMIC, SPMI, I2C, PHY or SMMU programming)\n");
  // Each block's windows live only in that block's scope (mapped, read, dropped there), so that at most four windows share the stack at
  // once: the probe's frame then stays one "sub sp" frame, the only form compile.py's store audit accepts. A block's load() answers only
  // its own blocks; any other block is refused (all ones, counted) as an unmapped window would be.
  uint32_t refused = 0;
  auto none = [&] () __attribute__ ((always_inline)) -> uint32_t { ++refused; return 0xffffffffu; };
  auto done = [&] (Win &w) __attribute__ ((always_inline)) { refused += w.refused; drop (w); };

  // 1. GCC and TCSR: always on.
  IOLog ("Y700UsbHost: GCC %#llx: USB30 GDSC and branches, USB3_PHY_GDSC and QMP clocks; TCSR clock references\n", kGcc);
  Clocks c;
  {
    Win gcc1 = mapReadOnly (Block::Gcc, kGcc, 0x39000, 0x1000);
    Win gcc2 = mapReadOnly (Block::Gcc, kGcc, 0x50000, 0x1000);
    Win tcsr1 = mapReadOnly (Block::Tcsr, kTcsr, 0x2000, 0x1000);
    Win tcsr2 = mapReadOnly (Block::Tcsr, kTcsr, 0x3000, 0x1000);
    if (!gcc1.va || !gcc2.va || !tcsr1.va || !tcsr2.va) IOLog ("Y700UsbHost: GCC/TCSR read-only mapping failed: everything gated reads as off\n");
    c = surveyClocks ([&] (Block b, uint32_t off) __attribute__ ((always_inline)) -> uint32_t {
      return b == Block::Gcc ? rdAny (gcc1, gcc2, gcc2, off) : b == Block::Tcsr ? rdAny (tcsr1, tcsr2, tcsr2, off) : none ();
    });
    done (gcc1); done (gcc2); done (tcsr1); done (tcsr2);
  }
  IOLog ("Y700UsbHost: GCC: usb30_gdsc=%08x master=%08x sleep=%08x mock_utmi=%08x cfg_noc=%08x aggre=%08x -> core %s\n", c.usb30Gdsc, c.master,
         c.sleep, c.mockUtmi, c.cfgNoc, c.aggre, yn (c.coreOn));
  IOLog ("Y700UsbHost: GCC: usb3_phy_gdsc=%08x aux=%08x com_aux=%08x pipe=%08x -> QMP %s; TCSR clkref usb2=%08x usb3=%08x\n", c.phyGdsc, c.aux,
         c.comAux, c.pipe, yn (c.phyOn), c.clkrefUsb2, c.clkrefUsb3);

  // 2. TLMM: the port mux and the orientation line.
  IOLog ("Y700UsbHost: TLMM %#llx: gpio29 (port mux), gpio61 (orientation)\n", kTlmm);
  uint32_t g29c, g29i, g61c, g61i;
  {
    Win t29 = mapReadOnly (Block::Tlmm, kTlmm, 0x1d000, 0x1000);
    Win t61 = mapReadOnly (Block::Tlmm, kTlmm, 0x3d000, 0x1000);
    g29c = rdAny (t29, t61, t61, kGpio29Ctl); g29i = rdAny (t29, t61, t61, kGpio29Io);
    g61c = rdAny (t29, t61, t61, kGpio61Ctl); g61i = rdAny (t29, t61, t61, kGpio61Io);
    done (t29); done (t61);
  }
  const Pin p29 = decodePin (g29c, g29i), p61 = decodePin (g61c, g61i);
  const bool pinsRead = !allOnes (g29c) && !allOnes (g29i);
  IOLog ("Y700UsbHost: TLMM gpio29 ctl=%08x io=%08x (func %u, %s, pull %s, in %u out %u) -> %s\n", g29c, g29i, p29.function,
         p29.outputEnable ? "output" : "input", pullName (p29.pull), p29.in, p29.out, pinsRead ? portName (p29) : "unread");
  IOLog ("Y700UsbHost: TLMM gpio61 ctl=%08x io=%08x (func %u, %s, pull %s, in %u)\n", g61c, g61i, p61.function, p61.outputEnable ? "output" : "input",
         pullName (p61.pull), p61.in);

  // 3. DWC3, QSCRATCH and the xHCI capability words: only with the core's power domain and four clocks on.
  Core k = {};
  Xhci x = {};
  if (!c.coreOn) IOLog ("Y700UsbHost: DWC3: core power/clocks off: DWC3, QSCRATCH and xHCI not read\n");
  else {
    IOLog ("Y700UsbHost: DWC3 %#llx: globals and device status; QSCRATCH %#llx\n", kDwc3, kQscratch);
    Win dwcG = mapReadOnly (Block::Dwc3, kDwc3, 0xc000, 0x1000);
    Win qs = mapReadOnly (Block::Qscratch, kQscratch, 0, 0x100);
    if (!dwcG.va || !qs.va) IOLog ("Y700UsbHost: DWC3/QSCRATCH read-only mapping failed: DWC3, QSCRATCH and xHCI not read\n");
    else k = surveyCore (c, [&] (Block b, uint32_t off) __attribute__ ((always_inline)) -> uint32_t {
      return b == Block::Dwc3 ? rd (dwcG, off) : b == Block::Qscratch ? rd (qs, off) : none ();
    });
    done (dwcG); done (qs);
  }
  if (k.read) {
    IOLog ("Y700UsbHost: DWC3: gsnpsid=%08x (%s) gversion=%08x gctl=%08x (role %u %s) gsts=%08x (curmod %u) guctl=%08x guctl1=%08x gsbuscfg0=%08x\n",
           k.gsnpsid, ipName (k.gsnpsid), k.gversion, k.gctl, prtcap (k.gctl), prtcapName (prtcap (k.gctl)), k.gsts, k.gsts & 3u, k.guctl, k.guctl1,
           k.gsbuscfg0);
    IOLog ("Y700UsbHost: DWC3: gusb2phycfg=%08x (susphy %u enblslpm %u) gusb3pipectl=%08x (susphy %u) dctl=%08x (run %u) dsts=%08x (halted %u)\n",
           k.gusb2phycfg, (k.gusb2phycfg & kGusb2PhySusphy) != 0, (k.gusb2phycfg & kGusb2PhyEnblslpm) != 0, k.gusb3pipectl,
           (k.gusb3pipectl & kGusb3PipeSusphy) != 0, k.dctl, (k.dctl & kDctlRunStop) != 0, k.dsts, (k.dsts & kDstsDevCtrlHlt) != 0);
    IOLog ("Y700UsbHost: QSCRATCH: general=%08x (utmi-as-pipe %s) hs_phy=%08x ss_phy=%08x (vbus override %u of 3 bits)\n", k.qsGeneral,
           utmiAsPipe (k) ? "yes" : "no", k.qsHsPhy, k.qsSsPhy, vbusOverride (k));
    IOLog ("Y700UsbHost: DWC3: host switch rules: core soft reset on a role change %s, clock gating off in host mode %s\n",
           tri (needsCoreSoftReset (k)), tri (needsClockGatingOff (k)));
    if (!knownIp (k.gsnpsid)) IOLog ("Y700UsbHost: xHCI: GSNPSID is not a DWC_usb3x core: capability words not read\n");
    else {
      IOLog ("Y700UsbHost: xHCI %#llx: the eight capability words only\n", kDwc3);
      Win dwcX = mapReadOnly (Block::Dwc3, kDwc3, 0, 0x1000);
      if (!dwcX.va) IOLog ("Y700UsbHost: xHCI read-only mapping failed: capability words not read\n");
      else {
      x = surveyXhci (c, k, [&] (Block b, uint32_t off) __attribute__ ((always_inline)) -> uint32_t {
        return b == Block::Dwc3 ? rd (dwcX, off) : none ();
      });
      IOLog ("Y700UsbHost: xHCI caps: %08x %08x %08x %08x %08x %08x %08x %08x\n", x.cap[0], x.cap[1], x.cap[2], x.cap[3], x.cap[4], x.cap[5], x.cap[6],
             x.cap[7]);
      IOLog ("Y700UsbHost: xHCI: %s: version %x caplength %#x slots %u interrupters %u ports %u scratchpads %u erst-max %u ac64 %u csz %u ppc %u "
             "pind %u lhrc %u xecp %#x dboff %#x rtsoff %#x\n",
             x.sane ? "sane" : "NOT an xHCI's capability words", x.hciVersion, x.capLength, x.maxSlots, x.maxIntrs, x.maxPorts, x.scratchpads,
             x.erstMax, x.ac64, x.csz, x.ppc, x.pind, x.lhrc, x.xecp * 4, x.dbOff, x.rtsOff);
      }
      done (dwcX);
    }
  }

  // 4. The QMP PHY: only with USB3_PHY_GDSC and the aux, com_aux and pipe clocks on.
  Qmp q = {};
  if (!c.phyOn) IOLog ("Y700UsbHost: QMP: USB3_PHY_GDSC or its clocks off: QMP not read (SuperSpeed needs D4)\n");
  else {
    IOLog ("Y700UsbHost: QMP %#llx: DP_COM, PCS, DP PHY mode\n", kQmp);
    Win q0 = mapReadOnly (Block::Qmp, kQmp, 0x0000, 0x1000);
    Win q1 = mapReadOnly (Block::Qmp, kQmp, 0x1000, 0x1000);
    Win q3 = mapReadOnly (Block::Qmp, kQmp, 0x3000, 0x1000);
    if (!q0.va || !q1.va || !q3.va) IOLog ("Y700UsbHost: QMP read-only mapping failed: QMP not read\n");
    else {
    q = surveyQmp (c, [&] (Block b, uint32_t off) __attribute__ ((always_inline)) -> uint32_t {
      return b == Block::Qmp ? rdAny (q0, q1, q3, off) : none ();
    });
    IOLog ("Y700UsbHost: QMP DP_COM: mode=%08x (%s) swreset=%08x powerdown=%08x swi=%08x typec=%08x (orientation %u) typec_pwrdn=%08x reset_ovrd=%08x\n",
           q.phyMode, qmpModeName (q.phyMode), q.swReset, q.powerDown, q.swi, q.typec, qmpOrientation (q.typec), q.typecPwrdn, q.resetOvrd);
    IOLog ("Y700UsbHost: QMP PCS: swreset=%08x status1=%08x (%s) powerdown=%08x start=%08x; DP PHY pd_ctl=%08x mode=%08x\n", q.pcsSwReset, q.pcsStatus1,
           qmpPcsReady (q) ? "ready" : "not ready", q.pcsPowerDown, q.pcsStart, q.dpPdCtl, q.dpMode);
    }
    done (q0); done (q1); done (q3);
  }

  // 5. The SMMU: stream 0x40's route, and the bank it names.
  IOLog ("Y700UsbHost: SMMU %#llx: stream %#x group, S2CR, and its bank's CBAR/CBA2R/SCTLR/TTBRs\n", kSmmu, kUsbStream);
  Smmu s = {};
  s.why = "not read";
  SmmuBank b = {};
  {
    Win s0 = mapReadOnly (Block::Smmu, kSmmu, 0x0000, 0x1000);
    Win s1 = mapReadOnly (Block::Smmu, kSmmu, 0x1000, 0x1000);
    Win sb = { nullptr, 0, 0, 0, Block::Smmu, 0 };
    auto load = [&] (Block blk, uint32_t off) __attribute__ ((always_inline)) -> uint32_t {
      return blk == Block::Smmu ? rdAny (s0, s1, sb, off) : none ();
    };
    if (!s0.va || !s1.va) IOLog ("Y700UsbHost: SMMU read-only mapping failed: SMMU not read\n");
    else s = surveySmmu (kUsbStream, load);
    IOLog ("Y700UsbHost: SMMU: idr0=%08x idr1=%08x idr2=%08x groups %u banks %u pages %u; matches %u slot %d smr=%08x s2cr=%08x (type %u)%s%s\n", s.idr0,
           s.idr1, s.idr2, s.groups, s.banks, s.pages, s.matches, s.matches ? int (s.slot) : -1, s.smr, s.s2cr, s.type, s.why[0] ? ": " : "", s.why);
    if (s.bankKnown) {
      IOLog ("Y700UsbHost: SMMU bank %u page %#x: cbar=%08x cba2r=%08x (va64 %u)\n", s.bank, s.bankPage, s.cbar, s.cba2r, s.cba2r & 1u);
      sb = mapReadOnly (Block::Smmu, kSmmu, s.bankPage, 0x1000);
      if (!sb.va) IOLog ("Y700UsbHost: SMMU bank read-only mapping failed: bank not read\n");
      else {
      b = surveySmmuBank (s, load);
      IOLog ("Y700UsbHost: SMMU bank %u: sctlr=%08x (translation %s) ttbr0=%08x%08x ttbr1=%08x%08x\n", s.bank, b.sctlr,
             allOnes (b.sctlr) ? "unknown" : (b.sctlr & 1u) ? "on" : "off", b.ttbr0Hi, b.ttbr0Lo, b.ttbr1Hi, b.ttbr1Lo);
      }
    }
    done (s0); done (s1); done (sb);
  }

  if (refused) IOLog ("Y700UsbHost: %u reads refused by the allowlist or an unmapped window (read as ffffffff)\n", refused);
  IOLog ("Y700UsbHost: probe done: core=%s ip=%s gversion=%08x role=%s halted=%s xhci=%s ports=%u ac64=%u ppc=%u qmp=%s port=%s smmu=%s refused=%u\n",
         yn (c.coreOn), coreValid (k) ? ipName (k.gsnpsid) : "unread", k.gversion, coreValid (k) ? prtcapName (prtcap (k.gctl)) : "unread",
         !coreValid (k) || allOnes (k.dsts) ? "unread" : (k.dsts & kDstsDevCtrlHlt) ? "yes" : "no", !x.caps ? "unread" : x.sane ? "ok" : "insane", x.maxPorts, x.ac64, x.ppc,
         !c.phyOn ? "off" : !q.read ? "unread" : qmpPcsReady (q) ? "ready" : "on-not-ready", pinsRead ? portName (p29) : "unread", smmuRoute (s, b), refused);
}
