// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task W1, docs/w1-ufs-data.md): the persistent Data store's provider, only in the Y700UfsStore builds (Y700_UFS_STORE=1). It answers
// reference A's store interface (native_ufs_store_*, which NativeRamBlock calls, onepluspad-2pro-macos@403128f:drivers/common/ramblock/
// NativeRamBlock.cpp:54-75) over a transport: the UFS read mode's slot 0 (Y700UfsRead.cpp) on the tablet, or the emulator's writable virtio disk
// (Y700StoreVirtio.cpp). Writes exist only with Y700_UFS_DATA_WRITES=1; the read-only flavour has no write path at all.
#ifndef Y700_UFS_STORE_H
#define Y700_UFS_STORE_H
#include <IOKit/IOLib.h>
#include <stdint.h>
#include "Y700UfsGate.h"
class IOService;

// The transport: every call with `lock` held. count is at most kMaxWriteBlocks for write; read may take more (it splits itself).
struct Y700StoreTransport {
  const char *name;
  IOLock *lock;                        // the one lock of slot 0 (or of the virtio queue), shared with the root's read-only devices
  uint64_t lastLba;                    // READ CAPACITY's last 4096-byte block
  void *context;
  IOReturn (*read) (void *context, uint64_t lba, uint32_t count, void *dst);
#if Y700_UFS_DATA_WRITES
  // WRITE(10) of count blocks, FUA or not, then SYNCHRONIZE CACHE(10). kIOReturnSuccess only for a complete, GOOD, residual-free command.
  IOReturn (*write) (void *context, uint64_t lba, uint32_t count, const void *src, bool fua);
  IOReturn (*sync) (void *context);
#endif
};

// The window every command of the store build is checked against (Y700UfsGate.h gateCommand). Read and changed only with the transport's lock.
const y700ufs::DataWindow *y700storeWindow ();
// The transport is up (the read mode has read LUN 0's table): check the Data partition (docs 1.3 step 1), report the window (probe), run the T1
// test if asked. The store becomes ready only with y700storePublished. Called once, without the lock held.
void y700storeAttach (const Y700StoreTransport &t);
// The root's windows are published (UFS read mode, Y700StoreVirtio): from now on NativeRamBlock may open the store.
void y700storePublished ();
// No transport this boot (or it went away): the store is never opened. Safe to call more than once, before or after attach.
void y700storeGone (const char *why);
// Whether this boot wants the store or the T1 test (data-persist or y700-ufs-wtest given): the transport must then stay.
bool y700storeWanted ();
// Publishes the store table for NativeRamBlock's bridge (platform function y700-store-ops). Once, at the driver's start. The write build also
// publishes the CDC reset's quiesce and (W3) registers the shutdown quiesce, IOKit's halt/restart action, below provider (the platform expert device).
void y700storePublishTable (IOService *provider);
// Emulator transports: check, with the very gate the UFS path uses, the UPIU and descriptors that path would build for this command; panics on a
// refusal (exactly as Y700UfsRead.cpp submit() does). direction 0 none, 1 host to device, 2 device to host.
void y700storeGateAsUfs (uint32_t direction, uint8_t flags, const uint8_t *cdb, unsigned cdbLength, uint32_t bytes);
#endif
