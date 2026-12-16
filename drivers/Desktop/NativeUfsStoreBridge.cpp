// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task W1, docs/w1-ufs-data.md section 2): the store interface NativeRamBlock calls (reference A's NativeUfs functions,
// onepluspad-2pro-macos@403128f:drivers/common/ramblock/NativeRamBlock.cpp:54-75), for the collections with Y700UfsStoreRO or Y700UfsStoreRW. It
// replaces NativeUfsAbsent.cpp ("no store") in NativeRamBlockStoreRO/RW. The calls that carry the store go to the store build's table
// (Y700UfsStoreOps.h), fetched once through the platform function "y700-store-ops" (waiting up to 30 s for the store build to publish it); the
// rest answer as the stub does: no async calls (-1: NativeRamBlock falls back to the synchronous ones, DirectConcurrent.h:7-12), no UNMAP, no
// system sleep. Without the table every call answers "no store" (mode 0), exactly as the stub. Nothing here touches hardware.
// W2 (docs/status/w2.md): y700-data-required=1 (tools/mkadt.py: only with Y700UfsStoreRW and data-persist=2, the daily desk): Data must come
// from the store. Instead of NativeRamBlock's silent RAM-disk fallback (whose 1536 MiB budget under a 24 GiB disk ended in APFS "Container
// corruption" on m2i, 2026-12-15) the kernel panics before Data is mounted, with the reason: no store table or not data-persist=2, the window
// refused, or the store not resumed/made (blank, failed or another seed's: NativeRamBlock's state after the open). Nothing is written by
// this; a panic resets the tablet. Without the argument nothing changes.
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <kern/debug.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include "Y700UfsStoreOps.h"

static const Y700StoreOps *table;
static volatile SInt32 state;                 // 0 not asked, 1 asking, 2 answered (table set or not)
static const Y700StoreOps *ops ()
{
  if (__atomic_load_n (&state, __ATOMIC_ACQUIRE) == 2) return table;
  if (!OSCompareAndSwap (0, 1, &state)) {    // another caller is asking: wait for its answer, never a transient "no store"
    while (__atomic_load_n (&state, __ATOMIC_ACQUIRE) != 2) IOSleep (10);
    return table;
  }
  OSDictionary *match = IOService::resourceMatching ("y700-store-ops");
  IOService *resource = match ? IOService::waitForMatchingService (match, 30ULL * 1000 * 1000 * 1000) : nullptr;
  if (match) match->release ();
  if (resource) resource->release ();
  const Y700StoreOps *t = nullptr;
  IOService *pe = IOService::getPlatform ();
  if (resource && pe && pe->callPlatformFunction ("y700-store-ops", false, &t, nullptr, nullptr, nullptr) == kIOReturnSuccess && t &&
      t->version == kY700StoreOpsVersion) table = t;     // set before state 2 is published
  IOLog ("NativeRamBlock: store bridge: %s\n", table ? (table->writes ? "Y700UfsStoreRW" : "Y700UfsStoreRO") : "no store table (no store)");
  __atomic_store_n (&state, 2, __ATOMIC_RELEASE);
  return table;
}

extern volatile uint32_t native_data_persist_state;    // NativeRamBlock.cpp (same kext): 2 resumed, 3 fresh; anything else runs volatile
static bool required ()
{
  static volatile SInt32 asked;                 // 0 not read, 1 no, 2 yes
  SInt32 v = __atomic_load_n (&asked, __ATOMIC_ACQUIRE);
  if (!v) { uint32_t r = 0; v = PE_parse_boot_argn ("y700-data-required", &r, sizeof r) && r == 1 ? 2 : 1; __atomic_store_n (&asked, v, __ATOMIC_RELEASE); }
  return v == 2;
}
static volatile SInt32 gptChecks;
extern "C" {
unsigned native_ufs_store_mode (void)
{
  const Y700StoreOps *t = ops ();
  const unsigned m = t ? t->mode () : 0;
  if (m != 2 && required ())
    panic ("NativeRamBlock: y700-data-required=1 but %s: Data would be a RAM disk; not booting the desktop on it (W2)",
           t ? "data-persist is not 2" : "there is no store table (no Y700UfsStoreRW)");
  return m;
}
int native_ufs_store_ready (void) { const Y700StoreOps *t = ops (); return t ? t->ready () : -1; }
int native_ufs_store_open (uint64_t blocks, uint64_t *first, const char **why)
{
  const Y700StoreOps *t = ops ();
  if (!t) { if (why) *why = "no store table"; return 0; }
  const int ok = t->open (blocks, first, why);
  if (!ok && required ())
    panic ("NativeRamBlock: y700-data-required=1 but the Data store was refused (%s): no RAM-disk fallback (W2)", why && *why ? *why : "-");
  return ok;
}
int native_ufs_store_read (uint64_t rel, uint32_t blocks, void *dst) { const Y700StoreOps *t = ops (); return t ? t->read (rel, blocks, dst) : 0; }
int native_ufs_store_write (uint64_t rel, uint32_t blocks, const void *src) { const Y700StoreOps *t = ops (); return t ? t->write (rel, blocks, src) : 0; }
int native_ufs_store_write_cached (uint64_t rel, uint32_t blocks, const void *src) { const Y700StoreOps *t = ops (); return t ? t->writeCached (rel, blocks, src) : 0; }
int native_ufs_store_sync (void) { const Y700StoreOps *t = ops (); return t ? t->sync () : 0; }
unsigned native_ufs_store_gpt_check (void)
{
  const Y700StoreOps *t = ops ();
  // NativeRamBlock's second GPT check comes right after the store's open, once its state is set (NativeRamBlock.cpp, set-up).
  if (OSIncrementAtomic (&gptChecks) == 1 && required ()) {
    const uint32_t st = native_data_persist_state;
    if (st != 2 && st != 3)
      panic ("NativeRamBlock: y700-data-required=1 but the store was not resumed or made (state %u: 1 blank, 4 failed, 7 another seed's): "
             "no RAM-disk fallback (W2)", st);
  }
  return t ? t->gptCheck () : 0xff;
}
int native_ufs_store_read_async (uint64_t, uint32_t, void *, void (*)(void *, int, bool), void *) { return -1; }
int native_ufs_store_write_async (uint64_t, uint32_t, const void *, int, void (*)(void *, int, bool), void *) { return -1; }
int native_ufs_store_submit_pages_batch_async (int, int, uint64_t, uint32_t, void *, uint64_t, void (*)(void *, int, bool), void *) { return -1; }
void native_ufs_perf_snapshot (uint64_t out[6]) { for (int i = 0; i < 6; ++i) out[i] = 0; }
int native_ufs_store_unmap_open (uint64_t, uint32_t *maxBlocks, const char **why) { if (maxBlocks) *maxBlocks = 0; if (why) *why = "no UNMAP in this port"; return 0; }
int native_ufs_store_unmap (uint64_t, uint64_t) { return 0; }
IOService *native_ufs_power_parent (void) { return nullptr; }
void native_ufs_power_veto (const char *) {}
}
