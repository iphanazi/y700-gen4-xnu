// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task P1): the charger PMIC (PMIH0108, SID 7) as the application processor sees it: the Type-C port's role, CC and VBUS, the two inputs
// and the charger's state, through the observer channels of the SPMI arbiter. No PMIC register is written.
// The one device store of the whole driver is here: observer reads are asked for by a command word in the observer channel (command()), opcode 1
// (read) by construction (spmiReadCommand). The channels that can write a PMIC register (chnls, 0xc500000) are not mapped anywhere.
// Ported from onepluspad-2pro-macos@479ada0:drivers/common/include/Sm8750Spmi.h (the lock's protocol, the transaction, its bounds) and
// drivers/soc/power/Sm8750Power/SpmiObserver.h (windows, APID map, owner table); blocks after UniXNU-native@db63836a:package/PianoPower/
// ChargerPmic.h (BSD-2-Clause-Patent). The lock is the kernel's piano_spmi_words (kernel/0070), shared with Y700Wifi: interrupts off, 0 -> tag,
// one transaction, back to 0. Changed: a waiter never takes the word over, it gives up after 40 ms and the read counts as failed.
// compile.py checks: every store of this object is to its own stack, except in command() (exactly one, the command), lockTake() and lockGive()
// (the lock words and this file's counters).
#include "Y700PowerProbeWin.h"
#include "Y700PowerProbeLogic.h"
#include "Y700PowerProbe.h"
#include <kern/thread.h>
#include <machine/machine_routines.h>

using namespace y700power;

struct Y700SpmiWords {                 // the layout of Sm8750SpmiWords, as Y700WifiBoard.cpp spells it
  volatile uint32_t owner, depth;
  volatile uint64_t holder;
  volatile uint32_t takes, contended, nested, taken_over, wait_max_us, hold_max_us, last_waiter, last_holder;
  volatile uint64_t wait_total_us;
};
static_assert (sizeof (Y700SpmiWords) == 56, "the kernel's uint64_t piano_spmi_words[7]");
extern "C" Y700SpmiWords piano_spmi_words;

namespace {
constexpr uint32_t kLockTag = 0x50575250;   // "PWRP"
volatile uint32_t gCommands, gLost, gStuck; // written with the lock held
#define SPMI_PART __attribute__ ((noinline))

// About n us by the 19.2 MHz counter (the guard checked it); no timer, no sleep: it runs with interrupts off.
Y700_INLINE void spinUs (uint32_t n)
{
  uint64_t start, now;
  __asm__ volatile ("mrs %0, cntvct_el0" : "=r" (start));
  do __asm__ volatile ("mrs %0, cntvct_el0" : "=r" (now)); while (now - start < uint64_t (n) * 20);
}
Y700_INLINE uint32_t channelLoad (uintptr_t channel, uint32_t off)
{
  uint32_t v;
  __asm__ volatile ("ldr %w0, [%1]" : "=r" (v) : "r" (channel + off) : "memory");
  return v;
}
// The only device store: the observer channel's command word.
SPMI_PART void command (uintptr_t channel, uint32_t word) { __asm__ volatile ("str %w1, [%0]\n\tdsb sy" :: "r" (channel), "r" (word) : "memory"); }

// 0: not taken. Otherwise interrupts are off and the word is ours: 2 | the interrupt state to restore.
SPMI_PART uint32_t lockTake ()
{
  for (uint32_t i = 0; i < 40000; ++i) {
    const uint32_t was = ml_set_interrupts_enabled (FALSE) ? 1 : 0;
    uint32_t expected = 0;
    if (__atomic_compare_exchange_n (&piano_spmi_words.owner, &expected, kLockTag, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
      piano_spmi_words.holder = uint64_t (uintptr_t (current_thread ()));
      piano_spmi_words.depth = 1;
      piano_spmi_words.takes = piano_spmi_words.takes + 1;
      gCommands = gCommands + 1;
      return 2 | was;
    }
    ml_set_interrupts_enabled (was);
    spinUs (1);
  }
  return 0;
}
// False: somebody took the word over while we held it (Y700Wifi's copy of the protocol may), so the transaction's answer is not trusted.
// `stuck`: the channel never said done, so a command may still be in flight: no further one is sent in this boot.
SPMI_PART bool lockGive (uint32_t token, bool stuck)
{
  if (stuck) gStuck = 1;
  const bool ours = piano_spmi_words.owner == kLockTag;
  if (ours) {
    piano_spmi_words.depth = 0;
    piano_spmi_words.holder = 0;
    uint32_t expected = kLockTag;
    __atomic_compare_exchange_n (&piano_spmi_words.owner, &expected, 0, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
  } else gLost = gLost + 1;
  ml_set_interrupts_enabled (token & 1);
  return ours;
}

enum : uint32_t { kReadOk = 0, kReadError, kReadTimeout, kReadStuck, kReadBusy, kReadRefused };
struct Answer { uint64_t data; uint32_t why, status; };
inline const char *whyName (uint32_t w)
{
  return w == kReadOk ? "ok" : w == kReadError ? "error" : w == kReadTimeout ? "timeout" : w == kReadStuck ? "stuck" : w == kReadBusy ? "lock busy" : "refused";
}

// One observer read of `bytes` registers of a peripheral, tried up to five times 500 us apart (a denial is final).
SPMI_PART Answer observe (uint32_t found, uint16_t periph, uint8_t reg, unsigned bytes)
{
  Answer a = { 0, kReadRefused, 0 };
  const uint32_t apid = found & 0x3ff;
  if (gStuck) { a.why = kReadStuck; return a; }
  if (!(found & 0x8000) || !spmiAllowed (periph, reg, bytes)) return a;
  const uint64_t at = uint64_t (apid) * kObsvStride;
  IODeviceMemory *memory = IODeviceMemory::withRange (kSpmiObsv + (at & ~0xfffULL), 0x1000);
  IOMemoryMap *map = memory ? memory->map (kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
  if (memory) memory->release ();
  if (!map) return a;
  const uintptr_t channel = static_cast<uintptr_t> (map->getVirtualAddress ()) + uintptr_t (at & 0xfff);
  for (unsigned tries = 0; tries < 5; ++tries) {
    if (tries) spinUs (500);
    const uint32_t token = lockTake ();
    if (!token) { a.why = kReadBusy; break; }
    command (channel, spmiReadCommand (reg, bytes));
    uint32_t us = 0;
    do { a.status = channelLoad (channel, kObsvStatus); if (a.status & kSpmiDone) break; spinUs (1); } while (++us < 6000);   // 1 ms, and 5 ms more to drain
    if (!(a.status & kSpmiDone)) a.why = kReadStuck;
    else if (us >= 1000) a.why = kReadTimeout;
    else if (a.status & kSpmiErrors) a.why = kReadError;
    else {
      a.data = channelLoad (channel, kObsvData0);
      if (bytes > 4) a.data |= uint64_t (channelLoad (channel, kObsvData1)) << 32;
      if (bytes < 8) a.data &= (1ULL << (8 * bytes)) - 1;
      a.why = kReadOk;
    }
    if (!lockGive (token, a.why == kReadStuck)) a.why = kReadError;
    if (a.why == kReadOk || a.why == kReadStuck || (a.status & kSpmiDenied)) break;
  }
  map->release ();
  return a;
}

// Where a peripheral is (spmiFind), 0 if not in the map or the arbiter is not a v7 one.
SPMI_PART uint32_t locate (uint16_t periph)
{
  Win core = mapReadOnly (Block::SpmiCore, kSpmiCore, 0, 0x3000);
  Win cnfg = mapReadOnly (Block::SpmiCnfg, kSpmiCnfg, 0, 0x1000);
  auto load = [&] (Block b, uint32_t off) __attribute__ ((always_inline)) -> uint32_t { return b == Block::SpmiCore ? rd (core, off) : rd (cnfg, off); };
  const uint32_t version = load (Block::SpmiCore, 0), count = load (Block::SpmiCore, 4) & 0x7ff;
  uint32_t found = 0;
  if (version >> 28 == 7 && count && count <= kSpmiMaxApids) found = spmiFind (load, count, periph);
  if (core.refused || cnfg.refused) found = 0;
  drop (core); drop (cnfg);
  if (periph == kRevid) IOLog ("Y700PowerProbe: spmi: arbiter version %08x, %u APIDs\n", version, count);
  return found;
}

// A block's place and identity: 1 the TYPE/SUBTYPE piano's PMIH010x has there, 2 another one, 0 not read. In bits 31:24; the rest is spmiFind's.
SPMI_PART uint32_t identify (uint16_t periph, const char *name, uint32_t expected)
{
  const uint32_t found = locate (periph);
  const Answer a = observe (found, periph, kRegType, 2);
  const uint32_t type = uint32_t (a.data & 0xff) << 8 | uint32_t (a.data >> 8 & 0xff);     // TYPE, SUBTYPE
  const uint32_t is = a.why ? 0 : periph == kRevid ? ((type == 0x5147 || type == 0x5156) ? 1 : 2) : type == expected ? 1 : 2;
  IOLog ("Y700PowerProbe: pmic-block: %s %#x apid %d owner EE %u type/subtype %04x (%s, status %x)\n", name, periph, found ? int (found & 0x3ff) : -1, found >> 16 & 7,
         type, is == 1 ? "as expected" : is == 2 ? "NOT the expected block" : whyName (a.why), a.status);
  return found | is << 24;
}

struct Places { uint32_t typec, usbin, dcin, dcdc, chgr; };

// One look at the port and the charger; prints it when `force` or when the key differs from `before`. The second word: 1 = every read worked.
struct Look { uint64_t key; uint64_t ok; };
SPMI_PART Look look (uint32_t typec, uint32_t usbin, uint32_t dcin, uint32_t dcdc, uint32_t chgr, uint32_t seconds, uint64_t before, bool force)
{
  const Answer t = observe (typec, kTypec, kRegStatus, 8), m = observe (typec, kTypec, kRegMode, 1), tr = observe (typec, kTypec, kRegRt, 1);
  const Answer ur = observe (usbin, kUsbin, kRegRt, 1), ul = observe (usbin, kUsbin, kRegLimit, 1), dr = observe (dcin, kDcin, kRegRt, 1), dl = observe (dcin, kDcin, kRegLimit, 1);
  const Answer d = observe (dcdc, kDcdc, kRegStatus, 8), c = observe (chgr, kChgr, kRegStatus, 8);
  const Key k = { byteOf (t.data, 0), byteOf (t.data, 2), byteOf (t.data, 5), uint8_t (m.data), uint8_t (ur.data), uint8_t (dr.data), uint8_t (byteOf (d.data, 5) >> 4 & 1),
                  uint8_t (c.data & 7), uint8_t (ul.data), uint8_t (dl.data) };
  const uint64_t key = packKey (k);
  const bool port = !(t.why | m.why), inputs = !(ur.why | ul.why | dr.why | dl.why | d.why), all = port && inputs && !(c.why | tr.why);
  if (force || key != before) {
    IOLog ("Y700PowerProbe: [%u s] typec: role %s, port mode %s (%02x), partner %s\n", seconds, port ? roleName (k.misc) : "unread", port ? modeName (k.mode) : "unread", k.mode,
           port ? partnerName (k.snk, k.src, k.misc) : "unread");
    IOLog ("Y700PowerProbe: [%u s] cc: attached %s, line %s; raw +06..+0d %016llx (low byte = +06), rt %02x (%s)\n", seconds, !port ? "unread" : (k.misc & 1) ? "yes" : "no",
           port ? ccName (k.misc) : "unread", t.data, uint8_t (tr.data), whyName (t.why));
    IOLog ("Y700PowerProbe: [%u s] vbus: detected %s, at 5 V %s, at 0 V %s, error %s\n", seconds, !port ? "unread" : (k.misc & 0x20) ? "yes" : "no",
           !port ? "unread" : (byteOf (t.data, 4) & 0x20) ? "yes" : "no", !port ? "unread" : (byteOf (t.data, 4) & 0x40) ? "yes" : "no", !port ? "unread" : (k.misc & 0x10) ? "yes" : "no");
    IOLog ("Y700PowerProbe: [%u s] inputs: USB rt %02x (plugged %s?) limit %u mA, DC/WLS rt %02x limit %u mA, path bit %u, DCDC +06..+0d %016llx (%s)\n", seconds, k.usbinRt,
           (k.usbinRt & 0x10) ? "yes" : "no", unsigned (uint8_t (ul.data)) * 50, k.dcinRt, unsigned (uint8_t (dl.data)) * 50, k.path, d.data, inputs ? "all read" : "SOME UNREAD");
    IOLog ("Y700PowerProbe: [%u s] charger: state %u %s, +06..+0d %016llx (%s)\n", seconds, k.charge, c.why ? "unread" : chargeName (k.charge), c.data, whyName (c.why));
  }
  return { key, uint64_t (all) };
}
}

PmicResult y700powerPmic (uint32_t watch)
{
  IOLog ("Y700PowerProbe: reading the PMIC at SID 7 through the SPMI observer %#llx (one command word per read, under piano_spmi_words; no PMIC write)\n", kSpmiObsv);
  const uint32_t rev = identify (kRevid, "REVID", 0), typec = identify (kTypec, "Type-C", 0x02c3), usbin = identify (kUsbin, "USBIN", 0x02c1);
  const uint32_t dcin = identify (kDcin, "DCIN", 0x02c2), dcdc = identify (kDcdc, "DCDC", 0x02bf), chgr = identify (kChgr, "CHGR", 0x02be);
  const bool as = rev >> 24 == 1 && typec >> 24 == 1 && usbin >> 24 == 1 && dcin >> 24 == 1 && dcdc >> 24 == 1 && chgr >> 24 == 1;
  if (!(typec >> 24)) return { 0, kPmicFailed, gCommands };
  Look l = look (typec, usbin, dcin, dcdc, chgr, 0, 0, true);
  bool ok = l.ok != 0;
  uint32_t changes = 0, failed = ok ? 0 : 1;
  if (watch) IOLog ("Y700PowerProbe: watching for %u s, every 5 s; lines only on a change\n", watch);
  for (uint32_t s = 5; s <= watch; s += 5) {
    IOSleep (5000);
    const Look n = look (typec, usbin, dcin, dcdc, chgr, s, l.key, false);
    ok = n.ok != 0;                    // what the done line says is the last look's: an unread one at the end is not "ok"
    if (!ok) { if (++failed > 3) break; continue; }
    if (n.key != l.key) ++changes;
    l.key = n.key;
  }
  if (watch) IOLog ("Y700PowerProbe: watch over: %u changes, %u looks with an unread register, lock lost %u times\n", changes, failed, gLost);
  return { l.key, !ok ? kPmicFailed : as ? kPmicOk : kPmicLayout, gCommands };
}
