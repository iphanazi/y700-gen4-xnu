// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task G0): the probe's two DRAM tables, read after every register block (Y700GpuProbeRead.cpp calls this last): cmd-db (the ARCs and
// BCMs the GPU votes on) and SMEM socinfo (the SoC id). Both are no-map reserved memory written by the boot firmware; nothing here is a
// register. Same window and accessor as the register probe (Y700GpuProbeWin.h: kIOMapReadOnly, the allowlist, one load). The walkers are the
// host-tested cmdDbFind, cmdDbArc and smemSocInfo of Y700GpuProbeHw.h; they return their results through out-parameters on this file's
// stack, which is why this file is audited apart from the register probe (compile.py: its calls and inline assembly, not its stores).
// SMEM is last: on the reference's tablet any SMEM page but the two the allowlist admits took a synchronous external abort.
#include "Y700GpuProbeWin.h"
#include "Y700GpuProbe.h"

using namespace y700gpu;

namespace {
bool readerRead (void *cookie, uint32_t offset, uint32_t *value)
{
  Win &w = *static_cast<Win *> (cookie);
  if (!inside (w, offset)) { ++w.refused; return false; }
  *value = rd (w, offset);
  return true;
}
}

Y700GpuMemResult y700gpuProbeMemory (const Y700GpuPlace *place)
{
  Y700GpuMemResult res = { "unread", 0, false };
  // 7. cmd-db (DRAM, no-map reserved): the ARCs and BCMs the GPU uses.
  IOLog ("Y700Gpu: cmd-db %#llx: cx.lvl, mx.lvl, gfx.lvl, SH0, MC0, ACV, CN0\n", place->cmddb);
  {
    Win w = mapReadOnly (Block::CmdDb, place->cmddb, 0, kCmdDbBytes);
    if (!w.va) {
      IOLog ("Y700Gpu: cmd-db read-only mapping failed\n");
      res.cmddb = "unmapped";
    } else {
      const Reader r = { &w, readerRead };
      uint32_t version = 0;
      r.le32 (0, &version);
      bool ok = true;
      static const char *const arcs[] = { "cx.lvl", "mx.lvl", "gfx.lvl" };
      for (const char *name : arcs) {
        ArcLevels a;
        if (const char *why = cmdDbArc (r, name, &a)) { IOLog ("Y700Gpu: cmd-db %s: %s\n", name, why); ok = false; continue; }
        IOLog ("Y700Gpu: cmd-db %s: addr %#x, %u levels: %x %x %x %x %x %x %x %x %x %x %x %x %x %x %x %x\n", name, a.addr, a.count, a.vlvl[0], a.vlvl[1],
               a.vlvl[2], a.vlvl[3], a.vlvl[4], a.vlvl[5], a.vlvl[6], a.vlvl[7], a.vlvl[8], a.vlvl[9], a.vlvl[10], a.vlvl[11], a.vlvl[12], a.vlvl[13],
               a.vlvl[14], a.vlvl[15]);
      }
      static const char *const bcms[] = { "SH0", "MC0", "ACV", "CN0" };
      for (const char *name : bcms) {
        CmdDbEntry e;
        if (const char *why = cmdDbFind (r, name, CMDDB_BCM, &e)) { IOLog ("Y700Gpu: cmd-db %s: %s\n", name, why); ok = false; continue; }
        uint32_t unit = 0, width = 0;
        uint8_t vcd = 0;
        const bool aux = e.auxLen >= 8 && r.le32 (e.auxOffset, &unit) && r.le16 (e.auxOffset + 4, &width) && r.byte (e.auxOffset + 6, &vcd);
        IOLog ("Y700Gpu: cmd-db %s: addr %#x aux %u bytes%s unit %u width %u vcd %u\n", name, e.addr, e.auxLen, aux ? "" : " (not decoded)", unit, width, vcd);
      }
      res.cmddb = ok ? "ok" : "incomplete";
      IOLog ("Y700Gpu: cmd-db: version %#x, %s\n", version, res.cmddb);
      if (w.refused) IOLog ("Y700Gpu: cmd-db: %u reads refused by the allowlist\n", w.refused);
    }
    drop (w);
  }

  // 8. SMEM socinfo, last.
  IOLog ("Y700Gpu: SMEM %#llx: socinfo (item 137); only the pages readable on the reference's tablet; if the log ends here, an SMEM page aborted\n",
         place->smem);
  {
    Win w = mapReadOnly (Block::Smem, place->smem, 0, kSmemBytes);
    if (!w.va) IOLog ("Y700Gpu: SMEM read-only mapping failed\n");
    else {
      const Reader r = { &w, readerRead };
      SocInfo s;
      if (const char *why = smemSocInfo (r, &s)) IOLog ("Y700Gpu: SMEM: %s\n", why);
      else {
        res.socRead = true;
        res.soc = s.id;
        IOLog ("Y700Gpu: SMEM socinfo: fmt %#x id %u version %#x (item at %#x, %u bytes, %s list)\n", s.fmt, s.id, s.version, s.itemOffset, s.itemBytes,
               s.uncached ? "uncached" : "cached");
      }
      if (w.refused) IOLog ("Y700Gpu: SMEM: %u reads refused by the allowlist\n", w.refused);
    }
    drop (w);
  }

  return res;
}
