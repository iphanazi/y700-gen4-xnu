// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task K1): the store interface NativeRamBlock calls in NativeUfs (reference A drivers/soc/ufs/NativeUfs.cpp), for a collection
// without NativeUfs: there is no store. NativeRamBlock then keeps the Data volume's written pages in memory (data-persist=0), which is
// what reference A's RAM-only desktop does. Nothing here touches hardware. Written for this port: reference A always links NativeUfs.
#include <IOKit/IOService.h>
#include <stdint.h>

extern "C" {
unsigned native_ufs_store_mode(void) { return 0; }                     // no store: NativeRamBlock never opens one
int native_ufs_store_ready(void) { return 1; }
int native_ufs_store_open(uint64_t, uint64_t *, const char **why) { if (why) *why = "no store in this collection"; return 0; }
int native_ufs_store_read(uint64_t, uint32_t, void *) { return 0; }
int native_ufs_store_write(uint64_t, uint32_t, const void *) { return 0; }
int native_ufs_store_write_cached(uint64_t, uint32_t, const void *) { return 0; }
int native_ufs_store_read_async(uint64_t, uint32_t, void *, void (*)(void *, int, bool), void *) { return -1; }
int native_ufs_store_write_async(uint64_t, uint32_t, const void *, int, void (*)(void *, int, bool), void *) { return -1; }
int native_ufs_store_submit_pages_batch_async(int, int, uint64_t, uint32_t, void *, uint64_t, void (*)(void *, int, bool), void *) { return -1; }
void native_ufs_perf_snapshot(uint64_t out[6]) { for (int i = 0; i < 6; ++i) out[i] = 0; }
int native_ufs_store_sync(void) { return 0; }
unsigned native_ufs_store_gpt_check(void) { return 0xff; }
int native_ufs_store_unmap_open(uint64_t, uint32_t *, const char **why) { if (why) *why = "no store in this collection"; return 0; }
int native_ufs_store_unmap(uint64_t, uint64_t) { return 0; }
IOService *native_ufs_power_parent(void) { return nullptr; }            // no part in a system sleep
void native_ufs_power_veto(const char *) {}
}
