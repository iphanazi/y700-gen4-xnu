// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task P1): the half of the power probe that only loads (docs/power-plan.md section 5): the port pins (TLMM), the AOSS mailbox, the apps
// RSC, cmd-db, and in SMEM the ADSP's items: SMP2P, GLINK, the crash reason. It says which of the plan's three states the ADSP is in.
// This file cannot write (the rules of Y700UsbHostRead.cpp, task U3): every window is mapped kIOMapReadOnly; the one accessor is rd(), the
// allowlist first, then one 32-bit load; compile.py checks that the object stores only to its own stack and has no smc/hvc.
// Not read: the ADSP's own registers (remoteproc@6800000). No source we have reads them from the application processor, Linux's PAS driver never
// touches them, and with the DSP's power off such a load can hang the bus. Not asked: TrustZone's PAS state (it needs SCM calls).
// A line comes before every block, so that a hang or an abort is attributable to it.
#include "Y700PowerProbeWin.h"
#include "Y700PowerProbeLogic.h"
#include "Y700PowerProbe.h"

using namespace y700power;

namespace {
#define PROBE_PART __attribute__ ((noinline))

PROBE_PART uint32_t readPins ()
{
  IOLog ("Y700PowerProbe: reading TLMM %#llx: gpio29, gpio61\n", kTlmm);
  Win a = mapReadOnly (Block::Tlmm, kTlmm, 0x1d000, 0x1000);
  Win b = mapReadOnly (Block::Tlmm, kTlmm, 0x3d000, 0x1000);
  const uint32_t c29 = rd (a, kGpio29Ctl), i29 = rd (a, kGpio29Io), c61 = rd (b, kGpio61Ctl), i61 = rd (b, kGpio61Io);
  const uint32_t refused = a.refused + b.refused;
  drop (a); drop (b);
  IOLog ("Y700PowerProbe: pins: gpio29 ctl=%08x io=%08x (%s), gpio61 ctl=%08x io=%08x (orientation %u)\n", c29, i29,
         refused ? "unread" : (i29 & 1) ? "short-edge port" : "long-edge port", c61, i61, i61 & 1);
  return refused;
}

// The composite state in the low half, the refused count in the high one.
PROBE_PART uint64_t readAoss ()
{
  IOLog ("Y700PowerProbe: reading AOSS %#llx: the QMP mailbox's magic and link words\n", kAoss);
  Win w = mapReadOnly (Block::Aoss, kAoss, 0, 0x400);
  const uint32_t m = rd (w, kQmpMagic), c = rd (w, kQmpUcoreLink), d = rd (w, kQmpMcoreLink), e = rd (w, kQmpUcoreCh), f = rd (w, kQmpMcoreCh);
  const uint32_t refused = w.refused, state = refused ? 0 : aossState (m, c, d, e, f);
  drop (w);
  IOLog ("Y700PowerProbe: aoss: magic=%08x +0c=%08x +14=%08x +24=%08x +2c=%08x -> %x (elden %x)\n", m, c, d, e, f, state, kEldenAoss);
  return state | uint64_t (refused) << 32;
}

PROBE_PART uint64_t readRsc ()
{
  IOLog ("Y700PowerProbe: reading RSC DRV-2 %#llx: its id\n", kRsc);
  Win w = mapReadOnly (Block::Rsc, kRsc, 0, 0x1000);
  const uint32_t id = rd (w, 0), refused = w.refused;
  drop (w);
  IOLog ("Y700PowerProbe: rsc: drv2 id=%08x (elden %x)\n", id, kEldenRsc);
  return id | uint64_t (refused) << 32;
}

// Bit 0: both rails are named.
PROBE_PART uint64_t readCmdDb ()
{
  IOLog ("Y700PowerProbe: reading cmd-db %#llx: lcx.lvl, lmx.lvl\n", kCmdDb);
  Win w = mapReadOnly (Block::CmdDb, kCmdDb, 0, kCmdDbBytes);
  auto load = [&] (Block b, uint32_t off) __attribute__ ((always_inline)) -> uint32_t { return b == Block::CmdDb ? rd (w, off) : 0; };
  const CmdDb lcx = cmdDbArc (load, "lcx.lvl"), lmx = cmdDbArc (load, "lmx.lvl");
  const uint32_t refused = w.refused;
  drop (w);
  IOLog ("Y700PowerProbe: cmd-db: lcx.lvl %s %#x, lmx.lvl %s %#x\n", statusName (lcx.status), lcx.addr, statusName (lmx.status), lmx.addr);
  return uint64_t (!refused && !lcx.status && !lmx.status) | uint64_t (refused) << 32;
}

// A partition of two hosts: the table page, then the partition's own header. status kUnread: a window did not map.
PROBE_PART Part findPart (uint16_t a, uint16_t b)
{
  Win t = mapReadOnly (Block::Smem, kSmem, kSmemToc, 0x1000);
  auto table = [&] (Block, uint32_t off) __attribute__ ((always_inline)) -> uint32_t { return rd (t, off); };
  Part p = smemPartition (table, a, b);
  if (t.refused) p.status = kUnread;
  drop (t);
  if (p.status) return p;
  Win h = mapReadOnly (Block::Smem, kSmem, p.offset & ~0xfffu, (p.offset & 0xfff) + kPartHeader > 0x1000 ? 0x2000 : 0x1000);
  auto head = [&] (Block, uint32_t off) __attribute__ ((always_inline)) -> uint32_t { return rd (h, off); };
  if (!smemHeaderOk (head, p, a, b)) p.status = kBadPartition;
  if (h.refused) p.status = kUnread;
  drop (h);
  return p;
}

// Windows of SMEM cover whole pages of one checked partition, never anything else.
Y700_INLINE Win mapPart (const Part &p)
{
  const uint32_t first = p.offset & ~0xfffu, end = (p.offset + p.size + 0xfff) & ~0xfffu;
  return mapReadOnly (Block::Smem, kSmem, first, end - first);
}

PROBE_PART Item findItem (Part p, uint16_t id)
{
  if (p.status) return { p.status, 0, 0 };
  Win w = mapPart (p);
  auto load = [&] (Block, uint32_t off) __attribute__ ((always_inline)) -> uint32_t { return rd (w, off); };
  Item it = smemFind (load, p, id);
  if (w.refused) it.status = kUnread;
  drop (w);
  return it;
}

PROBE_PART Smp2p readSmp2p (Part p, Item it)
{
  Win w = mapPart (p);
  auto load = [&] (Block, uint32_t off) __attribute__ ((always_inline)) -> uint32_t { return rd (w, off); };
  Smp2p s = smp2pIn (load, it);
  if (w.refused) s.status = kUnread;
  drop (w);
  return s;
}

// These three return their refused loads (namesChannel from bit 1 up, bit 0 its answer), so that the done line counts them.
PROBE_PART uint32_t showDescriptor (Part p, Item it)
{
  if (it.status || it.size < 16) { IOLog ("Y700PowerProbe: glink-desc: item 478 %s (%u bytes): no FIFO indices\n", statusName (it.status), it.size); return 0; }
  Win w = mapPart (p);
  const uint32_t a = rd (w, it.offset), b = rd (w, it.offset + 4), c = rd (w, it.offset + 8), d = rd (w, it.offset + 12), refused = w.refused;
  drop (w);
  IOLog ("Y700PowerProbe: glink-desc: %s tx tail=%u head=%u, rx tail=%u head=%u\n", refused ? "UNREAD" : "read:", a, b, c, d);
  return refused;
}

// pmic-glink has no SMEM item of its own: its channel shows only as a name in GLINK's FIFOs, once the ADSP or a host opened it.
PROBE_PART uint32_t namesChannel (Part p, Item it)
{
  if (it.status) return 0;
  Win w = mapPart (p);
  auto load = [&] (Block, uint32_t off) __attribute__ ((always_inline)) -> uint32_t { return rd (w, off); };
  const bool yes = fifoNames (load, it, "PMIC_RTR_ADSP_APPS");
  const uint32_t refused = w.refused;
  drop (w);
  return refused ? refused << 1 : uint32_t (yes);
}

PROBE_PART uint32_t showCrash (Part p, Item it)
{
  if (it.status || it.size < 4) { IOLog ("Y700PowerProbe: crash: item 423 %s (%u bytes)\n", statusName (it.status), it.size); return 0; }
  Win w = mapPart (p);
  const uint32_t first = rd (w, it.offset), refused = w.refused;
  drop (w);
  IOLog ("Y700PowerProbe: crash: item 423 present, %u bytes, first word %08x (%s)\n", it.size, first, refused ? "UNREAD" : (first & 0xff) ? "holds a text: an earlier crash" : "empty");
  return refused;
}

bool known (int32_t status) { return status == kOk || status == kMissing; }
}

uint64_t y700powerReads ()
{
  Reads r = { kUnclear, 0, 0, false };
  r.refused = readPins ();
  const uint64_t aoss = readAoss (), rsc = readRsc (), db = readCmdDb ();
  r.refused += uint32_t (aoss >> 32) + uint32_t (rsc >> 32) + uint32_t (db >> 32);
  r.cmddb = db & 1;

  IOLog ("Y700PowerProbe: reading SMEM %#llx: the partition table, then the APPS/ADSP and the global partition; if the log ends here, an SMEM page aborted\n", kSmem);
  const Part adsp = findPart (kHostApps, kHostAdsp), global = findPart (kHostGlobal, kHostGlobal);
  IOLog ("Y700PowerProbe: smem: APPS/ADSP partition %s (+%#x, %#x bytes), global partition %s (+%#x, %#x bytes)\n", statusName (adsp.status), adsp.offset,
         adsp.size, statusName (global.status), global.offset, global.size);
  const Item in = findItem (adsp, kItemSmp2pIn), out = findItem (adsp, kItemSmp2pOut), desc = findItem (adsp, kItemGlinkDesc);
  const Item tx = findItem (adsp, kItemGlinkTx), rx = findItem (adsp, kItemGlinkRx), crash = findItem (global, kItemCrash);
  r.items = uint32_t (!in.status) | uint32_t (!out.status) << 1 | uint32_t (!desc.status) << 2 | uint32_t (!tx.status) << 3 | uint32_t (!rx.status) << 4 |
            uint32_t (!adsp.status) << 8 | uint32_t (!global.status) << 9;
  const bool clean = known (in.status) && known (out.status) && known (desc.status) && known (tx.status) && known (rx.status) && !global.status;

  const Smp2p s = in.status ? Smp2p { in.status, -1, 0, 0 } : readSmp2p (adsp, in);
  IOLog ("Y700PowerProbe: smp2p-in: item 443 %s (%u bytes), slave-kernel index %d value %08x (fatal %u ready %u handover %u stop-ack %u), item 429 (ours) %s\n",
         smp2pName (s.status), in.size, s.index, s.value, s.value & 1, s.value >> 1 & 1, s.value >> 2 & 1, s.value >> 3 & 1, statusName (out.status));
  IOLog ("Y700PowerProbe: glink: item 478 %s (%u bytes), 479 %s (%u bytes), 480 %s (%u bytes)\n", statusName (desc.status), desc.size, statusName (tx.status),
         tx.size, statusName (rx.status), rx.size);
  r.refused += showDescriptor (adsp, desc);
  const uint32_t ours = namesChannel (adsp, tx), theirs = namesChannel (adsp, rx);
  r.refused += (ours >> 1) + (theirs >> 1);
  IOLog ("Y700PowerProbe: pmic-glink: channel PMIC_RTR_ADSP_APPS named in our FIFO %s, in the ADSP's FIFO %s\n", ours > 1 ? "UNREAD" : ours ? "yes" : "no",
         theirs > 1 ? "UNREAD" : theirs ? "yes" : "no");
  r.refused += showCrash (global, crash);
  r.verdict = adspVerdict (r.items, clean, s, uint32_t (aoss), uint32_t (rsc));
  IOLog ("Y700PowerProbe: adsp: %s (items %#x, elden %#x; %s)\n", adspName (r.verdict), r.items, kEldenItems,
         r.verdict == kCold ? "all as elden read it before its ADSP start" : r.verdict == kRunning ? "SMP2P says ready" : "neither cold nor running: P2 must not load it");
  IOLog ("Y700PowerProbe: pas: not read: remoteproc registers 0x6800000 (bus hang if the DSP is off), PAS state (needs SCM); the adsp line is the evidence\n");
  return packReads (r);
}
