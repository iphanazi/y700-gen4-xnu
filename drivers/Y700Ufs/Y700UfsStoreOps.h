// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task W1, docs/w1-ufs-data.md section 2): the store calls as a table, handed from the store build (Y700UfsStore.cpp) to NativeRamBlock's
// bridge (drivers/Desktop/NativeUfsStoreBridge.cpp) at run time through the platform function "y700-store-ops" (IOPlatformExpert::
// callPlatformFunction finds the resource of that name). No link between the two kexts: tests/collection.py accepts calls from our drivers only
// into the kernel's and Apple's functions, not into another native kext's.
#ifndef Y700_UFS_STORE_OPS_H
#define Y700_UFS_STORE_OPS_H
#include <stdint.h>
struct Y700StoreOps {
  uint32_t version;                   // kY700StoreOpsVersion
  uint32_t writes;                    // 1: the write build (Y700UfsStoreRW), 0: the read-only one
  unsigned (*mode) (void);
  int (*ready) (void);
  int (*open) (uint64_t blocks, uint64_t *firstLba, const char **why);
  int (*read) (uint64_t rel, uint32_t blocks, void *dst);
  int (*write) (uint64_t rel, uint32_t blocks, const void *src);
  int (*writeCached) (uint64_t rel, uint32_t blocks, const void *src);
  int (*sync) (void);
  unsigned (*gptCheck) (void);
};
constexpr uint32_t kY700StoreOpsVersion = 1;
#endif
