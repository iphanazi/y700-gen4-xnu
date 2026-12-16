// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task P1): the read-only window and its one accessor (Y700PowerProbeRead.cpp). Every window is mapped kIOMapReadOnly and
// uncached; rd() checks the allowlist (powerAllowed) and the window's bounds, then issues one 32-bit load. There is no store helper.
// Ported from drivers/Y700UsbHost/Y700UsbHostWin.h (task U3, after task G0), with this
// driver's Block and allowlist. The helpers are always inlined, so that a window (a local of the probe) is only ever stored to on the probe's
// own stack (compile.py checks that).
#ifndef Y700_POWER_PROBE_WIN_H
#define Y700_POWER_PROBE_WIN_H
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include "Y700PowerProbeHw.h"

namespace y700power {
namespace {
// A window covers the block's offsets [first, first + bytes): blockPa + first is what is mapped.
struct Win {
  IOMemoryMap *map;
  uintptr_t va;
  uint32_t first, bytes;
  Block block;
  uint32_t refused;
};

__attribute__ ((always_inline)) inline Win mapReadOnly (Block block, uint64_t blockPa, uint32_t first, uint32_t bytes)
{
  Win w = { nullptr, 0, first, 0, block, 0 };
  IODeviceMemory *memory = IODeviceMemory::withRange (blockPa + first, bytes);
  if (!memory) return w;
  w.map = memory->map (kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly);
  memory->release ();
  if (w.map) { w.va = static_cast<uintptr_t> (w.map->getVirtualAddress ()); w.bytes = bytes; }
  return w;
}

__attribute__ ((always_inline)) inline bool inside (const Win &w, uint32_t offset)
{
  return w.va && offset >= w.first && w.bytes >= 4 && offset - w.first <= w.bytes - 4 && powerAllowed (w.block, offset);
}

__attribute__ ((always_inline)) inline void drop (Win &w)
{
  if (w.map) w.map->release ();
  w.map = nullptr; w.va = 0;
}

// The one accessor: allowlist, bounds, then one 32-bit load. A refused offset is not read; it reads as all ones (= off) and is counted.
__attribute__ ((always_inline)) inline uint32_t rd (Win &w, uint32_t offset)
{
  if (!inside (w, offset)) {
    ++w.refused;
    return 0xffffffffu;
  }
  uint32_t value;
  __asm__ volatile ("ldr %w0, [%1]" : "=r" (value) : "r" (w.va + (offset - w.first)) : "memory");
  return value;
}

// The window of a block that holds the offset (the first of up to three); none: the load is refused through the first window.
__attribute__ ((always_inline)) inline uint32_t rdAny (Win &a, Win &b, Win &c, uint32_t offset)
{
  if (inside (b, offset)) return rd (b, offset);
  if (inside (c, offset)) return rd (c, offset);
  return rd (a, offset);
}
}
}
#endif
