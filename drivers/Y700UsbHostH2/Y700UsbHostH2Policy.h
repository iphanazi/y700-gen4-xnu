// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task U4, H2): the write list of the host session (docs/status/u4.md, "Writes"). Every MMIO store of Y700UsbHostH2 goes through
// KernelHal::wr (Y700UsbHostH2.cpp), which asks h2WriteRefused first and does not store when it answers a reason. Portable: the same
// function runs under the register model of tests/h2_test.cpp, where the whole session must come out with no refusal.
// Ours. The list is the store set of Y700UsbHostXhci.h's hostSwitch, backToDevice, xhciReset, xhciInit, xhciRun, noop/ackEvents,
// portAck and xhciStop, which is docs/usb-host-plan.md section 5 H2 steps 2-17; nothing else (no GCC, TLMM, PMIC, SMMU, PHY).
#ifndef Y700_USB_HOST_H2_POLICY_H
#define Y700_USB_HOST_H2_POLICY_H
#include "Y700UsbHostXhci.h"

namespace y700usbhost {

// The xHCI register bases once the capability words are read (0 before: no xHCI store), and the root port count.
struct H2Bases {
  uint64_t op = 0, rt = 0, db = 0;
  unsigned ports = 0;
};
// Codex round 3 P0-2: the addresses of the approved write list (docs/status/u4.md) are H1's layout of this tablet's xHCI. Any other layout would
// move the list onto other registers (and without AC64 a DMA region above 4 GiB could not be reached, round 4 P0-3): then no xHCI store is let through at all, and the session stops at the capabilities.
constexpr uint32_t kH2CapLength = 0x30, kH2RtsOff = 0x1000, kH2DbOff = 0x2000, kH2Ports = 2;
inline bool h2LayoutApproved(const Xhci &x)
{
  return x.sane && x.ac64 && x.capLength == kH2CapLength && x.rtsOff == kH2RtsOff && x.dbOff == kH2DbOff && x.maxPorts == kH2Ports;
}
inline H2Bases h2Bases(const Xhci &x)
{
  H2Bases b;
  if (!h2LayoutApproved(x)) return b;
  b.op = kXhci + x.capLength;
  b.rt = kXhci + x.rtsOff;
  b.db = kXhci + x.dbOff;
  b.ports = x.maxPorts;
  return b;
}

// The bits of PORTSC that keep what is written (power, indicator, wake enables): an acknowledgement must carry them as they read now.
// Codex round 4 P0-2: the list has one PORTSC, port 1 (USB 2, the dock's): port 2 is only read.
constexpr unsigned kH2AckPort = 1;
constexpr uint32_t kPortKeeps = kPortPp | kPortPicMask | kPortWce | kPortWde | kPortWoe;
inline bool h2IsPortsc(uint64_t pa, const H2Bases &b)
{
  return b.op && b.ports >= kH2AckPort && pa == b.op + kOpPortBase + kOpPortStride * (kH2AckPort - 1);
}

// nullptr: the store may go out. Else why not (the store is then not made). now: for a PORTSC (h2IsPortsc) the register as it reads right
// before the store; not used for any other.
inline const char *h2WriteRefused(uint64_t pa, uint32_t v, const H2Bases &b, uint32_t now = 0xffffffffu)
{
  if (pa & 3) return "unaligned";
  // DWC3 globals (steps 2-3, 6-10, 17). The device controller is never started from here.
  if (pa == kDwc3 + kDctl)
    return (v & (kDctlRunStop | kDctlUlstChngReqMask)) || !(v & kDctlCsftrst) ? "DCTL other than the device soft reset (no RUN_STOP, no link request)" : nullptr;
  if (pa == kDwc3 + kGctl)
    return (v & kGctlCoreSoftReset) || (prtcap(v) != kPrtcapHost && prtcap(v) != kPrtcapDevice) ? "GCTL with a core soft reset, or neither host nor device" : nullptr;
  if (pa == kDwc3 + kGevntSiz) return (v & kGevntSizIntMask) ? nullptr : "GEVNTSIZ with the event interrupt unmasked";
  if (pa == kDwc3 + kGusb2PhyCfg || pa == kDwc3 + kGusb3PipeCtl || pa == kDwc3 + kGuctl || pa == kDwc3 + kGuctl1)
    return nullptr;
  // QSCRATCH (steps 4, 17; GENERAL_CFG is not on the approved table; each behind glueClocked() in Y700UsbHostXhci.h).
  if (pa == kQscratch + kQsHsPhyCtrl || pa == kQscratch + kQsSsPhyCtrl) return nullptr;
  if (pa >= kXhci && pa < kXhci + kXhciBytes) {
    if (!b.op) return "an xHCI store before the capability words were read and approved";
    if (pa == b.op + kOpUsbCmd) return v != 0 && v != kUsbCmdRun && v != kUsbCmdHcrst ? "USBCMD other than 0, RUN or HCRST" : nullptr;
    if (pa == b.op + kOpConfig || pa == b.op + kOpCrcr || pa == b.op + kOpCrcr + 4 || pa == b.op + kOpDcbaap || pa == b.op + kOpDcbaap + 4)
      return nullptr;
    if (h2IsPortsc(pa, b)) {   // Codex round 2 P0-5: change bits cleared, nothing else: no power, reset, disable or link state request
      if (v & ~(kPortNeutral | kPortChangeBits)) return "PORTSC with PED, PR, LWS or WPR (a port disable, reset or link request: not in the H2 list)";
      if (!(v & kPortChangeBits)) return "PORTSC without a change bit to clear";
      if (now == 0xffffffffu || ((v ^ now) & kPortKeeps)) return "PORTSC that would change the port's power, indicator or wake bits";
      return nullptr;
    }
    const uint64_t ir = b.rt + kRtIr0;
    if (pa == ir + kIrIman) return (v & kImanIe) ? "IMAN with IE" : nullptr;
    if (pa == ir + kIrErstsz || pa == ir + kIrErdp || pa == ir + kIrErdp + 4 || pa == ir + kIrErstba || pa == ir + kIrErstba + 4) return nullptr;
    if (pa == b.db) return v ? "a doorbell with a target (only the command ring's)" : nullptr;
    return "an xHCI register not in the H2 write list";
  }
  return "not in the H2 write list";
}

}  // namespace y700usbhost
#endif
