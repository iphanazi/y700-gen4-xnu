// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task K4): the read-only block layer. One GPT partition of a transport, chosen by name, published as a write-protected
// IOBlockStorageDevice, so that IOStorageFamily makes a read-only IOMedia of it and APFS can mount what is in it. The transport only reads:
// its interface has no write at all. Two transports use it: the UFS read mode (Y700UfsRead.cpp, LUN 0, y700-ufs-publish=NAME) and, for the
// emulator, a virtio-mmio disk (Y700RoVirtio.cpp, y700-roblock-virtio=1), so the same layer is proven in QEMU with a test GPT image.
#ifndef Y700_RO_BLOCK_H
#define Y700_RO_BLOCK_H
#include <IOKit/IOService.h>
#include <stdint.h>

struct Y700RoTransport {
  const char *name;            // for the log and the device's strings, e.g. "UFS LUN0"
  uint32_t blockBytes;         // the transport's logical block, 4096 for both
  uint64_t blocks;             // its capacity in those blocks
  uint32_t maxBlocks;          // the most one read may ask for
  void *context;
  // Read `count` blocks from `lba` into `dst` (blockBytes * count bytes). Blocking; called with `lock` held.
  IOReturn (*read) (void *context, uint64_t lba, uint32_t count, void *dst);
  IOLock *lock;                // one per transport, shared by every device on it (the publisher sets it)
};

// LUN 0's or the test disk's primary GPT: the partition whose name is `name` (ASCII, exact). Checks the header and entry CRCs and that the
// partition lies in the usable range; logs every entry. On success *first and *last are transport blocks. scratch: at least 32 blocks.
bool y700roFindPartition (const Y700RoTransport &t, const char *name, uint8_t *scratch, uint64_t *first, uint64_t *last);

// Publish blocks first..last of the transport attached to `provider`, read-only. If the partition begins with an SHNGROOT manifest (reference
// A's root image, Y700RoManifest.h), its windows are published instead, each as its own device with 512-byte blocks (SystemOS first, OS last);
// a manifest that is not valid publishes nothing. Otherwise the partition itself, in the transport's blocks. Registration waits, in one thread,
// until IOBSD is published (as K1's NativeVirtioBlock, to avoid APFS's start deadlock), then registers in order. The transport must stay valid.
bool y700roPublish (IOService *provider, const Y700RoTransport &t, uint64_t first, uint64_t last, const char *partition);
#endif
