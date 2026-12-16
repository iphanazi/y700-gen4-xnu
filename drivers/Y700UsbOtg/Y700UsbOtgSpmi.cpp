// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task U5): the PMIC registers of the OTG session through the SPMI arbiter (v7, EE 0 = this processor: qcom,ee of spmi@c400000): reads
// through the observer channels, one-byte writes through the owner channels of two peripherals, Type-C and (level 3) DCDC, and only where the
// arbiter's table says EE 0 owns the channel. Every write goes through otgWriteRefused() with the register's value read just before, and is read back.
// Ported from onepluspad-2pro-macos@479ada0:drivers/common/include/Sm8750Spmi.h (the lock's protocol, the read and write transactions; BSD-2-Clause-
// Patent) as Y700PowerProbeSpmi.cpp (P1) has it. The lock is the kernel's piano_spmi_words (kernel/0070); no take-over, a waiter gives up.
// compile.py checks: the only device stores are command() and store(), each exactly its instructions; store() is called once, after the policy.
#include "../Y700PowerProbe/Y700PowerProbeWin.h"
#include "../Y700PowerProbe/Y700PowerProbeLogic.h"
#include "Y700UsbOtg.h"
#include <kern/thread.h>
#include <machine/machine_routines.h>

using namespace y700otg;

struct Y700SpmiWords {                 // the layout of Sm8750SpmiWords, as Y700WifiBoard.cpp spells it
  volatile uint32_t owner, depth;
  volatile uint64_t holder;
  volatile uint32_t takes, contended, nested, taken_over, wait_max_us, hold_max_us, last_waiter, last_holder;
  volatile uint64_t wait_total_us;
};
static_assert (sizeof (Y700SpmiWords) == 56, "the kernel's uint64_t piano_spmi_words[7]");
extern "C" Y700SpmiWords piano_spmi_words;

namespace {
constexpr uint32_t kLockTag = 0x554f5447;   // "UOTG"
constexpr uint64_t kOwnerChannels = 0x0c500000ULL;      // chnls; 0x1000 an APID
constexpr unsigned kPeriphs = 6;
struct Place { uint16_t periph; uint32_t found; uintptr_t observer, channel; IOMemoryMap *observerMap, *channelMap; };
Place gPlaces[kPeriphs] = { { kDcdc, 0, 0, 0, nullptr, nullptr }, { kUsbin, 0, 0, 0, nullptr, nullptr }, { kDcin, 0, 0, 0, nullptr, nullptr },
                            { kTypec, 0, 0, 0, nullptr, nullptr }, { kMisc, 0, 0, 0, nullptr, nullptr }, { kPdphy, 0, 0, 0, nullptr, nullptr } };
uint32_t gLevel;
OtgCounts gCounts;
uintptr_t gUnfinished;                      // the channel of a command that never said done
#define PART __attribute__ ((noinline))

inline void spinUs (uint32_t n)
{
  uint64_t start, now;
  __asm__ volatile ("mrs %0, cntvct_el0" : "=r" (start));
  do __asm__ volatile ("mrs %0, cntvct_el0" : "=r" (now)); while (now - start < uint64_t (n) * 20);
}
inline uint32_t load (uintptr_t channel, uint32_t off)
{
  uint32_t v;
  __asm__ volatile ("ldr %w0, [%1]" : "=r" (v) : "r" (channel + off) : "memory");
  return v;
}
// The two device stores: an observer channel's read command; an owner channel's data byte and then its write command.
PART void command (uintptr_t observer, uint32_t word) { __asm__ volatile ("str %w1, [%0]\n\tdsb sy" :: "r" (observer), "r" (word) : "memory"); }
PART void store (uintptr_t channel, uint32_t word, uint32_t value) { __asm__ volatile ("str %w2, [%0, #16]\n\tdsb sy\n\tstr %w1, [%0]\n\tdsb sy" :: "r" (channel), "r" (word), "r" (value) : "memory"); }

PART uint32_t lockTake ()                   // 0: not taken. Otherwise interrupts are off and the word is ours: 2 | the state to restore
{
  for (uint32_t i = 0; i < 40000; ++i) {
    const uint32_t was = ml_set_interrupts_enabled (FALSE) ? 1 : 0;
    uint32_t expected = 0;
    if (__atomic_compare_exchange_n (&piano_spmi_words.owner, &expected, kLockTag, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
      piano_spmi_words.holder = uint64_t (uintptr_t (current_thread ()));
      piano_spmi_words.depth = 1;
      piano_spmi_words.takes = piano_spmi_words.takes + 1;
      return 2 | was;
    }
    ml_set_interrupts_enabled (was);
    spinUs (1);
  }
  return 0;
}
PART bool lockGive (uint32_t token)
{
  const bool ours = piano_spmi_words.owner == kLockTag;
  if (ours) {
    piano_spmi_words.depth = 0;
    piano_spmi_words.holder = 0;
    uint32_t expected = kLockTag;
    __atomic_compare_exchange_n (&piano_spmi_words.owner, &expected, 0, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
  }
  ml_set_interrupts_enabled (token & 1);
  return ours;
}

Place *place (uint16_t periph) { for (Place &p : gPlaces) if (p.periph == periph) return &p; return nullptr; }

// With the lock held: is the bus quiet? After a command that never ended, only once its channel says done.
bool quiet ()
{
  for (uint32_t us = 0; gUnfinished && us < 5000; ++us) { if (load (gUnfinished, y700power::kObsvStatus) & 1) gUnfinished = 0; else spinUs (1); }
  return !gUnfinished;
}
// With the lock held: the end of the command just sent. 0 ok; else the status word's error bits, or 0x100 a timeout.
uint32_t finish (uintptr_t channel)
{
  for (uint32_t us = 0; us < 6000; ++us) {  // 1 ms, and 5 ms more to drain
    const uint32_t s = load (channel, y700power::kObsvStatus);
    if (s & 1) return us >= 1000 ? 0x100 : s & y700power::kSpmiErrors;
    spinUs (1);
  }
  gUnfinished = channel;
  return 0x100;
}

PART IOMemoryMap *mapPage (uint64_t pa)
{
  IODeviceMemory *memory = IODeviceMemory::withRange (pa & ~0xfffULL, 0x1000);
  IOMemoryMap *map = memory ? memory->map (kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
  if (memory) memory->release ();
  return map;
}
}

OtgCounts otgSpmiCounts () { return gCounts; }

bool otgSpmiOpen (uint32_t level)
{
  using y700power::Block;
  y700power::Win core = y700power::mapReadOnly (Block::SpmiCore, y700power::kSpmiCore, 0, 0x3000), cnfg = y700power::mapReadOnly (Block::SpmiCnfg, y700power::kSpmiCnfg, 0, 0x1000);
  auto word = [&] (Block b, uint32_t off) __attribute__ ((always_inline)) -> uint32_t { return b == Block::SpmiCore ? y700power::rd (core, off) : y700power::rd (cnfg, off); };
  const uint32_t version = word (Block::SpmiCore, 0), count = word (Block::SpmiCore, 4) & 0x7ff;
  bool ok = version >> 28 == 7 && count && count <= y700power::kSpmiMaxApids;
  for (Place &p : gPlaces) if (ok) p.found = y700power::spmiFind (word, count, p.periph);
  if (core.refused || cnfg.refused) ok = false;
  y700power::drop (core); y700power::drop (cnfg);
  if (!ok) { IOLog ("Y700UsbOtg: spmi: no v7 arbiter (version %08x, %u APIDs)\n", version, count); return false; }
  gLevel = level;
  for (Place &p : gPlaces) {
    const uint32_t apid = p.found & 0x3ff, owner = p.found >> 16 & 7;
    const bool writes = (p.periph == kTypec && level >= kLevelRole) || (p.periph == kDcdc && level >= kLevelPower);
    IOLog ("Y700UsbOtg: spmi: %04x apid %d owner EE %u%s\n", p.periph, p.found ? int (apid) : -1, owner, writes ? ", written" : "");
    if (!p.found) { if (p.periph == kPdphy) continue; return false; }
    const uint64_t at = y700power::kSpmiObsv + uint64_t (apid) * y700power::kObsvStride;
    if (!(p.observerMap = mapPage (at))) return false;
    p.observer = uintptr_t (p.observerMap->getVirtualAddress ()) + uintptr_t (at & 0xfff);
    if (!writes) continue;
    if (owner) { IOLog ("Y700UsbOtg: spmi: %04x is not this processor's: nothing is written\n", p.periph); return false; }
    if (!(p.channelMap = mapPage (kOwnerChannels + uint64_t (apid) * 0x1000))) return false;
    p.channel = uintptr_t (p.channelMap->getVirtualAddress ());
  }
  return true;
}

bool otgSpmiRead (uint16_t periph, uint8_t reg, unsigned bytes, uint64_t *value)
{
  Place *p = place (periph);
  if (!p || !p->observer || !otgReadable (periph, reg, bytes)) return false;
  for (unsigned tries = 0; tries < 3; ++tries) {
    if (tries) spinUs (500);
    const uint32_t token = lockTake ();
    if (!token) return false;
    uint32_t why = 0x100, lo = 0, hi = 0;
    if (quiet ()) {
      command (p->observer, otgReadCommand (reg, bytes));
      why = finish (p->observer);
      if (!why) { lo = load (p->observer, y700power::kObsvData0); if (bytes > 4) hi = load (p->observer, y700power::kObsvData1); }
    }
    const bool ours = lockGive (token);
    if (!why && ours) {
      const uint64_t v = uint64_t (hi) << 32 | lo;
      *value = bytes < 8 ? v & ((1ULL << (8 * bytes)) - 1) : v;
      return true;
    }
    if (why & y700power::kSpmiDenied) break;
  }
  return false;
}

// True: the register was read back with the value. The store is made once a call; the caller asks again when it matters.
bool otgSpmiWrite (const Saved &saved, uint16_t periph, uint8_t reg, uint8_t value)
{
  Place *p = place (periph);
  uint64_t now = 0;
  const bool known = otgSpmiRead (periph, reg, 1, &now);
  const bool off = periph == kDcdc && reg == kOtgCmd && value == 0;          // the booster's "off" goes out even when nothing can be read
  if (!p || !p->channel || (!known && !off) || otgWriteRefused (gLevel, saved, periph, reg, uint8_t (now), value)) {
    if (known) { ++gCounts.refused; IOLog ("Y700UsbOtg: write %04x %02x -> %02x REFUSED\n", periph + reg, unsigned (now), value); }
    else ++gCounts.failed;
    return false;
  }
  if (known && now == value) return true;
  const uint32_t token = lockTake ();
  if (!token) { ++gCounts.failed; return false; }
  uint32_t why = 0x100;
  if (quiet ()) { store (p->channel, otgWriteCommand (reg), value); why = finish (p->channel); }
  const bool ours = lockGive (token);
  uint64_t back = 0;
  const bool read = otgSpmiRead (periph, reg, 1, &back), good = read && back == value;
  ++gCounts.writes;
  if (!good) ++gCounts.failed;
  IOLog ("Y700UsbOtg: write %04x %02x -> %02x: status %x%s, read back %02x%s\n", periph + reg, unsigned (now), value, why, ours ? "" : " (lock lost)", unsigned (back), good ? "" : " NOT TAKEN");
  return good;
}
