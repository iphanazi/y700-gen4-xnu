// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task W1, docs/w1-ufs-data.md): the persistent Data store's provider (Y700UfsStore.h), only in the Y700UfsStore builds.
//
// What it does, in the order of a boot:
//   1. y700storeAttach (the transport is up): the Data partition check of docs 1.3 step 1 (Y700UfsDataPlace.h checkDataPartition over READ
//      CAPACITY, both GPT headers and both entry blocks, and checkDataArg over y700-ufs-data=). One verdict line. In the probe (data-persist=1)
//      the window's state is reported: header, 192 bitmap blocks and the first 1 MiB, read only. With y700-ufs-wtest=256 (write build only, and
//      only without data-persist) the T1 test runs: LBA 22,751,232..22,751,487 written, read back, written back to zeros (docs 5.3 T1).
//   2. y700storePublished (the root's windows are published): only then is the store ready for NativeRamBlock (native_ufs_store_ready).
//   3. native_ufs_store_open (NativeRamBlock, after IOBSD): docs 1.5's window-state rules; in the write build with data-persist=2 the gate's
//      window is sealed at exactly 22,751,232..29,042,880. An ordinary boot opens only a valid store; y700-ufs-store-init=1 makes one in an
//      all-zero window; y700-ufs-store-erase=1 wipes header then bitmap first. NativeRamBlock's own data-store-replace and sheng-data-reset
//      are refused.
//   4. Reads, writes (FUA or not) and flushes inside the window, at most 32 blocks per command, each under the transport's lock; any failed
//      write or flush closes the window for good. The header and bitmap (window blocks 0..192) have a shadow: what this provider read at the
//      open and wrote since. A read of them must return the shadow (else the read fails and the window closes); a bitmap write may only set
//      bits; the header may be written only by the store's set-up after init or erase. So no second read can make NativeRamBlock initialise
//      or clear a store that the open found valid.
//   5. The quiesce (docs 1.6), from piano-reset-after - 60 s, from Y700Usb's CDC reset (the platform function y700-ufs-quiesce) or (W3) from
//      every orderly power-off and restart of macOS (the Apple menu, reboot, halt, shutdown: IOKit's halt/restart action, below): shut down
//      (no seal from then on), freeze, NativeRamBlock's own flush (doSynchronize), one more SYNCHRONIZE CACHE, close.
// Ported from onepluspad-2pro-macos@403128f:drivers/soc/ufs/NativeUfs.cpp:1060-1262 (storeMode, native_ufs_store_open/ready/read/write/
// write_cached/sync and the async calls' "refused before submission" answer, -1), :1438-1451 (native_ufs_store_gpt_check). The window-state
// classification uses reference A's own persist::parseHeader and extensionCrc (drivers/common/ramblock/PersistOverlay.h, included from the
// read-only reference, its SHA-256 checked by compile.py). The rest (partition check, init/erase, shadow, the T1 test, the quiesce) is ours.
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/storage/IOBlockStorageDevice.h>
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <libkern/c++/OSSymbol.h>
#include <kern/thread_call.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <kern/debug.h>
#include <pexpert/pexpert.h>
#include <sys/mount.h>
#include <sys/vnode.h>
#include <sys/fcntl.h>
#include "PersistOverlay.h"
#include "Y700UfsStore.h"
#include "Y700UfsStoreOps.h"

using namespace y700ufs;

namespace {
constexpr uint32_t kBlock = 4096;
constexpr uint64_t kMetaBlocks = 1 + kStoreBitmapBlocks;  // window blocks 0..192: the header and the bitmap
// Everything below changes only with gT.lock held, except gReady (atomic) and what y700storeAttach sets before anybody can call in.
Y700StoreTransport gT;                       // set once by y700storeAttach
bool gLive;                                  // the transport may be used (cleared for good by y700storeGone)
DataWindow gWindow;                          // the gate's window (Y700UfsGate.h)
bool gPartitionOk;                           // docs 1.3 step 1 passed
bool gOpened;                                // native_ufs_store_open succeeded (read-only or read-write)
uint8_t *gShadow;                            // kMetaBlocks blocks: the header and the bitmap as on the medium (valid once gOpened)
volatile SInt32 gReady;                      // native_ufs_store_ready: 0 pending, 1 ready, -1 no transport
uint32_t gBootHeaderCrc[2], gBootEntriesCrc; // what step 1 saw, for native_ufs_store_gpt_check
uint64_t gStat[7];                           // reads, writes, syncs, failures, frozen refusals, quiesces, shadow refusals
void bump (unsigned i) { __atomic_fetch_add (&gStat[i], 1, __ATOMIC_RELAXED); }
#if Y700_UFS_DATA_WRITES
bool gShutdown;                              // the quiesce began: no seal from now on (set atomically, also before there is a transport)
bool gKilled;                                // the quiesce had no thread: nothing more is sent at all (set atomically, without the lock)
bool gHeaderWritable;                        // the store's set-up may write the header once (init on a blank window, or after erase)
uint64_t stat (unsigned i) { return __atomic_load_n (&gStat[i], __ATOMIC_RELAXED); }
// W3, the quiesce (below): page writes counted, and late writes held after a timed quiesce
uint64_t gPageWrites;                        // WRITE(10)s into the page area (window block 193 on), under the lock
bool gHold;                                  // late writes wait instead of failing (set under the lock, with the close)
uint64_t gHoldUntil;                         // mach_absolute_time after which a holder gives up
volatile SInt32 gHoldSaid, gHoldGaveUp, gHoldReleased;
constexpr uint32_t kHoldMs = 75000;          // the timed reset comes 60 s after the quiesce began
bool holdLate ();
#endif

uint32_t argU32 (const char *name, uint32_t fallback) { uint32_t v = 0; return PE_parse_boot_argn (name, &v, sizeof (v)) ? v : fallback; }
bool argGiven (const char *name) { char s[40]; return PE_parse_boot_arg_str (name, s, sizeof (s)); }

// data-persist (0..2, else 0), as reference A NativeUfs.cpp:1072-1084; the read-only flavour clamps 2 to 0 as A's read-only build does.
unsigned storeMode ()
{
  uint32_t v = argU32 ("data-persist", 0);
  if (v > 2) v = 0;
#if !Y700_UFS_DATA_WRITES
  if (v == 2) v = 0;
#endif
  return v;
}
uint32_t wtestBlocks () { return argU32 ("y700-ufs-wtest", 0); }

bool allZero (const uint8_t *p, uint64_t n) { uint8_t d = 0; for (uint64_t i = 0; i < n; ++i) d |= p[i]; return !d; }

// Reads blocks [lba, lba + count) of the transport, with the lock held by the caller.
bool readHeld (uint64_t lba, uint32_t count, void *dst) { return gLive && gT.read && gT.read (gT.context, lba, count, dst) == kIOReturnSuccess; }
bool readLocked (uint64_t lba, uint32_t count, void *dst)
{
  if (!gT.lock) return false;
  IOLockLock (gT.lock);
  const bool ok = readHeld (lba, count, dst);
  IOLockUnlock (gT.lock);
  return ok;
}

// The store's window as reference A's PersistOverlay sees it: the header (block 0) and the bitmap (blocks 1..192). docs 1.5.
enum class Window { Blank, Valid, Other };
const char *windowName (Window w) { return w == Window::Blank ? "blank (all zero)" : w == Window::Valid ? "valid store" : "not blank"; }
Window classify (const uint8_t *header, const uint8_t *bitmap, char *detail, size_t size)
{
  const bool headerZero = allZero (header, kBlock), bitmapZero = allZero (bitmap, kStoreBitmapBlocks * kBlock);
  if (headerZero && bitmapZero) { snprintf (detail, size, "header and all %llu bitmap blocks zero", kStoreBitmapBlocks); return Window::Blank; }
  if (headerZero) { snprintf (detail, size, "zero header with a nonzero bitmap (an interrupted erase?)"); return Window::Other; }
  persist::HeaderInfo info;
  const int parsed = persist::parseHeader (header, &info);
  if (parsed == 1) { snprintf (detail, size, "no SHNGDATA magic, nonzero contents"); return Window::Other; }
  if (parsed == 2) { snprintf (detail, size, "SHNGDATA header damaged (CRC, version or size)"); return Window::Other; }
  // Stricter than parseHeader (PersistOverlay.h:114-119 drops a damaged extension silently): bytes 64..127 zero, or an intact SHNGEXT1.
  const bool extZero = allZero (header + 64, 64);
  const bool extOk = !memcmp (header + 64, "SHNGEXT1", 8) && persist::get32 (header + 124) == persist::extensionCrc (header);
  if (!extZero && !extOk) { snprintf (detail, size, "SHNGDATA header with a damaged extension"); return Window::Other; }
  if ((info.flags & persist::kBound) && info.boundLba != kDataFirst) { snprintf (detail, size, "store bound to LBA %llu, not %llu", info.boundLba, kDataFirst); return Window::Other; }
  snprintf (detail, size, "SHNGDATA v1, %llu pages, seed %08x, generation %llu, flags %u%s", info.pages, persist::seedTag (info.seed), info.generation,
            info.flags, (info.flags & persist::kSelfContained) ? " (self-contained)" : "");
  return Window::Valid;
}

// Reads the header and the bitmap (193 blocks, 772 KiB) into buf and classifies them.
bool readWindowState (uint8_t *buf, Window *state, char *detail, size_t size)
{
  bool ok = true;
  for (uint64_t at = 0; ok && at < kMetaBlocks; at += kMaxWriteBlocks) {
    const uint32_t n = uint32_t (kMetaBlocks - at < kMaxWriteBlocks ? kMetaBlocks - at : kMaxWriteBlocks);
    ok = readLocked (kDataFirst + at, n, buf + at * kBlock);
  }
  if (ok) *state = classify (buf, buf + kBlock, detail, size);
  return ok;
}

// docs 1.3 step 1. On success also records the CRCs for native_ufs_store_gpt_check.
const char *partitionCheck (bool record)
{
  uint8_t *b = static_cast<uint8_t *> (IOMallocData (4 * kBlock));
  if (!b) return "no memory";
  const char *why = nullptr;
  if (!readLocked (1, 1, b) || !readLocked (kGptPrimaryEntries, 1, b + kBlock) || !readLocked (kGptBackupHeader, 1, b + 2 * kBlock) ||
      !readLocked (kGptBackupEntries, 1, b + 3 * kBlock)) why = "a GPT block could not be read";
  if (!why) why = checkDataPartition (gT.lastLba, b, b + kBlock, b + 2 * kBlock, b + 3 * kBlock);
  if (!why) {
    const uint32_t h0 = placeLe32 (b + 16), h1 = placeLe32 (b + 2 * kBlock + 16), e = placeLe32 (b + 88);
    if (record) { gBootHeaderCrc[0] = h0; gBootHeaderCrc[1] = h1; gBootEntriesCrc = e; }
    else if (h0 != gBootHeaderCrc[0] || h1 != gBootHeaderCrc[1] || e != gBootEntriesCrc) why = "the GPT changed since the boot check";
    if (record) IOLog ("Y700UfsStore: GPT: primary header CRC %08x, backup header at %llu CRC %08x, backup entries at %llu, entries CRC %08x\n", h0,
                       kGptBackupHeader, h1, kGptBackupEntries, e);
  }
  IOFreeData (b, 4 * kBlock);
  return why;
}

// The shadow rule for a read (lock held): the blocks of [lba, lba + count) that are header or bitmap must read as the shadow.
bool shadowMatches (uint64_t lba, uint32_t count, const uint8_t *data)
{
  if (!gShadow) return true;
  for (uint32_t k = 0; k < count; ++k) {
    const uint64_t rel = lba + k - kDataFirst;
    if (lba + k >= kDataFirst && rel < kMetaBlocks && memcmp (data + uint64_t (k) * kBlock, gShadow + rel * kBlock, kBlock)) return false;
  }
  return true;
}

#if Y700_UFS_DATA_WRITES
// The shadow rule for a write (lock held): the header only while gHeaderWritable; a bitmap block may only gain bits.
const char *metaWriteRefusal (uint64_t lba, uint32_t count, const uint8_t *src)
{
  for (uint32_t k = 0; k < count; ++k) {
    const uint64_t rel = lba + k - kDataFirst;
    if (rel >= kMetaBlocks) continue;
    if (rel == 0) { if (!gHeaderWritable) return "a header write outside the store's set-up"; continue; }
    const uint8_t *now = gShadow + rel * kBlock, *next = src + uint64_t (k) * kBlock;
    for (unsigned i = 0; i < kBlock; ++i) if (now[i] & ~next[i]) return "a bitmap write that clears a bit";
  }
  return nullptr;
}
// One command of at most 32 blocks, with the lock held; a failed command closes the window for good (docs 1.5). raw: the provider's own erase
// (no shadow rule; the shadow follows what is written).
bool writeHeld (uint64_t lba, uint32_t count, const void *src, bool fua, bool raw = false)
{
  if (!gLive || !windowOpen (gWindow) || !gT.write || !gShadow || __atomic_load_n (&gKilled, __ATOMIC_ACQUIRE)) return false;
  if (const char *why = windowAdmits (&gWindow, lba, count)) { IOLog ("Y700UfsStore: write refused before the gate: %s (lba %llu x%u)\n", why, lba, count); return false; }
  const uint8_t *s = static_cast<const uint8_t *> (src);
  if (!raw) {
    if (const char *why = metaWriteRefusal (lba, count, s)) {
      windowClose (gWindow);
      bump (6);
      IOLog ("Y700UfsStore: refused: %s (lba %llu x%u); the window is closed for this boot\n", why, lba, count);
      return false;
    }
  }
  const IOReturn r = gT.write (gT.context, lba, count, src, fua);
  if (r != kIOReturnSuccess) {
    windowClose (gWindow);
    if (__atomic_fetch_add (&gStat[3], 1, __ATOMIC_RELAXED) < 4)
      IOLog ("Y700UfsStore: WRITE(10) lba %llu x%u%s failed (%#x): the window is closed for this boot\n", lba, count, fua ? " FUA" : "", r);
    return false;
  }
  if (lba + count - 1 >= kDataFirst + kMetaBlocks) ++gPageWrites;   // W3: the quiesce repeats its flush while these come in
  for (uint32_t k = 0; k < count; ++k) {                   // the shadow follows the medium
    const uint64_t rel = lba + k - kDataFirst;
    if (rel < kMetaBlocks) { memcpy (gShadow + rel * kBlock, s + uint64_t (k) * kBlock, kBlock); if (rel == 0 && !raw) gHeaderWritable = false; }
  }
  bump (1);
  return true;
}
bool syncHeld ()
{
  if (!gLive || !windowOpen (gWindow) || !gT.sync || __atomic_load_n (&gKilled, __ATOMIC_ACQUIRE)) return false;
  const IOReturn r = gT.sync (gT.context);
  if (r != kIOReturnSuccess) {
    windowClose (gWindow);
    if (__atomic_fetch_add (&gStat[3], 1, __ATOMIC_RELAXED) < 4) IOLog ("Y700UfsStore: SYNCHRONIZE CACHE failed (%#x): the window is closed for this boot\n", r);
    return false;
  }
  bump (2);
  return true;
}
// Absolute blocks [lba, lba + count) of `src`, in commands of at most 32 blocks; the window state is checked again before every command, under
// the lock. A page write refused by the freeze sends nothing and closes nothing.
bool writeRun (uint64_t lba, uint64_t count, const uint8_t *src, bool fua, bool raw = false)
{
  for (uint64_t done = 0; done < count;) {
    const uint32_t n = uint32_t (count - done < kMaxWriteBlocks ? count - done : kMaxWriteBlocks);
    IOLockLock (gT.lock);
    if (gHold) { IOLockUnlock (gT.lock); return holdLate (); }   // W3: after a timed quiesce
    if (gWindow.frozen && !gWindow.closed && windowAdmits (&gWindow, lba + done, n)) {
      IOLockUnlock (gT.lock);
      bump (4);
      return false;
    }
    const bool ok = writeHeld (lba + done, n, src + done * kBlock, fua, raw);
    IOLockUnlock (gT.lock);
    if (!ok) return false;
    done += n;
  }
  return true;
}
bool syncLocked ()
{
  IOLockLock (gT.lock);
  if (gHold) { IOLockUnlock (gT.lock); return holdLate (); } // W3: after a timed quiesce
  const bool ok = syncHeld ();
  IOLockUnlock (gT.lock);
  return ok;
}

// y700-ufs-store-erase=1 (docs 1.5): the header first (an interrupted erase never leaves a valid header over a half-cleared bitmap), then the
// bitmap, each with FUA, a flush after each. On failure the window is closed.
bool eraseWindow ()
{
  uint8_t *zero = static_cast<uint8_t *> (IOMallocData (kMaxWriteBlocks * kBlock));
  bool ok = zero != nullptr;
  if (ok) bzero (zero, kMaxWriteBlocks * kBlock);
  ok = ok && writeRun (kDataFirst, 1, zero, true, true) && syncLocked ();
  for (uint64_t at = 1; ok && at < kMetaBlocks; at += kMaxWriteBlocks)
    ok = writeRun (kDataFirst + at, kMetaBlocks - at < kMaxWriteBlocks ? kMetaBlocks - at : kMaxWriteBlocks, zero, true, true);
  ok = ok && syncLocked ();
  if (zero) IOFreeData (zero, kMaxWriteBlocks * kBlock);
  if (!ok) { IOLockLock (gT.lock); windowClose (gWindow); IOLockUnlock (gT.lock); }
  return ok;
}

// T1 (docs 5.3): exactly LBA 22,751,232..22,751,487. The region must read all zero, or hold exactly what a cut T1 run can leave (pass 1 at any
// of its blocks, pass 2 at its first), before anything is written. Pattern block: "Y700WTST", the LBA, the pass, then bytes derived from both.
void fillPattern (uint8_t *b, uint64_t lba, uint32_t pass)
{
  memcpy (b, "Y700WTST", 8);
  for (unsigned i = 0; i < 8; ++i) b[8 + i] = uint8_t (lba >> (8 * i));
  for (unsigned i = 0; i < 4; ++i) b[16 + i] = uint8_t (pass >> (8 * i));
  for (unsigned i = 20; i < kBlock; ++i) b[i] = uint8_t ((lba * 131 + i * 7 + pass * 29) ^ (i >> 8));
}
bool isCutT1Block (const uint8_t *b, uint64_t lba)
{
  uint8_t *want = static_cast<uint8_t *> (IOMallocData (kBlock));
  if (!want) return false;
  fillPattern (want, lba, 1);
  bool same = !memcmp (b, want, kBlock);
  if (!same && lba == kDataFirst) { fillPattern (want, lba, 2); same = !memcmp (b, want, kBlock); }
  IOFreeData (want, kBlock);
  return same;
}
void writeTest ()
{
  const uint64_t n = kWtestBlocks, first = kDataFirst;
  IOLog ("Y700UfsStore: T1 write test: LBA %llu..%llu (%llu blocks), WRITE(10) and SYNCHRONIZE CACHE(10) only\n", first, first + n - 1, n);
  uint8_t *buf = static_cast<uint8_t *> (IOMallocData (n * kBlock)), *want = static_cast<uint8_t *> (IOMallocData (n * kBlock));
  gShadow = static_cast<uint8_t *> (IOMallocData (kMetaBlocks * kBlock));   // the T1 region covers the header and bitmap blocks: track them
  if (!buf || !want || !gShadow) { IOLog ("Y700UfsStore: T1 write test: no memory; nothing written\n"); return; }
  const char *verdict = "PASS";
  bool preflight = false;
  uint64_t zero = 0, cut = 0;                               // 1. before: all zero or a cut T1 run, else nothing is written
  if (!readLocked (first, uint32_t (n), buf)) verdict = "read before failed (nothing written)";
  else {
    preflight = true;
    for (uint64_t i = 0; preflight && i < n; ++i) {
      if (allZero (buf + i * kBlock, kBlock)) ++zero;
      else if (isCutT1Block (buf + i * kBlock, first + i)) ++cut;
      else { preflight = false; verdict = "the region holds something else (nothing written)"; }
    }
    IOLog ("Y700UfsStore: T1: before: %llu zero blocks, %llu left by a cut T1 run%s\n", zero, cut, preflight ? "" : "; stopping");
  }
  if (preflight) {
    memcpy (gShadow, buf, kMetaBlocks * kBlock);            // the T1 test writes these blocks itself (raw): the shadow just follows
    IOLockLock (gT.lock);
    const bool sealed = !__atomic_load_n (&gShutdown, __ATOMIC_ACQUIRE) && windowSeal (gWindow, gPartitionOk, first, n);
    IOLockUnlock (gT.lock);
    if (!sealed) { preflight = false; verdict = "the window could not be sealed (nothing written)"; }
  }
  if (preflight) {                                          // 2. pass 1: 8 x 32 blocks without FUA, a flush, read back
    for (uint64_t i = 0; i < n; ++i) fillPattern (want + i * kBlock, first + i, 1);
    if (!writeRun (first, n, want, false, true) || !syncLocked ()) verdict = "pass 1 write or flush failed";
    else if (!readLocked (first, uint32_t (n), buf) || memcmp (buf, want, n * kBlock)) verdict = "pass 1 read back differs";
    else IOLog ("Y700UfsStore: T1: pass 1: %llu blocks written (no FUA), flushed, read back equal\n", n);
  }
  if (preflight && verdict[0] == 'P' && verdict[1] == 'A') { // 3. pass 2: one block with FUA, read back
    fillPattern (want, first, 2);
    if (!writeRun (first, 1, want, true, true)) verdict = "pass 2 FUA write failed";
    else if (!readLocked (first, 1, buf) || memcmp (buf, want, kBlock)) verdict = "pass 2 read back differs";
    else IOLog ("Y700UfsStore: T1: pass 2: block %llu written with FUA, read back equal\n", first);
  }
  if (preflight) {                                          // 4. back to zeros (also after a failed pass, while the window is open)
    bzero (want, n * kBlock);
    const bool zeroed = writeRun (first, n, want, true, true) && syncLocked () && readLocked (first, uint32_t (n), buf) && allZero (buf, n * kBlock);
    IOLog ("Y700UfsStore: T1: zeroed again: %s\n", zeroed ? "yes, read back all zero" : "NO");
    if (!zeroed && verdict[0] == 'P' && verdict[1] == 'A') verdict = "zeroing failed";
  }
  IOLockLock (gT.lock);
  windowClose (gWindow);
  IOLockUnlock (gT.lock);
  IOFreeData (buf, n * kBlock);
  IOFreeData (want, n * kBlock);
  IOLog ("Y700UfsStore: T1 write test: %s (writes %llu, syncs %llu, failures %llu); window closed\n", verdict, stat (1), stat (2), stat (3));
}

// The quiesce (docs 1.6). Runs in its own thread; the caller waits at most its deadline. The first caller starts it; a later one (the shutdown
// after a CDC reset's quiesce, say) only waits for that one and names it in its own line.
// W3 (docs/status/w3.md), after T3 (2026-12-15): the timed quiesce froze page writes while APFS was still mounted and busy, and closed the
// window; every later write failed, NativeRamBlock stopped all Data writes (directFailed) and APFS logged EIO for the last minute (394 lines:
// tx_flush ... failed: 5, disk4: I/O error), so its last transactions were lost. Now:
//   1. (timed and CDC) the file systems commit first: every writable APFS mount gets VNOP_FSYNC(MNT_WAIT) and F_FULLFSYNC on its root (what
//      fsync(2) and fcntl(F_FULLFSYNC) do; VFS_SYNC is not exported to kexts), from a thread of its own, waited for at most a third of the
//      deadline. The power-off/restart path skips it: reboot(2) has synced and unmounted the volumes before PEHaltRestart.
//   2. NativeRamBlock's own flush (doSynchronize: its write-back cache, the data, the dirty bitmap, SYNCHRONIZE CACHE), with Data still
//      writable, so nothing APFS sends meanwhile fails. Repeated (at most 3 rounds) while page writes came in during the flush.
//   3. Under the lock, in one step: a last SYNCHRONIZE CACHE and the window closed. A page written between 2 and 3 is on the device but its
//      bitmap bit is not, so it reads as before at the next boot: the per-page promise of docs 4.3, as for any disk with a write cache.
//   4. (timed only: the reset follows 60 s later, with APFS still mounted) late writes and flushes are HELD: the caller waits, quietly, and
//      is never told "failed", so NativeRamBlock does not give up and APFS does not loop on EIO; the timed reset ends the wait. A holder
//      gives up (one line, then 0) after kHoldMs. The CDC reset and a power-off/restart refuse late writes at once: the reset follows within
//      milliseconds there, and NativeRamBlock's own systemWillShutdown flush in PEHaltRestart must not wait into its 30 s timer.
struct Quiesce { const char *why; volatile SInt32 done; bool live, flushed, hold, fs; unsigned rounds; };
Quiesce gQuiesce;
volatile SInt32 gQuiesceStarted;
IOReturn dataDiskFlush ()
{
  OSDictionary *match = IOService::serviceMatching ("NativeRamBlock");
  if (!match) return kIOReturnNoMemory;
  IOService *disk = IOService::copyMatchingService (match);
  match->release ();
  IOBlockStorageDevice *dev = OSDynamicCast (IOBlockStorageDevice, disk);
  const IOReturn r = dev ? dev->doSynchronize (0, 0, 0) : kIOReturnNotFound;   // NativeRamBlock's flush: data, dirty bitmap, flushes
  if (disk) disk->release ();
  return r;
}
// A write or flush after a timed quiesce: wait (outside the lock) until the reset or kHoldMs, then 0. Returns false always.
// Codex W3 P0: a CDC reset or a power-off/restart (the priority message, before NativeRamBlock's systemWillShutdown) ends the hold at once:
// the holders give up and every later write is refused without waiting, so nothing waits into PEHaltRestart's 30 s timer.
void releaseHold (const char *why)
{
  __atomic_store_n (&gHoldReleased, 1, __ATOMIC_SEQ_CST);  // a timed quiesce that has not set its hold yet will not (quiesceRun checks it after)
  __atomic_store_n (&gHoldUntil, 0, __ATOMIC_SEQ_CST);
  if (__atomic_load_n (&gHoldSaid, __ATOMIC_ACQUIRE)) IOLog ("Y700UfsStore: held Data writes released (%s): refused from now on\n", why);
}
bool holdLate ()
{
  if (OSCompareAndSwap (0, 1, &gHoldSaid)) IOLog ("Y700UfsStore: Data writes after the quiesce are held until the timed reset (not failed)\n");
  while (mach_absolute_time () < __atomic_load_n (&gHoldUntil, __ATOMIC_ACQUIRE)) IOSleep (100);
  if (__atomic_load_n (&gHoldUntil, __ATOMIC_ACQUIRE) && OSCompareAndSwap (0, 1, &gHoldGaveUp))
    IOLog ("Y700UfsStore: held Data writes: no reset after %u s; refused from now on\n", kHoldMs / 1000);
  return false;
}
// Step 1: the writable APFS mounts' paths (vfs_iterate's callout must not block on them), then fsync and F_FULLFSYNC of each root.
constexpr unsigned kFsMax = 8, kFsPath = 1024;
struct FsSync { char *paths; unsigned asked, synced, full; int err; volatile SInt32 done; };
FsSync gFs;
int fsCollect (mount_t mp, void *)
{
  struct vfsstatfs *st = vfs_statfs (mp);
  if (!st || vfs_isrdonly (mp) || strncmp (st->f_fstypename, "apfs", sizeof (st->f_fstypename)) || gFs.asked >= kFsMax) return VFS_RETURNED;
  snprintf (gFs.paths + gFs.asked++ * kFsPath, kFsPath, "%s", st->f_mntonname);
  return VFS_RETURNED;
}
void fsSyncWorker (void *, wait_result_t)
{
  vfs_iterate (0, fsCollect, nullptr);
  vfs_context_t ctx = vfs_context_current ();
  for (unsigned i = 0; i < gFs.asked; ++i) {
    vnode_t vp = nullptr;
    int e = vnode_lookup (gFs.paths + i * kFsPath, 0, &vp, ctx);
    if (!e) {
      e = VNOP_FSYNC (vp, MNT_WAIT, ctx);
      if (!VNOP_IOCTL (vp, F_FULLFSYNC, nullptr, 0, ctx)) gFs.full++;
      vnode_put (vp);
    }
    if (!e) gFs.synced++; else gFs.err = e;
  }
  __atomic_store_n (&gFs.done, 1, __ATOMIC_RELEASE);
  thread_terminate (current_thread ());
}
void fsSync (const char *why, uint32_t ms)
{
  gFs.paths = static_cast<char *> (IOMallocData (kFsMax * kFsPath));   // kept for good: a worker that outlives the wait still uses it
  thread_t th = nullptr;
  if (!gFs.paths || kernel_thread_start (fsSyncWorker, nullptr, &th) != KERN_SUCCESS) { IOLog ("Y700UfsStore: quiesce (%s): file systems not synced (no memory or thread)\n", why); return; }
  thread_deallocate (th);
  uint64_t deadline;
  clock_interval_to_deadline (ms, kMillisecondScale, &deadline);
  while (!__atomic_load_n (&gFs.done, __ATOMIC_ACQUIRE) && mach_absolute_time () < deadline) IOSleep (10);
  if (!__atomic_load_n (&gFs.done, __ATOMIC_ACQUIRE)) IOLog ("Y700UfsStore: quiesce (%s): file systems: sync not finished in %u ms; flushing what is there\n", why, ms);
  else IOLog ("Y700UfsStore: quiesce (%s): file systems synced: %u of %u writable APFS mounts (fsync, F_FULLFSYNC %u)%s\n", why, gFs.synced, gFs.asked,
              gFs.full, gFs.err ? ", an error" : "");
}
void quiesceRun (Quiesce *q, uint32_t deadlineMs)
{
  IOLockLock (gT.lock);
  __atomic_store_n (&gShutdown, true, __ATOMIC_RELEASE);    // no seal from now on, whatever comes later
  q->live = gLive && windowOpen (gWindow);
  IOLockUnlock (gT.lock);
  if (q->live) {
    if (q->fs) fsSync (q->why, deadlineMs / 3);             // 1. the file systems commit (Data still writable)
    IOReturn r = kIOReturnError;
    bool last = false;
    for (q->rounds = 1;; ++q->rounds) {                     // 2. NativeRamBlock's flush, without the lock: it comes back through the store
      IOLockLock (gT.lock);
      const uint64_t before = gPageWrites;
      IOLockUnlock (gT.lock);
      r = dataDiskFlush ();
      IOLockLock (gT.lock);
      if (gPageWrites == before || q->rounds == 3) {        // 3. quiet (or the third round): a last flush and the close, in one step
        last = syncHeld ();
        if (q->hold) {                                      // 4. late writes wait for the timed reset
          uint64_t until;
          clock_interval_to_deadline (kHoldMs, kMillisecondScale, &until);
          __atomic_store_n (&gHoldUntil, until, __ATOMIC_SEQ_CST);
          if (__atomic_load_n (&gHoldReleased, __ATOMIC_SEQ_CST)) __atomic_store_n (&gHoldUntil, 0, __ATOMIC_SEQ_CST);   // a halt or CDC reset came first
          gHold = true;
        }
        windowClose (gWindow);
        IOLockUnlock (gT.lock);
        break;
      }
      IOLockUnlock (gT.lock);
    }
    q->flushed = r == kIOReturnSuccess && last;
  }
  __atomic_store_n (&q->done, 1, __ATOMIC_RELEASE);
}
uint32_t gQuiesceDeadline;
void quiesceWorker (void *arg, wait_result_t) { quiesceRun (static_cast<Quiesce *> (arg), gQuiesceDeadline); thread_terminate (current_thread ()); }
// Returns when the quiesce finished or after deadlineMs. gQuiesce lives for good: a worker that outlives its caller still writes into it.
// hold: late writes wait (the timed path); fs: the file systems commit first (timed and CDC, while volumes are mounted).
void quiesce (const char *why, uint32_t deadlineMs, bool hold, bool fs)
{
  __atomic_store_n (&gShutdown, true, __ATOMIC_RELEASE);    // first of all: whatever happens below, nothing is sealed from now on
  if (!gT.lock) { IOLog ("Y700UfsStore: quiesce (%s): no transport yet; no seal from now on\n", why); return; }
  const bool first = OSCompareAndSwap (0, 1, &gQuiesceStarted);
  if (first) {
    __atomic_store_n (&gQuiesce.why, why, __ATOMIC_RELEASE);
    gQuiesce.hold = hold; gQuiesce.fs = fs; gQuiesceDeadline = deadlineMs;
    bump (5);
    thread_t th = nullptr;
    if (kernel_thread_start (quiesceWorker, &gQuiesce, &th) == KERN_SUCCESS) thread_deallocate (th);
    else {                                                  // no thread: no flush and no waiting for the lock (a command may hold it for 30 s);
      __atomic_store_n (&gKilled, true, __ATOMIC_RELEASE);  // nothing more is sent at all
      IOLog ("Y700UfsStore: quiesce INCOMPLETE (%s): no thread; nothing more is written, no flush: unclean reset\n", why);
      return;
    }
  }
  uint64_t deadline;
  clock_interval_to_deadline (deadlineMs, kMillisecondScale, &deadline);
  while (!__atomic_load_n (&gQuiesce.done, __ATOMIC_ACQUIRE) && mach_absolute_time () < deadline) IOSleep (10);
  const char *earlier = __atomic_load_n (&gQuiesce.why, __ATOMIC_ACQUIRE);       // set by the first caller right after it won gQuiesceStarted
  const char *e1 = first ? "" : ", earlier: ", *e2 = first ? "" : earlier ? earlier : "?";
  if (!__atomic_load_n (&gQuiesce.done, __ATOMIC_ACQUIRE)) IOLog ("Y700UfsStore: quiesce INCOMPLETE (%s%s%s): not finished in %u ms: unclean reset\n", why, e1, e2, deadlineMs);
  else if (!gQuiesce.live) IOLog ("Y700UfsStore: quiesced (%s%s%s): no window open; no seal from now on\n", why, e1, e2);
  else IOLog ("Y700UfsStore: quiesced (%s%s%s): flush %s, window closed (writes %llu, syncs %llu, frozen refusals %llu)%s%s\n", why, e1, e2,
              gQuiesce.flushed ? "ok" : "FAILED", stat (1), stat (2), stat (4), first && gQuiesce.rounds > 1 ? "; flush rounds: " : "",
              first && gQuiesce.rounds > 1 ? (gQuiesce.rounds == 2 ? "2" : "3") : "");
  if (first && __atomic_load_n (&gQuiesce.done, __ATOMIC_ACQUIRE) && gQuiesce.live)
    IOLog ("Y700UfsStore: after the quiesce (%s): late Data writes are %s\n", why, gQuiesce.hold ? "held until the timed reset (at most 75 s), not failed" : "refused (the reset follows)");
}
void timedQuiesce (thread_call_param_t, thread_call_param_t) { quiesce ("timed reset in 60 s", 58000, true, true); }
// W3: IOKit's halt/restart action. PEHaltRestart(kPEHaltCPU or kPERestartCPU) (xnu iokit/Kernel/IOPlatformExpert.cpp PEHaltRestartInternal, from
// halt_all_cpus after reboot(2) has unmounted the volumes) runs IOPMrootDomain::handlePlatformHaltRestart: the priority clients, every power-plane
// driver's systemWillShutdown (NativeRamBlock's own flush among them), then IOCPURunPlatformHaltRestartActions, which calls this; only then does
// it return to PE_halt_restart (piano-psci-halt: PSCI SYSTEM_OFF / SYSTEM_RESET). The 2026-12-15 T2 power-off from the Apple menu ended that way
// with no quiesce line. The action is called only there: a panic restart takes the panic actions, which this driver has none of (no
// IOPlatformPanicAction property), so nothing of this runs in a panic. Same pattern as reference A's Sm8750UsbHost
// (onepluspad-2pro-macos@479ada0:drivers/soc/usb/host/Sm8750UsbHost/Sm8750UsbHost.cpp:1077, 2103-2106, 2178-2180).
constexpr const char *kHaltRestartAction = "IOPlatformHaltRestartAction";
constexpr uint32_t kHaltActionPriority = 1000;
// PEHaltRestart's own 30 s timer (kShutdownTimeout) runs from before the power-plane notifications; the quiesce takes well under a second
// (at most 192 bitmap blocks and two flushes). If the UFS does not answer, it is given up after 15 s ("quiesce INCOMPLETE"), so the kernel
// reaches PSCI before its timer panics.
constexpr uint32_t kHaltDeadlineMs = 15000;
// Codex W3 P0: the halt action's deadline counts from the priority message (the start of handlePlatformHaltRestart, right after PEHaltRestart
// armed its 30 s timer and synced NVRAM): at most 15 s, and never past 25 s after that message (at least 1 s).
uint64_t gHaltBegan;                          // mach_absolute_time of kIOMessageSystemWillPowerOff/Restart; 0: none seen
uint32_t haltDeadline ()
{
  const uint64_t began = __atomic_load_n (&gHaltBegan, __ATOMIC_ACQUIRE);
  if (!began) return 10000;
  uint64_t ns = 0;
  absolutetime_to_nanoseconds (mach_absolute_time () - began, &ns);
  const uint64_t spent = ns / 1000000;
  return spent >= 24000 ? 1000 : spent + kHaltDeadlineMs > 25000 ? uint32_t (25000 - spent) : kHaltDeadlineMs;
}
IOReturn haltMessage (void *, void *, UInt32 type, IOService *, void *, vm_size_t)
{
  if (type == kIOMessageSystemWillPowerOff || type == kIOMessageSystemWillRestart) {
    __atomic_store_n (&gHaltBegan, mach_absolute_time (), __ATOMIC_RELEASE);
    releaseHold (type == kIOMessageSystemWillPowerOff ? "power-off" : "restart");
  }
  return kIOReturnSuccess;
}
}

// The CDC reset reaches the quiesce through the platform expert: IOPlatformExpert::callPlatformFunction looks up the resource of that name and
// calls this object's callPlatformFunction (no link dependency between Y700Usb and this driver).
class Y700UfsQuiesce : public IOService {
  OSDeclareDefaultStructors (Y700UfsQuiesce)
public:
  IOReturn callPlatformFunction (const OSSymbol *name, bool wait, void *p1, void *p2, void *p3, void *p4) override
  {
    if (name && name->isEqualTo ("y700-ufs-quiesce")) {
      const uintptr_t ms = reinterpret_cast<uintptr_t> (p1);
      releaseHold ("CDC reset");                            // after a timed quiesce: the reset follows now
      quiesce ("CDC reset", ms && ms <= 65000 ? uint32_t (ms) : 65000, false, true);
      return kIOReturnSuccess;
    }
    if (name && name->isEqualTo (kHaltRestartAction)) {    // IOServicePlatformAction: p1 = the priority, p2 = PEHaltRestart's type
      const uintptr_t type = reinterpret_cast<uintptr_t> (p2);
      if (type == kPEHaltCPU || type == kPEUPSDelayHaltCPU) quiesce ("shutdown: power-off", haltDeadline (), false, false);
      else if (type == kPERestartCPU) quiesce ("shutdown: restart", haltDeadline (), false, false);
      // any other type (kPEPagingOff: this macOS kernel runs the actions for it too, IOPMrootDomain.cpp handlePlatformHaltRestart, while the
      // volumes may still be mounted) leaves the store alone
      return kIOReturnSuccess;
    }
    return IOService::callPlatformFunction (name, wait, p1, p2, p3, p4);
  }
};
OSDefineMetaClassAndStructors (Y700UfsQuiesce, IOService)

namespace {
bool gQuiesceArmed, gCdcQuiesce, gHaltQuiesce;
// Armed once, at attach, before any seal can happen (a quiesce that comes first shuts the store down, so a later seal is refused); the open
// refuses a store that may write without both reset paths quiesced.
bool armQuiesce ()
{
  if (gQuiesceArmed) return true;
  const uint32_t secs = argU32 ("piano-reset-after", 0);
  if (secs && secs < 120) { IOLog ("Y700UfsStore: piano-reset-after=%u is under 120 s: no room for the quiesce\n", secs); return false; }
  if (!gCdcQuiesce) { IOLog ("Y700UfsStore: the CDC quiesce was not published at the start\n"); return false; }
  if (!gHaltQuiesce) { IOLog ("Y700UfsStore: the shutdown quiesce (halt/restart action) was not registered at the start\n"); return false; }
  if (secs) {
    thread_call_t call = thread_call_allocate (timedQuiesce, nullptr);
    uint64_t at;
    nanoseconds_to_absolutetime (uint64_t (secs - 60) * NSEC_PER_SEC, &at);   // mach_absolute_time counts from boot, as piano-reset-after's timer
    if (!call || thread_call_enter_delayed (call, at)) { IOLog ("Y700UfsStore: the timed quiesce could not be armed\n"); return false; }
  }
  gQuiesceArmed = true;
  IOLog ("Y700UfsStore: quiesce armed: %s, and on the CDC reset (y700-ufs-quiesce), and at every power-off and restart (halt/restart action)\n",
         secs ? "60 s before piano-reset-after" : "no timed reset");
  return true;
}
#endif
}

const DataWindow *y700storeWindow () { return &gWindow; }
bool y700storeWanted () { return storeMode () || wtestBlocks (); }

void y700storeGone (const char *why)
{
  if (gT.lock) {
    IOLockLock (gT.lock);                                   // waits for a command in flight; nothing is sent after this
    gLive = false;
    windowClose (gWindow);
    IOLockUnlock (gT.lock);
  }
  __atomic_store_n (&gReady, -1, __ATOMIC_RELEASE);
  if (y700storeWanted ()) IOLog ("Y700UfsStore: no transport: %s; the store is not opened this boot\n", why);
}

void y700storePublished ()
{
  if (gLive) __atomic_store_n (&gReady, 1, __ATOMIC_RELEASE);
}

void y700storeAttach (const Y700StoreTransport &t)
{
  static volatile SInt32 once;
  if (!OSCompareAndSwap (0, 1, &once)) return;
  gT = t;
  gLive = t.lock && t.read;
  const unsigned mode = storeMode ();
  const uint32_t wtest = wtestBlocks ();
  char arg[80];
  const char *argWhy = PE_parse_boot_arg_str ("y700-ufs-data", arg, sizeof (arg)) ? checkDataArg (arg) : "y700-ufs-data not given";
  const char *why = !gLive ? "no transport" : argWhy ? argWhy : partitionCheck (true);
  gPartitionOk = !why;
  IOLog ("Y700UfsStore: Data partition: %s%s (data-persist=%u%s, %s build)\n", why ? "REFUSED: " : "the same", why ? why : "", mode,
         wtest ? ", y700-ufs-wtest" : "", Y700_UFS_DATA_WRITES ? "write" : "read-only");
  if (gPartitionOk && (mode == 1 || wtest)) {               // the probe's report of the window (read only)
    uint8_t *meta = static_cast<uint8_t *> (IOMallocData (kMetaBlocks * kBlock));
    Window w; char detail[120];
    if (meta && readWindowState (meta, &w, detail, sizeof (detail))) IOLog ("Y700UfsStore: window: %s: %s\n", windowName (w), detail);
    if (meta) IOFreeData (meta, kMetaBlocks * kBlock);
    uint8_t *mib = static_cast<uint8_t *> (IOMallocData (kWtestBlocks * kBlock));
    if (mib && readLocked (kDataFirst, uint32_t (kWtestBlocks), mib))
      IOLog ("Y700UfsStore: first 1 MiB of macos_data (LBA %llu..%llu): %s\n", kDataFirst, kDataFirst + kWtestBlocks - 1, allZero (mib, kWtestBlocks * kBlock) ? "all zero" : "NOT all zero");
    if (mib) IOFreeData (mib, kWtestBlocks * kBlock);
  }
#if Y700_UFS_DATA_WRITES
  if (mode == 2 && gPartitionOk) armQuiesce ();            // before NativeRamBlock can open: a CDC or timed reset from now on is quiesced
  if (wtest) {
    if (wtest != kWtestBlocks) IOLog ("Y700UfsStore: y700-ufs-wtest=%u: only 256 is allowed; no test\n", wtest);
    else if (mode) IOLog ("Y700UfsStore: y700-ufs-wtest goes without data-persist; no test\n");
    else if (gPartitionOk) writeTest ();
  }
#else
  if (wtest) IOLog ("Y700UfsStore: y700-ufs-wtest: this read-only build writes nothing\n");
#endif
}

void y700storeGateAsUfs (uint32_t direction, uint8_t flags, const uint8_t *cdb, unsigned cdbLength, uint32_t bytes)
{
  // Slot 0's descriptors exactly as Y700UfsRead.cpp submit() and scsi() fill them, at stand-in addresses (the check is on the bytes).
  constexpr uint64_t ucdPhys = 0x80001000ULL, dataPhys = 0x80003000ULL;
  uint8_t utrd[32] = {}, ucd[32] = {}, prdt[16] = {};
  auto put32 = [](uint8_t *p, uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = uint8_t (v >> (8 * i)); };
  const uint32_t entries = bytes ? 1 : 0;
  put32 (utrd, 0x10000000U | (direction << 25));
  put32 (utrd + 8, 0x0f);
  put32 (utrd + 16, uint32_t (ucdPhys)); put32 (utrd + 20, uint32_t (ucdPhys >> 32));
  put32 (utrd + 24, (512U >> 2) | ((kGateRspOffset >> 2) << 16));
  put32 (utrd + 28, entries | ((kGatePrdtOffset >> 2) << 16));
  if (bytes) { put32 (prdt, uint32_t (dataPhys)); put32 (prdt + 4, uint32_t (dataPhys >> 32)); put32 (prdt + 12, bytes - 1); }
  ucd[0] = 0x01; ucd[1] = flags; ucd[2] = 0;
  ucd[12] = uint8_t (bytes >> 24); ucd[13] = uint8_t (bytes >> 16); ucd[14] = uint8_t (bytes >> 8); ucd[15] = uint8_t (bytes);
  for (unsigned i = 0; i < cdbLength && i < 16; ++i) ucd[16 + i] = cdb[i];
  if (const char *why = gateCommand (utrd, ucd, ucdPhys, prdt, bytes, entries, dataPhys, nullptr, &gWindow))
    panic ("Y700UfsStore: command refused by the gate: %s (op %02x flags %02x)", why, cdb[0], flags);
}

// ---- reference A's store interface (onepluspad-2pro-macos@403128f:drivers/common/ramblock/NativeRamBlock.cpp:54-75), as y700_store_*: --------
// NativeRamBlock's own bridge (drivers/Desktop/NativeUfsStoreBridge.cpp) defines native_ufs_store_* and calls these through the table below
// (Y700UfsStoreOps.h), fetched with the platform function y700-store-ops: no link between the two kexts.
extern "C" {
unsigned y700_store_mode (void) { return storeMode (); }
int y700_store_ready (void) { return __atomic_load_n (&gReady, __ATOMIC_ACQUIRE); }

int y700_store_open (uint64_t blocks, uint64_t *firstLba, const char **why)
{
  static const char *reason;
  static char detail[200];
  const unsigned mode = storeMode ();
  int ok = 0;
  reason = "";
  const bool init = argU32 ("y700-ufs-store-init", 0) == 1, erase = argU32 ("y700-ufs-store-erase", 0) == 1;
  uint64_t lba = 0;
  uint8_t *meta = nullptr;
  if (!mode) reason = "off";
  else if (__atomic_load_n (&gReady, __ATOMIC_ACQUIRE) != 1 || !gLive) reason = "no transport";
  else if (!gPartitionOk) reason = "the Data partition check refused (see the Data partition line)";
  else if (gOpened) reason = "already open";
  else if (blocks != kStoreWindowBlocks) { snprintf (detail, sizeof (detail), "window of %llu blocks; this driver is built for exactly %llu (the 24 GiB seed)", blocks, kStoreWindowBlocks); reason = detail; }
  else if (!PE_parse_boot_argn ("data-store-lba", &lba, sizeof (lba)) || lba != kDataFirst) reason = "data-store-lba=22751232 is required";
  else if (argGiven ("data-store-replace") || argGiven ("sheng-data-reset")) reason = "data-store-replace/sheng-data-reset are refused; y700-ufs-store-erase=1 starts over";
  else if (wtestBlocks ()) reason = "y700-ufs-wtest goes without data-persist";
  else if (init && erase) reason = "y700-ufs-store-init and y700-ufs-store-erase together";
  else if ((init || erase) && mode != 2) reason = "y700-ufs-store-init/erase need data-persist=2";
  else if (const char *g = partitionCheck (false)) { snprintf (detail, sizeof (detail), "GPT re-check before the seal: %s", g); reason = detail; }
  else if (!(meta = static_cast<uint8_t *> (IOMallocData (kMetaBlocks * kBlock)))) reason = "no memory";
  else {
    Window w; char state[120];
    if (!readWindowState (meta, &w, state, sizeof (state))) reason = "the window could not be read";
    else {
      IOLog ("Y700UfsStore: window: %s: %s\n", windowName (w), state);
      if (mode == 1) {                                      // the probe: read only, never sealed; reads of header and bitmap must stay as read
        IOLockLock (gT.lock);
        gShadow = meta; meta = nullptr;
        IOLockUnlock (gT.lock);
        ok = 1;
      }
#if Y700_UFS_DATA_WRITES
      else if (!gQuiesceArmed) reason = "the quiesce is not armed (see the quiesce line at attach)";
      else if (!(erase || w == Window::Valid || (w == Window::Blank && init))) {
        snprintf (detail, sizeof (detail), "window %s (%s): %s", windowName (w), state,
                  w == Window::Blank ? "making the store needs y700-ufs-store-init=1" : "only y700-ufs-store-erase=1 starts it over");
        reason = detail;
      } else {
        IOLockLock (gT.lock);
        IOService *resources = IOService::getResourceService ();   // Y700Usb's CDC reset may have come before this driver published its quiesce
        if (resources && resources->getProperty ("y700-reset-requested")) __atomic_store_n (&gShutdown, true, __ATOMIC_RELEASE);
        const bool sealed = !__atomic_load_n (&gShutdown, __ATOMIC_ACQUIRE) && windowSeal (gWindow, gPartitionOk, kDataFirst, kStoreWindowBlocks);
        if (sealed) { gShadow = meta; meta = nullptr; gHeaderWritable = erase || w == Window::Blank; }
        IOLockUnlock (gT.lock);
        if (!sealed) reason = gShutdown ? "the quiesce has begun: no seal" : "the window could not be sealed";
        else if (erase && !eraseWindow ()) reason = "y700-ufs-store-erase failed (window closed)";
        else {
          ok = 1;
          IOLog ("Y700UfsStore: window sealed: LBA %llu..%llu%s\n", gWindow.first, gWindow.last,
                 erase ? ", erased (header, then bitmap)" : w == Window::Blank ? ", blank: NativeRamBlock makes the store" : ", resuming the store");
        }
      }
#endif
    }
  }
  if (meta) IOFreeData (meta, kMetaBlocks * kBlock);
  if (ok) { gOpened = true; if (firstLba) *firstLba = kDataFirst; }
  IOLog ("Y700UfsStore: open (data-persist=%u%s%s): %s%s\n", mode, init ? ", init" : "", erase ? ", erase" : "", ok ? (mode == 2 ? "read-write" : "read-only") : "refused: ", ok ? "" : reason);
  if (why) *why = reason;
  return ok;
}

int y700_store_read (uint64_t rel, uint32_t blocks, void *dst)
{
  if (!gOpened || !dst || !blocks || rel >= kStoreWindowBlocks || blocks > kStoreWindowBlocks - rel) return 0;
  IOLockLock (gT.lock);
  bool ok = readHeld (kDataFirst + rel, blocks, dst);
  if (ok && !shadowMatches (kDataFirst + rel, blocks, static_cast<const uint8_t *> (dst))) {
    ok = false;
    windowClose (gWindow);
    bump (6);
    IOLog ("Y700UfsStore: a read of the header or bitmap differs from what the open read and this boot wrote: refused; the window is closed\n");
  }
  IOLockUnlock (gT.lock);
  if (ok) bump (0);
  return ok;
}

#if Y700_UFS_DATA_WRITES
static int storeWrite (uint64_t rel, uint32_t blocks, const void *src, bool fua)
{
  if (!gOpened || storeMode () != 2 || !src || !blocks || rel >= kStoreWindowBlocks || blocks > kStoreWindowBlocks - rel) return 0;
  return writeRun (kDataFirst + rel, blocks, static_cast<const uint8_t *> (src), fua) ? 1 : 0;
}
int y700_store_write (uint64_t rel, uint32_t blocks, const void *src) { return storeWrite (rel, blocks, src, true); }
int y700_store_write_cached (uint64_t rel, uint32_t blocks, const void *src) { return storeWrite (rel, blocks, src, false); }
int y700_store_sync (void) { return gOpened && storeMode () == 2 && syncLocked () ? 1 : 0; }
#else
int y700_store_write (uint64_t, uint32_t, const void *) { return 0; }
int y700_store_write_cached (uint64_t, uint32_t, const void *) { return 0; }
int y700_store_sync (void) { return 0; }
#endif
unsigned y700_store_gpt_check (void) { return gPartitionOk && !partitionCheck (false) ? 0 : 5; }
}

// The table and its platform function (published at Y700Ufs's start, Y700Ufs.cpp, before anything could ask for it).
static const Y700StoreOps kOps = { kY700StoreOpsVersion, Y700_UFS_DATA_WRITES, y700_store_mode, y700_store_ready, y700_store_open, y700_store_read,
                                   y700_store_write, y700_store_write_cached, y700_store_sync, y700_store_gpt_check };
class Y700UfsStoreTable : public IOService {
  OSDeclareDefaultStructors (Y700UfsStoreTable)
public:
  IOReturn callPlatformFunction (const OSSymbol *name, bool wait, void *p1, void *p2, void *p3, void *p4) override
  {
    if (name && name->isEqualTo ("y700-store-ops") && p1) { *static_cast<const Y700StoreOps **> (p1) = &kOps; return kIOReturnSuccess; }
    return IOService::callPlatformFunction (name, wait, p1, p2, p3, p4);
  }
};
OSDefineMetaClassAndStructors (Y700UfsStoreTable, IOService)
void y700storePublishTable (IOService *provider)
{
  (void) provider;                                          // the read-only build registers nothing
  static volatile SInt32 once;
  if (!OSCompareAndSwap (0, 1, &once)) return;
#if Y700_UFS_DATA_WRITES
  // The CDC reset's quiesce, published at the driver's start, before any transport, open or seal: a reset requested at any later moment
  // shuts the store down (no seal from then on), or flushes and closes it.
  // W3: the same object is IOKit's halt/restart action: registerService installs it from the property (xnu iokit/Kernel/IOService.cpp
  // registerService -> IOPlatformActions.cpp IOInstallServicePlatformActions); it hangs below our provider, the platform expert device.
  Y700UfsQuiesce *q = OSTypeAlloc (Y700UfsQuiesce);
  if (q && q->init ()) {
    IOService::publishResource ("y700-ufs-quiesce", q); gCdcQuiesce = true;
    // the priority message of a power-off/restart: ends a hold and starts the halt action's clock (Codex W3 P0)
    IONotifier *note = registerPrioritySleepWakeInterest (haltMessage, q, nullptr);
    if (note && q->setProperty (kHaltRestartAction, kHaltActionPriority, 32) && provider && q->attach (provider)) { q->registerService (); gHaltQuiesce = true; }
    else IOLog ("Y700UfsStore: the shutdown quiesce could not be registered: the store will not open\n");
  } else IOLog ("Y700UfsStore: the CDC quiesce could not be published: the store will not open\n");
  if (q) q->release ();
#endif
  Y700UfsStoreTable *t = OSTypeAlloc (Y700UfsStoreTable);
  if (!t || !t->init ()) { IOLog ("Y700UfsStore: the store table could not be published: NativeRamBlock sees no store\n"); return; }
  IOService::publishResource ("y700-store-ops", t);       // the resource dictionary keeps it
  t->release ();
}
