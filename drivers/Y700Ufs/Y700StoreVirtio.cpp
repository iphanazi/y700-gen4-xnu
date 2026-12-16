// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task W1, docs/w1-ufs-data.md 5.2): the emulator's stand-in for the UFS transport of the store builds: a virtio-mmio block device of QEMU
// with the tablet's LUN 0 layout (tools/ufs/mktabletdisk.py), read and written in 4096-byte blocks. Every request is first written out as the
// COMMAND UPIU and descriptors the UFS path would send and checked by the same gateCommand with the same data window (Y700UfsStore.cpp
// y700storeGateAsUfs, a refusal is a panic) before it becomes VIRTIO_BLK_T_IN, T_OUT or T_FLUSH; so the gate, the window, the partition check, the
// store and NativeRamBlock run in QEMU exactly as on the tablet. It publishes macos_root's windows read-only (Y700RoBlock.h) and gives the store
// its transport (y700storeAttach). Only with y700-store-virtio=1, only on a CPU that is not Qualcomm's (never on the tablet), only on a device
// offering VIRTIO_F_VERSION_1; the write build also needs VIRTIO_BLK_F_FLUSH and a device that is not read-only. The read-only build has no write
// or flush request at all. Ported from K4's Y700RoVirtio.cpp (itself from K1's NativeVirtioBlock, UniXNU-droidvm 854aac2): the same virtio-mmio
// setup, one split queue of 8, one request at a time, polled.
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSData.h>
#include <pexpert/pexpert.h>
#include <kern/clock.h>
#include <kern/task.h>
#include "Y700RoBlock.h"
#include "Y700UfsStore.h"

namespace {
constexpr unsigned kQueueSize = 8, kTransferBytes = 131072, kBlock = 4096, kSectorsPerBlock = kBlock / 512;
constexpr uint32_t kVirtioBlkTIn = 0;
#if Y700_UFS_DATA_WRITES
constexpr uint32_t kVirtioBlkTOut = 1, kVirtioBlkTFlush = 4;
#endif
struct Descriptor { uint64_t address; uint32_t length; uint16_t flags; uint16_t next; };
struct Request { uint32_t operation; uint32_t reserved; uint64_t sector; };
struct Used { uint32_t id; uint32_t length; };
static_assert (sizeof (Descriptor) == 16 && sizeof (Request) == 16 && sizeof (Used) == 8, "VirtIO wire layout");
inline void dmaBarrier () { __asm__ volatile ("dmb osh" ::: "memory"); }
inline uint32_t regGet (uintptr_t a) { uint32_t v; __asm__ volatile ("ldr %w0, [%1]" : "=r" (v) : "r" (a) : "memory"); return v; }
inline void regPut (uintptr_t a, uint32_t v) { __asm__ volatile ("str %w0, [%1]" : : "r" (v), "r" (a) : "memory"); }
void spinMicros (unsigned us) { uint64_t end; clock_interval_to_deadline (us, kMicrosecondScale, &end); while (mach_absolute_time () < end) __asm__ volatile ("yield"); }
void cdb10 (uint8_t *c, uint8_t op, uint8_t byte1, uint64_t lba, uint32_t blocks)
{
  c[0] = op; c[1] = byte1; c[2] = uint8_t (lba >> 24); c[3] = uint8_t (lba >> 16); c[4] = uint8_t (lba >> 8); c[5] = uint8_t (lba);
  c[6] = 0; c[7] = uint8_t (blocks >> 8); c[8] = uint8_t (blocks); c[9] = 0;
}
}

class Y700StoreVirtio : public IOService {
  OSDeclareDefaultStructors (Y700StoreVirtio)
  IOMemoryMap *mapping = nullptr;
  uintptr_t regs = 0;
  IOBufferMemoryDescriptor *queueMemory = nullptr, *transferMemory = nullptr;
  uint64_t queuePhysical = 0, transferPhysical = 0, sectors = 0;
  uint16_t availableIndex = 0, usedIndex = 0;
  bool online = false, owned = false, flush = false;
  IOLock *lock = nullptr;
  Y700RoTransport transport;
  char partition[40];
  uint32_t r (unsigned off) const { return regGet (regs + off); }
  void w (unsigned off, uint32_t v) { regPut (regs + off, v); }
  bool reset ();
  bool configure ();
  void quiesce ();
  IOReturn request (uint32_t type, uint64_t sector, uint32_t bytes);
  static IOReturn readBlocks (void *context, uint64_t lba, uint32_t count, void *dst);
#if Y700_UFS_DATA_WRITES
  static IOReturn writeBlocks (void *context, uint64_t lba, uint32_t count, const void *src, bool fua);
  static IOReturn syncAll (void *context);
#endif
public:
  IOService *probe (IOService *provider, SInt32 *score) override;
  bool start (IOService *provider) override;
  void stop (IOService *provider) override;
  void free () override;
};
OSDefineMetaClassAndStructors (Y700StoreVirtio, IOService)

IOService *Y700StoreVirtio::probe (IOService *provider, SInt32 *score)
{
  uint32_t on = 0;
  if (!PE_parse_boot_argn ("y700-store-virtio", &on, sizeof (on)) || on != 1) return nullptr;
  uint64_t midr;
  __asm__ volatile ("mrs %0, midr_el1" : "=r" (midr));
  if (((midr >> 24) & 0xff) == 0x51) return nullptr;      // the tablet: never
  OSData *compatible = OSDynamicCast (OSData, provider->getProperty ("compatible"));
  if (!compatible || compatible->getLength () != 12 || memcmp (compatible->getBytesNoCopy (), "virtio,mmio", 12)) return nullptr;
  return IOService::probe (provider, score);
}

bool Y700StoreVirtio::reset ()
{
  w (0x70, 0);
  uint64_t deadline;
  clock_interval_to_deadline (30000, kMillisecondScale, &deadline);
  while (r (0x70)) { if (mach_absolute_time () >= deadline) return false; spinMicros (1); }
  return true;
}

bool Y700StoreVirtio::configure ()
{
  if (!reset ()) return false;
  w (0x70, 1); w (0x70, 3);
  w (0x14, 0); const uint32_t low = r (0x10);
  w (0x14, 1); const uint32_t high = r (0x10);
  if (!(high & 1)) return false;                          // VIRTIO_F_VERSION_1
#if Y700_UFS_DATA_WRITES
  if ((low & (1U << 5)) || !(low & (1U << 9))) return false;   // writable, with VIRTIO_BLK_F_FLUSH
  w (0x24, 0); w (0x20, 1U << 9); flush = true;
#else
  w (0x24, 0); w (0x20, low & (1U << 5));                 // read-only build: nothing but reads, whatever the device allows
#endif
  w (0x24, 1); w (0x20, 1);
  w (0x70, 11);
  if (!(r (0x70) & 8)) return false;
  w (0x30, 0);
  if (r (0x44) || r (0x34) < kQueueSize) return false;
  const IOOptionBits options = static_cast<IOOptionBits> (kIODirectionInOut) | static_cast<IOOptionBits> (kIOMemoryPhysicallyContiguous);
  queueMemory = IOBufferMemoryDescriptor::inTaskWithOptions (kernel_task, options, 4096, 4096);
  transferMemory = IOBufferMemoryDescriptor::inTaskWithOptions (kernel_task, options, kTransferBytes, 4096);
  if (!queueMemory || !transferMemory) return false;
  IOByteCount ql = 0, tl = 0;
  queuePhysical = queueMemory->getPhysicalSegment (0, &ql);
  transferPhysical = transferMemory->getPhysicalSegment (0, &tl);
  if (!queuePhysical || !transferPhysical || ql < 4096 || tl < kTransferBytes) return false;
  bzero (queueMemory->getBytesNoCopy (), 4096);
  *reinterpret_cast<volatile uint16_t *> (static_cast<uint8_t *> (queueMemory->getBytesNoCopy ()) + 128) = 1;   // no used-buffer interrupts
  availableIndex = usedIndex = 0;
  dmaBarrier ();
  w (0x38, kQueueSize);
  w (0x80, uint32_t (queuePhysical)); w (0x84, uint32_t (queuePhysical >> 32));
  w (0x90, uint32_t (queuePhysical + 128)); w (0x94, uint32_t ((queuePhysical + 128) >> 32));
  w (0xa0, uint32_t (queuePhysical + 256)); w (0xa4, uint32_t ((queuePhysical + 256) >> 32));
  w (0x44, 1);
  for (unsigned attempt = 0; attempt < 8 && !sectors; ++attempt) {
    const uint32_t generation = r (0xfc);
    const uint64_t lo = r (0x100), hi = r (0x104);
    if (generation == r (0xfc)) sectors = lo | (hi << 32);
  }
  if (!sectors || sectors % kSectorsPerBlock) return false;
  w (0x70, 15);
  online = (r (0x70) & 15) == 15;
  return online;
}

void Y700StoreVirtio::quiesce ()
{
  if (lock) { y700storeGone ("the virtio disk stops"); IOLockLock (lock); }   // no store command from now on; a command in flight finishes first
  online = false;                                           // and no read of the root's windows either (readBlocks checks it under the lock)
  if (owned && regs && !reset ()) { IOLog ("Y700StoreVirtio: the device did not reset; keeping its DMA memory\n"); if (lock) IOLockUnlock (lock); return; }
  owned = false;
  online = false;
  if (queueMemory) { queueMemory->release (); queueMemory = nullptr; }
  if (transferMemory) { transferMemory->release (); transferMemory = nullptr; }
  if (mapping) { mapping->release (); mapping = nullptr; }
  regs = 0;
  if (lock) IOLockUnlock (lock);                            // kept for good: the root's devices may still take it (and find the disk offline)
}

void Y700StoreVirtio::stop (IOService *provider) { quiesce (); IOService::stop (provider); }
void Y700StoreVirtio::free () { quiesce (); IOService::free (); }

// One request: type T_IN (data comes in), T_OUT (data goes out of the transfer buffer) or T_FLUSH (no data). The lock is held by the caller.
IOReturn Y700StoreVirtio::request (uint32_t type, uint64_t sector, uint32_t bytes)
{
#if !Y700_UFS_DATA_WRITES
  if (type != kVirtioBlkTIn) return kIOReturnNotWritable;  // the read-only build reads, whatever the caller asks
#endif
  if (!online || bytes > kTransferBytes || (bytes & 511) || (type == kVirtioBlkTIn && !bytes)) return kIOReturnBadArgument;
  if (bytes && (sector >= sectors || bytes / 512 > sectors - sector)) return kIOReturnBadArgument;
  uint8_t *queue = static_cast<uint8_t *> (queueMemory->getBytesNoCopy ());
  Descriptor *descriptors = reinterpret_cast<Descriptor *> (queue);
  Request *req = reinterpret_cast<Request *> (queue + 512);
  volatile uint8_t *status = queue + 528;
  *req = { type, 0, sector };
  *status = 0xff;
  descriptors[0] = { queuePhysical + 512, sizeof (Request), 1, 1 };
  if (bytes) {
    descriptors[0].next = 1;
    descriptors[1] = { transferPhysical, bytes, uint16_t (type == kVirtioBlkTIn ? 3 : 1), 2 };   // device-writable only for a read
    descriptors[2] = { queuePhysical + 528, 1, 2, 0 };
  } else {
    descriptors[0].next = 2;
    descriptors[2] = { queuePhysical + 528, 1, 2, 0 };
  }
  volatile uint16_t *available = reinterpret_cast<volatile uint16_t *> (queue + 128);
  available[2 + availableIndex % kQueueSize] = 0;
  dmaBarrier ();
  available[1] = ++availableIndex;
  dmaBarrier ();
  w (0x50, 0);
  volatile uint16_t *used = reinterpret_cast<volatile uint16_t *> (queue + 256);
  uint64_t deadline;
  clock_interval_to_deadline (30000, kMillisecondScale, &deadline);
  for (unsigned polls = 0; used[1] == usedIndex; ++polls) {
    if (mach_absolute_time () >= deadline) { reset (); online = false; return kIOReturnTimeout; }
    dmaBarrier ();
    if (polls < 50) spinMicros (2); else IOSleep (1);
  }
  dmaBarrier ();
  volatile Used *element = reinterpret_cast<volatile Used *> (queue + 260) + usedIndex % kQueueSize;
  const uint32_t written = type == kVirtioBlkTIn ? bytes + 1 : 1;
  const bool valid = used[1] == uint16_t (usedIndex + 1) && element->id == 0 && element->length >= 1 && element->length <= written && *status == 0 &&
                     (type != kVirtioBlkTIn || element->length == written);
  ++usedIndex;
  if (const uint32_t pending = r (0x60) & 3) w (0x64, pending);
  if (!valid) { reset (); online = false; return kIOReturnIOError; }
  return kIOReturnSuccess;
}

IOReturn Y700StoreVirtio::readBlocks (void *context, uint64_t lba, uint32_t count, void *dst)
{
  Y700StoreVirtio *self = static_cast<Y700StoreVirtio *> (context);
  if (!self->online || !self->transferMemory) return kIOReturnNotReady;   // stopped, or a failed request left the device's DMA uncertain
  const uint64_t blocks = self->sectors / kSectorsPerBlock;
  if (!count || lba >= blocks || count > blocks - lba || lba + count - 1 > 0xffffffffULL) return kIOReturnBadArgument;
  for (uint32_t done = 0; done < count;) {
    const uint32_t n = count - done > kTransferBytes / kBlock ? kTransferBytes / kBlock : count - done;
    uint8_t c[10];
    cdb10 (c, 0x28, 0, lba + done, n);
    y700storeGateAsUfs (2, 0x40, c, 10, n * kBlock);       // READ(10), as the UFS path sends it
    if (const IOReturn e = self->request (kVirtioBlkTIn, (lba + done) * kSectorsPerBlock, n * kBlock)) return e;
    memcpy (static_cast<uint8_t *> (dst) + uint64_t (done) * kBlock, self->transferMemory->getBytesNoCopy (), n * kBlock);
    done += n;
  }
  return kIOReturnSuccess;
}

#if Y700_UFS_DATA_WRITES
// WRITE(10) (FUA: the write, then a flush, as virtio has no FUA), checked by the gate first; at most 32 blocks.
IOReturn Y700StoreVirtio::writeBlocks (void *context, uint64_t lba, uint32_t count, const void *src, bool fua)
{
  Y700StoreVirtio *self = static_cast<Y700StoreVirtio *> (context);
  if (!self->online || !self->transferMemory) return kIOReturnNotReady;   // before the transfer buffer is touched
  const uint64_t blocks = self->sectors / kSectorsPerBlock;
  if (!count || count > kTransferBytes / kBlock || lba >= blocks || count > blocks - lba || lba + count - 1 > 0xffffffffULL) return kIOReturnBadArgument;
  uint8_t c[10];
  cdb10 (c, 0x2a, fua ? 0x08 : 0, lba, count);
  y700storeGateAsUfs (1, 0x20, c, 10, count * kBlock);
  memcpy (self->transferMemory->getBytesNoCopy (), src, size_t (count) * kBlock);
  if (const IOReturn e = self->request (kVirtioBlkTOut, lba * kSectorsPerBlock, count * kBlock)) return e;
  return fua ? syncAll (context) : kIOReturnSuccess;     // FUA: the flush goes through the gate as SYNCHRONIZE CACHE(10) too
}
IOReturn Y700StoreVirtio::syncAll (void *context)
{
  if (!static_cast<Y700StoreVirtio *> (context)->online) return kIOReturnNotReady;
  const uint8_t c[10] = { 0x35 };
  y700storeGateAsUfs (0, 0, c, 10, 0);
  return static_cast<Y700StoreVirtio *> (context)->request (kVirtioBlkTFlush, 0, 0);
}
#endif

bool Y700StoreVirtio::start (IOService *provider)
{
  if (!IOService::start (provider)) return false;
  if (!PE_parse_boot_arg_str ("y700-ufs-publish", partition, sizeof (partition)) || strcmp (partition, "macos_root")) {
    IOLog ("Y700StoreVirtio: y700-ufs-publish must be macos_root; nothing published\n");
    y700storeGone ("y700-ufs-publish is not macos_root");
    return false;
  }
  mapping = provider->mapDeviceMemoryWithIndex (0, kIOMapAnywhere | kIOMapInhibitCache);
  if (!mapping || mapping->getLength () < 0x108) return false;
  regs = static_cast<uintptr_t> (mapping->getVirtualAddress ());
  if (r (0x00) != 0x74726976 || r (0x04) != 2 || r (0x08) != 2) return false;   // "virt", version 2, block device; not ours otherwise
  owned = true;
  if (!configure () || !(lock = IOLockAlloc ())) {
    IOLog ("Y700StoreVirtio: setup failed (VIRTIO_F_VERSION_1; the write build: writable with VIRTIO_BLK_F_FLUSH)\n");
    y700storeGone ("virtio setup failed");
    return false;
  }
  transport = { "virtio LUN0 stand-in", kBlock, sectors / kSectorsPerBlock, kTransferBytes / kBlock, this, readBlocks, lock };
  IOLog ("Y700StoreVirtio: virtio disk, %llu blocks of %u bytes, flush %d\n", transport.blocks, kBlock, flush);
#if Y700_UFS_DATA_WRITES
  y700storeAttach ({ transport.name, lock, transport.blocks - 1, this, readBlocks, writeBlocks, syncAll });
#else
  y700storeAttach ({ transport.name, lock, transport.blocks - 1, this, readBlocks });
#endif
  uint8_t *scratch = static_cast<uint8_t *> (IOMallocData (32 * kBlock));
  uint64_t first = 0, last = 0;
  IOLockLock (lock);                                        // y700roFindPartition reads through the transport: the lock, as everywhere
  const bool found = scratch && y700roFindPartition (transport, partition, scratch, &first, &last);
  IOLockUnlock (lock);
  if (scratch) IOFreeData (scratch, 32 * kBlock);
  if (!found || !y700roPublish (this, transport, first, last, partition)) { y700storeGone ("macos_root not published"); return false; }
  y700storePublished ();
  return true;
}
