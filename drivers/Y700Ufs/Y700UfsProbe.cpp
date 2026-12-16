// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task K4): y700-ufs=1, the read-only probe. It tells what state the Aloha UEFI firmware left the UFS controller, its clocks and power
// domains and the SMMU route of its stream in, and changes none of it.
//
// This file is the whole probe, a translation unit of its own, and it cannot write:
//   - every window is mapped kIOMapReadOnly, so a store to it would fault (a panic) instead of reaching the hardware;
//   - the only access is mmioRead, one 32-bit load; there is no store helper here, and it calls nothing of Y700UfsRead.cpp;
//   - drivers/Y700Ufs/compile.py checks the object: every store instruction is to the stack (sp or x29), and its undefined symbols are
//     only the mapping and logging calls listed there.
// Order, safest first (the coordinator's rule after K3): GCC (always readable) and TCSR; the controller only when its power domain is on and
// its bus clocks enabled; the PHY never (no reference gives verified PHY status offsets, and an unclocked PHY can stall the bus); the SMMU
// last (global and stream-match registers, which both references read on SM8750 hardware).
// Ported pieces: register facts (Erhai.h), ufsBusClocksOn (GccUfs.h), the controller fields tb322fc's NativeUfs::inspect reads, the takeover
// conditions of reference A's hostStopQueue (Y700UfsHw.h), the SMMU decoding of reference A's planUfsSmmuBank and tb322fc's
// eldenUfsIdentity (Y700UfsSmmu.h). The log lines are this port's.
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include "Y700UfsHw.h"
#include "Y700UfsSmmu.h"
#include "Y700UfsProbe.h"

namespace {
struct RoWindow {
  IOMemoryMap *map;
  uintptr_t va;
};

RoWindow mapReadOnly (uint64_t pa, uint64_t bytes)
{
  RoWindow w = { nullptr, 0 };
  IODeviceMemory *memory = IODeviceMemory::withRange (pa, bytes);
  if (!memory) return w;
  w.map = memory->map (kIOMapAnywhere | Y700_UFS_MAP_CACHE | kIOMapReadOnly);
  memory->release ();
  if (w.map) w.va = static_cast<uintptr_t> (w.map->getVirtualAddress ());
  return w;
}

void unmap (RoWindow &w)
{
  if (w.map) w.map->release ();
  w.map = nullptr; w.va = 0;
}

// One 32-bit load, nothing else.
inline uint32_t mmioRead (uintptr_t va, unsigned offset)
{
  uint32_t value;
  __asm__ volatile ("ldr %w0, [%1]" : "=r" (value) : "r" (va + offset) : "memory");
  return value;
}

const char *onOff (bool on) { return on ? "on" : "off"; }
// A GCC branch control register: bit 0 enable, bit 1 hardware control, bit 31 CLK_OFF (as ufsBusClocksOn reads it).
const char *branch (uint32_t v)
{
  if (!(v & 1)) return (v & 2) ? "off-hw-only" : "off";
  if (v & 0x80000000U) return (v & 2) ? "on-hw-idle" : "stopped";
  return "on";
}
}

Y700UfsVerdict y700ufsProbe (const Y700UfsPlace *place)
{
  Y700UfsVerdict verdict = { 0, 0, nullptr };
  IOLog ("Y700Ufs: probe start (read-only: no MMIO, SMMU, SPMI or GPIO writes)\n");

  // 1. GCC and TCSR.
  RoWindow gcc = mapReadOnly (place->gcc + (GCC_UFS_PHY_GDSCR & ~0xfffU), 0x1000);
  RoWindow phyGdsc = mapReadOnly (place->gcc + GCC_UFS_MEM_PHY_GDSCR, 0x1000);
  const uint64_t clkref = place->tcsr + TCSR_UFS_CLKREF_FROM_BASE;
  RoWindow tcsr = mapReadOnly (clkref & ~0xfffULL, 0x1000);
  if (!gcc.va || !phyGdsc.va || !tcsr.va) {
    IOLog ("Y700Ufs: GCC/TCSR read-only mapping failed (gcc=%d phy=%d tcsr=%d)\n", gcc.va != 0, phyGdsc.va != 0, tcsr.va != 0);
    unmap (gcc); unmap (phyGdsc); unmap (tcsr);
    verdict.stop = "GCC mapping failed";
    IOLog ("Y700Ufs: probe done: power=unknown clocks=unknown hc=not-read link=unknown queue=unknown smmu=not-read read-mode=refused: %s\n", verdict.stop);
    return verdict;
  }
  const unsigned page = GCC_UFS_PHY_GDSCR & ~0xfffU;
  const uint32_t gdsc = mmioRead (gcc.va, GCC_UFS_PHY_GDSCR - page), axi = mmioRead (gcc.va, GCC_UFS_PHY_AXI_ENABLE - page);
  const uint32_t ahb = mmioRead (gcc.va, GCC_UFS_PHY_AHB_ENABLE - page), aggre = mmioRead (gcc.va, GCC_AGGRE_UFS_PHY_AXI_ENABLE - page);
  const uint32_t unipro = mmioRead (gcc.va, GCC_UFS_PHY_UNIPRO_CORE_ENABLE - page), ice = mmioRead (gcc.va, GCC_UFS_PHY_ICE_CORE_ENABLE - page);
  const uint32_t tx0 = mmioRead (gcc.va, GCC_UFS_PHY_TX_SYMBOL0_ENABLE - page), rx0 = mmioRead (gcc.va, GCC_UFS_PHY_RX_SYMBOL0_ENABLE - page);
  const uint32_t rx1 = mmioRead (gcc.va, GCC_UFS_PHY_RX_SYMBOL1_ENABLE - page), aux = mmioRead (gcc.va, GCC_UFS_PHY_PHY_AUX_ENABLE - page);
  const uint32_t memGdsc = mmioRead (phyGdsc.va, 0), ref = mmioRead (tcsr.va, unsigned (clkref & 0xfff));
  unmap (gcc); unmap (phyGdsc); unmap (tcsr);
  IOLog ("Y700Ufs: gcc ufs_gdsc=%08x phy_gdsc=%08x axi=%08x ahb=%08x aggre=%08x unipro=%08x ice=%08x\n", gdsc, memGdsc, axi, ahb, aggre, unipro, ice);
  IOLog ("Y700Ufs: gcc tx0=%08x rx0=%08x rx1=%08x phy_aux=%08x tcsr_clkref=%08x\n", tx0, rx0, rx1, aux, ref);
  const bool powered = gdsc & 0x80000000U, phyPowered = memGdsc & 0x80000000U, clocks = ufsBusClocksOn (gdsc, axi, ahb, aggre);
  IOLog ("Y700Ufs: gcc decoded: power=%s phy_power=%s axi=%s ahb=%s aggre=%s unipro=%s ice=%s tx0=%s rx0=%s rx1=%s phy_aux=%s clkref=%s\n",
         onOff (powered), onOff (phyPowered), branch (axi), branch (ahb), branch (aggre), branch (unipro), branch (ice), branch (tx0), branch (rx0),
         branch (rx1), branch (aux), onOff (ref & 1));
  if (powered) verdict.bits |= kVerdictPowered;
  if (clocks) verdict.bits |= kVerdictClocks;
  IOLog ("Y700Ufs: phy registers not read (no verified offsets); phy_power=%s phy_aux=%s clkref=%s\n", onOff (phyPowered), branch (aux), onOff (ref & 1));

  // 2. The controller, only with power and bus clocks.
  const char *hcState = "not-read", *link = "unknown", *queue = "unknown";
  if (!powered || !clocks) {
    IOLog ("Y700Ufs: clocks off: controller registers not read (power domain %s, bus clocks %s)\n", onOff (powered), onOff (clocks));
    verdict.stop = powered ? "UFS bus clocks off after the firmware" : "UFS power domain off after the firmware";
  } else {
    RoWindow hc = mapReadOnly (place->hc, Y700_UFS_HC_SIZE);
    if (!hc.va) {
      IOLog ("Y700Ufs: controller read-only mapping failed\n");
      verdict.stop = "controller mapping failed";
    } else {
      const uint32_t cap = mmioRead (hc.va, kHcCap), ver = mmioRead (hc.va, kHcVer), pmid = mmioRead (hc.va, kHcHcpmid);
      const uint32_t ahit = mmioRead (hc.va, kHcAhit), is = mmioRead (hc.va, kHcIs), ie = mmioRead (hc.va, kHcIe);
      const uint32_t hcs = mmioRead (hc.va, kHcHcs), hce = mmioRead (hc.va, kHcHce);
      const uint32_t lba = mmioRead (hc.va, kHcUtrlba), lbau = mmioRead (hc.va, kHcUtrlbau), db = mmioRead (hc.va, kHcUtrldbr);
      const uint32_t rsr = mmioRead (hc.va, kHcUtrlrsr), tlba = mmioRead (hc.va, kHcUtmrlba), tlbau = mmioRead (hc.va, kHcUtmrlbau);
      const uint32_t tdb = mmioRead (hc.va, kHcUtmrldbr), trsr = mmioRead (hc.va, kHcUtmrlrsr);
      const uint32_t mcq = (cap & 0x40000000U) ? mmioRead (hc.va, kHcMcqConfig) : 0;
      unmap (hc);
      IOLog ("Y700Ufs: hc cap=%08x ver=%08x hcpmid=%08x ahit=%08x is=%08x ie=%08x hcs=%08x hce=%08x\n", cap, ver, pmid, ahit, is, ie, hcs, hce);
      IOLog ("Y700Ufs: hc utrl=%08x%08x run=%x db=%08x utmrl=%08x%08x run=%x db=%08x mcq=%08x\n", lbau, lba, rsr, db, tlbau, tlba, trsr, tdb, mcq);
      // HCS: 0 device present, 1 UTRL ready, 2 UTMRL ready, 3 UIC command ready, 10:8 UPMCRS. IS: 5 UHXS (hibernate exit), 6 UHES (enter),
      // 10 UCCS. AHIT nonzero: the controller puts the link into Hibern8 by itself when idle.
      IOLog ("Y700Ufs: hc decoded: enabled=%u device=%u utrl_ready=%u utmrl_ready=%u uic_ready=%u upmcrs=%u hibern8_enter_seen=%u exit_seen=%u "
             "auto_hibern8=%s fatal=%u mcq=%u addr64=%u slots=%u\n",
             hce & 1, hcs & 1, (hcs >> 1) & 1, (hcs >> 2) & 1, (hcs >> 3) & 1, (hcs >> 8) & 7, (is >> 6) & 1, (is >> 5) & 1,
             (ahit & 0x3ff) ? "on" : "off", (is & kUfsFatalStatus) != 0, (cap >> 30) & 1, (cap >> 24) & 1, (cap & 0x1f) + 1);
      verdict.bits |= kVerdictHcRead;
      hcState = (hce & 1) ? "enabled" : "disabled";
      link = !(hce & 1) ? "controller-off" : !(hcs & 1) ? "no-device" : (hcs & 0x0f) == 0x0f ? "ready" : "not-ready";
      queue = db || tdb ? "busy" : (rsr & 1) ? "idle" : "stopped";
      if (hce & 1) verdict.bits |= kVerdictHcEnabled;
      const char *refusal = ufsTakeoverRefusal (cap, mcq, hce, hcs, db, tdb, is);
      if (!refusal) verdict.bits |= kVerdictTakeover;
      else verdict.stop = refusal;
    }
  }

  // 3. The SMMU route of the UFS stream.
  const char *smmuState = "not-read";
  RoWindow smmu = mapReadOnly (place->smmu, Y700_UFS_SMMU_SIZE);
  if (!smmu.va) {
    IOLog ("Y700Ufs: SMMU read-only mapping failed\n");
    if (!verdict.stop) verdict.stop = "SMMU mapping failed";
  } else {
    const uintptr_t s = smmu.va;
    const uint32_t cr0 = mmioRead (s, 0), idr0 = mmioRead (s, 0x20), idr1 = mmioRead (s, 0x24), idr2 = mmioRead (s, 0x28), gfsr = mmioRead (s, 0x48);
    const unsigned streams = idr0 & 255, banks = idr1 & 255, pages = 1U << (((idr1 >> 28) & 7) + 1);
    IOLog ("Y700Ufs: smmu cr0=%08x idr0=%08x idr1=%08x idr2=%08x gfsr=%08x streams=%u banks=%u pages=%u clientpd=%u unmatched=%s ias=%u oas=%u ubs=%u\n",
           cr0, idr0, idr1, idr2, gfsr, streams, banks, pages, cr0 & 1, (cr0 >> 10) & 1 ? "fault" : "bypass",
           ufsSmmuAddressBits (idr2 & 15), ufsSmmuAddressBits ((idr2 >> 4) & 15), ufsSmmuAddressBits ((idr2 >> 8) & 15));
    const bool geometry = !(idr1 & 0x80000000U) && (pages + banks) * 4096ULL <= Y700_UFS_SMMU_SIZE;   // 4 KiB pages, banks inside the window
    unsigned valid = 0, matches = 0, firstType = 4;
    bool translating = false;
    for (unsigned i = 0; i < streams; ++i) {
      const uint32_t smr = mmioRead (s, 0x800 + 4 * i);
      if (!(smr & 0x80000000U)) continue;
      ++valid;
      const uint32_t mask = (smr >> 16) & 0x7fff;
      if (((smr ^ place->sid) & 0xffff & ~mask) != 0) continue;
      const uint32_t s2cr = mmioRead (s, 0xc00 + 4 * i), type = (s2cr >> 16) & 3, bank = s2cr & 255;
      if (!matches++) firstType = type;
      static const char *const types[4] = { "translate", "bypass", "fault", "reserved" };
      if (type == 0 && bank < banks && geometry) {
        const uintptr_t cb = s + (pages + bank) * 4096;
        const uint32_t cbar = mmioRead (s, 0x1000 + 4 * bank), cba2r = mmioRead (s, 0x1800 + 4 * bank);
        const uint32_t sctlr = mmioRead (cb, 0x0), tcr = mmioRead (cb, 0x30), lo = mmioRead (cb, 0x20), hi = mmioRead (cb, 0x24);
        const uint32_t fsr = mmioRead (cb, 0x58);
        if (sctlr & 1) translating = true;
        IOLog ("Y700Ufs: smmu sid%x slot=%u smr=%08x s2cr=%08x type=%s bank=%u cbar=%08x cba2r=%08x sctlr=%08x tcr=%08x ttbr0=%08x%08x fsr=%08x\n",
               unsigned (place->sid), i, smr, s2cr, types[type], bank, cbar, cba2r, sctlr, tcr, hi, lo, fsr);
      } else {
        IOLog ("Y700Ufs: smmu sid%x slot=%u smr=%08x s2cr=%08x type=%s bank=%u\n", unsigned (place->sid), i, smr, s2cr, types[type], bank);
      }
    }
    IOLog ("Y700Ufs: smmu %u valid stream-match groups, %u match SID 0x%x\n", valid, matches, unsigned (place->sid));
    // The kernel's memory (README "Memory"): every DMA buffer lies in 0x880000000..0xc00000000.
    const EldenUfsIdentity id = ufsIdentityRoute (uint16_t (place->sid), 0x880000000ULL, 0x380000000ULL,
                                                  [s](unsigned offset) { return mmioRead (s, offset); });
    unmap (smmu);
    IOLog ("Y700Ufs: smmu identity check (tb322fc eldenUfsIdentity, and UBS): %s\n", id.error ? id.error : "ok, DMA addresses are physical");
    if (matches > 1) smmuState = "conflict";
    else if (!matches) smmuState = (cr0 & 1) ? "clientpd-bypass" : (cr0 >> 10) & 1 ? "unmatched-fault" : "unmatched-bypass";
    else if (firstType == 1) smmuState = "bypass";
    else if (firstType == 2) smmuState = "fault";
    else if (firstType == 0 && translating) smmuState = "translating";
    else if (firstType == 0 && !id.error) smmuState = "identity-cb";
    else smmuState = "not-proven";
    if (!id.error) verdict.bits |= kVerdictSmmuIdentity;
    else if (!verdict.stop) verdict.stop = "SMMU route of SID 0x60 not proven identity (an SMMU write would be needed)";
  }

  const char *clockState = !powered ? "power-off" : clocks ? "on" : "off";
  if ((verdict.bits & kVerdictReadable) == kVerdictReadable) verdict.stop = nullptr;
  IOLog ("Y700Ufs: probe done: power=%s clocks=%s hc=%s link=%s queue=%s smmu=%s read-mode=%s%s\n", onOff (powered), clockState, hcState, link,
         queue, smmuState, verdict.stop ? "refused: " : "possible", verdict.stop ? verdict.stop : "");
  return verdict;
}
