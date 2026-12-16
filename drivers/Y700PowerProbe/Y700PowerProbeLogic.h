// SPDX-License-Identifier: MIT AND BSD-2-Clause-Patent
// Y700 (task P1): what the probe's readings say. Portable (tests/power_test.cpp). Every access goes through `load (Block, offset)`, which the
// kext answers with its one accessor and the test with a fake memory. Results are at most 16 bytes, so that the kernel side gets them in
// registers and stores nothing but to its own stack (compile.py).
// Ported (read-only halves): onepluspad-2pro-macos@479ada0:drivers/soc/power/Sm8750Power/QcomSmem.c (qcom_smem_partition, walk_uncached,
// qcom_smem_find) and QcomSmp2p.c (qcom_smp2p_check_in, qcom_smp2p_find_in); cmd-db after drivers/Y700GpuProbe/Y700GpuProbeHw.h cmdDbFind (task
// G0). The Type-C and charger decoders and the verdict are ours, from the register facts cited in Y700PowerProbeHw.h.
#ifndef Y700_POWER_PROBE_LOGIC_H
#define Y700_POWER_PROBE_LOGIC_H
#include "Y700PowerProbeHw.h"

namespace y700power {
#define Y700_INLINE __attribute__ ((always_inline)) inline

// ------------------------------------------------------------------------------------------------------------- SMEM
enum : int32_t { kOk = 0, kNoTable = -1, kNoPartition = -2, kBadPartition = -3, kCorrupt = -4, kMissing = -5, kUnread = -6 };
inline const char *statusName (int32_t s)
{
  switch (s) {
    case kOk: return "present";
    case kNoTable: return "no-table";
    case kNoPartition: return "no-partition";
    case kBadPartition: return "bad-partition";
    case kCorrupt: return "corrupt";
    case kMissing: return "absent";
    default: return "unread";
  }
}
struct Part { int32_t status; uint32_t offset, size, cacheline; };
struct Item { int32_t status; uint32_t offset, size; };
constexpr uint32_t kTocMagic = 0x434f5424, kPartMagic = 0x54525024, kCanary = 0xa5a5, kPartHeader = 32, kEntry = 16;
constexpr uint32_t kMaxPartition = 0x100000;

// The partition of two hosts, from the table page alone (the partition itself is not mapped yet).
template <class L> Y700_INLINE Part smemPartition (L &load, uint16_t a, uint16_t b)
{
  if (load (Block::Smem, kSmemToc) != kTocMagic || load (Block::Smem, kSmemToc + 4) != 1) return { kNoTable, 0, 0, 0 };
  const uint32_t count = load (Block::Smem, kSmemToc + 8);
  if (!count || count > (0x1000 - 32) / 48) return { kNoTable, 0, 0, 0 };
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t e = kSmemToc + 32 + 48 * i, offset = load (Block::Smem, e), size = load (Block::Smem, e + 4), hosts = load (Block::Smem, e + 12);
    const uint32_t line = load (Block::Smem, e + 16);
    if (!offset || !size) continue;
    if (hosts != (uint32_t (a) | uint32_t (b) << 16) && hosts != (uint32_t (b) | uint32_t (a) << 16)) continue;
    if (offset < 0x1000 || (offset & 7) || (size & 7) || size < kPartHeader + 2 * kEntry || size > kMaxPartition || offset > kSmemToc ||
        size > kSmemToc - offset || (line & (line - 1)) || line > 0x1000)
      return { kBadPartition, 0, 0, 0 };
    return { kOk, offset, size, line ? line : 8u };
  }
  return { kNoPartition, 0, 0, 0 };
}
// The partition's own header agrees with the table (after it is mapped).
template <class L> Y700_INLINE bool smemHeaderOk (L &load, const Part &p, uint16_t a, uint16_t b)
{
  const uint32_t hosts = load (Block::Smem, p.offset + 4), freeUp = load (Block::Smem, p.offset + 12), freeDown = load (Block::Smem, p.offset + 16);
  return load (Block::Smem, p.offset) == kPartMagic && (hosts == (uint32_t (a) | uint32_t (b) << 16) || hosts == (uint32_t (b) | uint32_t (a) << 16)) &&
         load (Block::Smem, p.offset + 8) == p.size && freeUp >= kPartHeader && freeUp <= freeDown && freeDown <= p.size;
}
// An item: first the uncached list (up from the header), then the cached one (down from the end).
template <class L> Y700_INLINE Item smemFind (L &load, const Part &p, uint16_t item)
{
  if (p.status) return { p.status, 0, 0 };
  const uint32_t end = load (Block::Smem, p.offset + 12), last = load (Block::Smem, p.offset + 16);
  if (end < kPartHeader || end > last || last > p.size) return { kCorrupt, 0, 0 };
  uint32_t at = kPartHeader;
  while (at < end) {
    if (end - at < kEntry) return { kCorrupt, 0, 0 };
    const uint32_t w0 = load (Block::Smem, p.offset + at), size = load (Block::Smem, p.offset + at + 4), pads = load (Block::Smem, p.offset + at + 8);
    const uint64_t next = uint64_t (at) + kEntry + (pads >> 16) + size;
    if ((w0 & 0xffff) != kCanary || next > end || (pads & 0xffff) > size) return { kCorrupt, 0, 0 };
    if ((w0 >> 16) == item) return { kOk, p.offset + at + kEntry + (pads >> 16), size - (pads & 0xffff) };
    at = uint32_t (next);
  }
  const uint32_t header = (kEntry + p.cacheline - 1) & ~(p.cacheline - 1);
  uint32_t e = p.size;
  while (e > last) {
    if (e - last < header) return { kCorrupt, 0, 0 };
    e -= header;
    const uint32_t w0 = load (Block::Smem, p.offset + e), size = load (Block::Smem, p.offset + e + 4), pads = load (Block::Smem, p.offset + e + 8);
    if ((w0 & 0xffff) != kCanary || size > e - last || (pads & 0xffff) > size) return { kCorrupt, 0, 0 };
    e -= size;
    if ((w0 >> 16) == item) return { kOk, p.offset + e, size - (pads & 0xffff) };
  }
  return { kMissing, 0, 0 };
}

// ------------------------------------------------------------------------------------------------------------- SMP2P
// status 0: the item is the ADSP's, for us; index -1: it has no entry "slave-kernel" (value then 0).
enum : int32_t { kSmBadMagic = -11, kSmBadVersion = -12, kSmBadHosts = -13, kSmBadCounts = -14, kSmShort = -15 };
struct Smp2p { int32_t status, index; uint32_t value, entries; };
inline const char *smp2pName (int32_t s)
{
  switch (s) {
    case kOk: return "valid";
    case kSmBadMagic: return "bad-magic";
    case kSmBadVersion: return "bad-version";
    case kSmBadHosts: return "bad-hosts";
    case kSmBadCounts: return "bad-counts";
    case kSmShort: return "too-short";
    default: return statusName (s);
  }
}
template <class L> Y700_INLINE Smp2p smp2pIn (L &load, const Item &it)
{
  if (it.status) return { it.status, -1, 0, 0 };
  if (it.size < 20) return { kSmShort, -1, 0, 0 };
  if (load (Block::Smem, it.offset) != 0x504d5324u) return { kSmBadMagic, -1, 0, 0 };
  if ((load (Block::Smem, it.offset + 4) & 0xff) != 1) return { kSmBadVersion, -1, 0, 0 };
  if (load (Block::Smem, it.offset + 8) != (uint32_t (kHostAdsp) | uint32_t (kHostApps) << 16)) return { kSmBadHosts, -1, 0, 0 };
  const uint32_t counts = load (Block::Smem, it.offset + 12), total = counts & 0xffff, valid = counts >> 16;
  if (total > 16 || valid > total || it.size < 20 + 20 * total) return { kSmBadCounts, -1, 0, counts };
  for (uint32_t i = 0; i < valid; ++i) {                                      // "slave-kernel", zero-padded to 16 bytes
    const uint32_t n = it.offset + 20 + 20 * i;
    if (load (Block::Smem, n) == 0x76616c73u && load (Block::Smem, n + 4) == 0x656b2d65u && load (Block::Smem, n + 8) == 0x6c656e72u &&
        !(load (Block::Smem, n + 12) & 0xff))
      return { kOk, int32_t (i), load (Block::Smem, n + 16), valid };
  }
  return { kOk, -1, 0, valid };
}

// GLINK: is the channel name of pmic-glink in a FIFO (an OPEN command that went through it)? Bounded by the item's size.
template <class L> Y700_INLINE bool fifoNames (L &load, const Item &it, const char *name)
{
  if (it.status) return false;
  uint32_t m = 0;
  for (uint32_t i = 0; i + 4 <= it.size && i < 0x8000; i += 4) {
    const uint32_t w = load (Block::Smem, it.offset + i);
    for (unsigned b = 0; b < 4; ++b) {
      const char c = char (w >> (8 * b));
      m = c == name[m] ? m + 1 : c == name[0] ? 1 : 0;                        // the name's first letter pair does not come again inside it
      if (!name[m]) return true;
    }
  }
  return false;
}

// ------------------------------------------------------------------------------------------------------------- cmd-db
struct CmdDb { int32_t status; uint32_t addr; };   // kOk, kMissing, kNoTable (no magic), kCorrupt
template <class L> Y700_INLINE uint32_t le16 (L &load, Block b, uint32_t off) { return load (b, off & ~3u) >> (8 * (off & 2)) & 0xffff; }
template <class L> Y700_INLINE CmdDb cmdDbArc (L &load, const char (&name)[8])     // 7 letters or fewer: the rest of the 8 bytes is zero
{
  if (load (Block::CmdDb, 4) != 0x0c0330dbu) return { kNoTable, 0 };
  const uint32_t lo = uint32_t (uint8_t (name[0])) | uint32_t (uint8_t (name[1])) << 8 | uint32_t (uint8_t (name[2])) << 16 | uint32_t (uint8_t (name[3])) << 24;
  const uint32_t hi = uint32_t (uint8_t (name[4])) | uint32_t (uint8_t (name[5])) << 8 | uint32_t (uint8_t (name[6])) << 16 | uint32_t (uint8_t (name[7])) << 24;
  for (uint32_t i = 0; i < 8; ++i) {
    const uint32_t h = 8 + 16 * i, id = le16 (load, Block::CmdDb, h), t = 144 + le16 (load, Block::CmdDb, h + 2), count = le16 (load, Block::CmdDb, h + 6);
    if (!id) break;
    if ((t & 3) || t > kCmdDbBytes || count > (kCmdDbBytes - t) / 24) return { kCorrupt, 0 };
    if (id != 3) continue;                                                    // ARC
    for (uint32_t n = 0; n < count; ++n)
      if (load (Block::CmdDb, t + 24 * n) == lo && load (Block::CmdDb, t + 24 * n + 4) == hi) return { kOk, load (Block::CmdDb, t + 24 * n + 16) };
  }
  return { kMissing, 0 };
}

// ------------------------------------------------------------------------------------------------------------- AOSS, and the verdict
// elden's composite: bit 12 the magic, bits 8, 9, 10, 11 = +0x0c, +0x24, +0x14, +0x2c read "up" (0xffff)
inline uint32_t aossState (uint32_t magic, uint32_t c, uint32_t w14, uint32_t w24, uint32_t w2c)
{
  return uint32_t (magic == kQmpMagicValue) << 12 | uint32_t (c == 0xffff) << 8 | uint32_t (w24 == 0xffff) << 9 | uint32_t (w14 == 0xffff) << 10 |
         uint32_t (w2c == 0xffff) << 11;
}
// docs/power-plan.md section 5, the three states. `items`: elden's bits (0 443, 1 429, 2 478, 3 479, 4 480, 8 the APPS/ADSP partition, 9 global).
enum : uint32_t { kCold = 0, kRunning = 1, kUnclear = 2 };
inline const char *adspName (uint32_t v) { return v == kCold ? "cold" : v == kRunning ? "running" : "unclear"; }
constexpr uint32_t kEldenItems = 0x30c;
inline uint32_t adspVerdict (uint32_t items, bool clean, const Smp2p &in, uint32_t aoss, uint32_t rsc)
{
  // clean: every item was either found or really absent (no corrupt list, no unread window)
  if (in.status == kOk && in.index >= 0 && (in.value & kStReady) && !(in.value & (kStFatal | kStStopAck))) return kRunning;
  if (clean && in.status == kMissing && items == kEldenItems && aoss == kEldenAoss && rsc == kEldenRsc) return kCold;
  return kUnclear;
}
// y700powerReads' answer in one word
struct Reads { uint32_t verdict, items, refused; bool cmddb; };
constexpr uint64_t packReads (const Reads &r) { return uint64_t (r.verdict & 3) | uint64_t (r.cmddb) << 2 | uint64_t (r.items & 0x3ff) << 8 | uint64_t (r.refused) << 32; }
constexpr Reads unpackReads (uint64_t v) { return { uint32_t (v & 3), uint32_t (v >> 8 & 0x3ff), uint32_t (v >> 32), (v & 4) != 0 }; }

// ------------------------------------------------------------------------------------------------------------- the PMIC's readings
// Type-C +0x06 sink status: bits 3, 2, 1 the source's Rp (default, 1.5 A, 3.0 A). +0x08 source status: 3 Rd, 2 Rd/Ra, 1 Ra, 0 Ra/Ra, 4 debug.
// +0x0a: 5 VBUS at 5 V, 6 VBUS at 0 V. +0x0b: 0 attached, 1 CC2, 4 VBUS error, 5 VBUS there, 6 we source. +0x44: 0 off, 1 sink only, 2 source only.
constexpr uint8_t byteOf (uint64_t v, unsigned n) { return uint8_t (v >> (8 * n)); }
inline const char *modeName (uint8_t m) { return (m & 1) ? "disabled" : (m & 6) == 6 ? "invalid" : (m & 2) ? "sink-only" : (m & 4) ? "source-only" : "dual"; }
inline const char *roleName (uint8_t misc) { return !(misc & 1) ? "none" : (misc & 0x40) ? "source" : "sink"; }
inline const char *ccName (uint8_t misc) { return !(misc & 1) ? "-" : (misc & 2) ? "CC2" : "CC1"; }
inline const char *partnerName (uint8_t snk, uint8_t src, uint8_t misc)
{
  if (!(misc & 1)) return "nothing";
  if (!(misc & 0x40)) return (snk & 2) ? "source Rp 3.0 A" : (snk & 4) ? "source Rp 1.5 A" : (snk & 8) ? "source Rp default" : "source, Rp unknown";
  return (src & 0x10) ? "debug accessory" : (src & 8) ? "device (Rd)" : (src & 4) ? "device behind a powered cable (Rd/Ra)" : (src & 1) ? "audio (Ra/Ra)" : (src & 2) ? "powered cable only (Ra)" : "unknown";
}
// CHGR +0x06 bits 2:0. Only 3 and 7 are told by measurement (piano); the other names are the older generation's order.
inline const char *chargeName (uint8_t s)
{
  switch (s & 7) {
    case 0: return "inhibited?";
    case 1: return "trickle?";
    case 2: return "pre?";
    case 3: return "charging (full-on)";
    case 4: return "taper?";
    case 5: return "terminated?";
    case 6: return "paused?";
    default: return "disabled";
  }
}
// What a watch compares, and the done line decodes: everything that means something, none of the comparator bits that flicker.
struct Key { uint8_t snk, src, misc, mode, usbinRt, dcinRt, path, charge, usbLimit, dcLimit; };
constexpr uint64_t packKey (const Key &k)
{
  return uint64_t (k.snk) | uint64_t (k.src) << 8 | uint64_t (k.misc) << 16 | uint64_t (k.mode) << 24 | uint64_t (k.usbinRt) << 32 | uint64_t (k.dcinRt) << 40 |
         uint64_t (k.path & 1) << 48 | uint64_t (k.charge & 7) << 49 | uint64_t (k.usbLimit & 63) << 52 | uint64_t (k.dcLimit & 63) << 58;
}
constexpr Key unpackKey (uint64_t v)
{
  return { uint8_t (v), uint8_t (v >> 8), uint8_t (v >> 16), uint8_t (v >> 24), uint8_t (v >> 32), uint8_t (v >> 40), uint8_t (v >> 48 & 1), uint8_t (v >> 49 & 7),
           uint8_t (v >> 52 & 63), uint8_t (v >> 58) };
}
// The PMIC half's state
enum : uint32_t { kPmicOff = 0, kPmicOk = 1, kPmicLayout = 2, kPmicFailed = 3 };
inline const char *pmicName (uint32_t s) { return s == kPmicOk ? "ok" : s == kPmicLayout ? "other-layout" : s == kPmicFailed ? "failed" : "off"; }

// The APID of a peripheral: an entry EE 0 owns wins (observer reads need no ownership). found: 0x8000 | apid; owner in 18:16.
template <class L> Y700_INLINE uint32_t spmiFind (L &load, uint32_t count, uint16_t periph)
{
  uint32_t found = 0;
  for (uint32_t i = 0; i < count && i < kSpmiMaxApids; ++i) {
    const uint32_t map = load (Block::SpmiCore, kSpmiMap + 4 * i);
    if (!map || (map >> 8 & 0xfff) != (kSid << 8 | uint32_t (periph) >> 8)) continue;
    const uint32_t owner = load (Block::SpmiCnfg, 4 * i) & 7;
    if (!found || (!owner && (found >> 16 & 7))) found = 0x8000 | i | owner << 16;
  }
  return found;
}

}  // namespace y700power
#endif
