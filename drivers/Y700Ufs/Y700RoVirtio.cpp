// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task K4): the emulator's transport for the read-only block layer (Y700RoBlock.h): a read-only virtio-mmio block device of QEMU,
// read in 4096-byte blocks, so that "GPT partition -> read-only IOMedia -> APFS mounts" is proven with a test GPT image in QEMU on the very
// block layer the UFS read mode uses. Only with y700-roblock-virtio=1, only on a CPU that is not Qualcomm's (never on the tablet), only on a
// device that offers VIRTIO_BLK_F_RO (QEMU readonly=on) and VIRTIO_F_VERSION_1. The partition is y700-roblock-part=NAME.
// Ported from K1's NativeVirtioBlock (drivers/Desktop/NativeVirtioBlock.cpp: UniXNU-droidvm 854aac2 overlay/droidvm/drivers/NativeVirtioBlock,
// with K1's review changes): the virtio-mmio part only (reset, feature negotiation, one split queue of 8, capacity, one read request at a
// time, polled), its plain ldr/str register access (NativeVirtioPci.h mmioRead/mmioWrite). Changed: the only request type is
// VIRTIO_BLK_T_IN (read, 0) and is a constant; the poll spins on the counter, then sleeps (IOSleep), instead of IODelay.
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSData.h>
#include <pexpert/pexpert.h>
#include <kern/clock.h>
#include <kern/task.h>
#include "Y700RoBlock.h"

namespace {
constexpr unsigned kQueueSize = 8, kTransferBytes = 131072, kBlock = 4096, kSectorsPerBlock = kBlock / 512;
constexpr uint32_t kVirtioBlkTIn = 0;                     // the only request this transport ever makes: read
struct Descriptor { uint64_t address; uint32_t length; uint16_t flags; uint16_t next; };
struct Request { uint32_t operation; uint32_t reserved; uint64_t sector; };
struct Used { uint32_t id; uint32_t length; };
static_assert (sizeof (Descriptor) == 16 && sizeof (Request) == 16 && sizeof (Used) == 8, "VirtIO wire layout");
inline void dmaBarrier () { __asm__ volatile ("dmb osh" ::: "memory"); }
inline uint32_t regGet (uintptr_t a) { uint32_t v; __asm__ volatile ("ldr %w0, [%1]" : "=r" (v) : "r" (a) : "memory"); return v; }
inline void regPut (uintptr_t a, uint32_t v) { __asm__ volatile ("str %w0, [%1]" : : "r" (v), "r" (a) : "memory"); }
void spinMicros (unsigned us) { uint64_t end; clock_interval_to_deadline (us, kMicrosecondScale, &end); while (mach_absolute_time () < end) __asm__ volatile ("yield"); }
}

class Y700RoVirtio : public IOService {
  OSDeclareDefaultStructors (Y700RoVirtio)
  IOMemoryMap *mapping = nullptr;
  uintptr_t regs = 0;
  IOBufferMemoryDescriptor *queueMemory = nullptr, *transferMemory = nullptr;
  uint64_t queuePhysical = 0, transferPhysical = 0, sectors = 0;
  uint16_t availableIndex = 0, usedIndex = 0;
  bool online = false;
  bool owned = false;                                      // set only once the device proved to be a virtio block device: only then reset
  Y700RoTransport transport;
  char partition[40];
  uint32_t r (unsigned off) const { return regGet (regs + off); }
  void w (unsigned off, uint32_t v) { regPut (regs + off, v); }
  bool reset ();
  bool configure ();
  void quiesce ();
  IOReturn readSectors (uint64_t sector, uint32_t bytes);
  static IOReturn readBlocks (void *context, uint64_t lba, uint32_t count, void *dst);
public:
  IOService *probe (IOService *provider, SInt32 *score) override;
  bool start (IOService *provider) override;
  void stop (IOService *provider) override;
  void free () override;
};
OSDefineMetaClassAndStructors (Y700RoVirtio, IOService)

IOService *Y700RoVirtio::probe (IOService *provider, SInt32 *score)
{
  uint32_t on = 0;
  if (!PE_parse_boot_argn ("y700-roblock-virtio", &on, sizeof (on)) || on != 1) return nullptr;
  uint64_t midr;
  __asm__ volatile ("mrs %0, midr_el1" : "=r" (midr));
  if (((midr >> 24) & 0xff) == 0x51) return nullptr;      // the tablet: never
  OSData *compatible = OSDynamicCast (OSData, provider->getProperty ("compatible"));
  if (!compatible || compatible->getLength () != 12 || memcmp (compatible->getBytesNoCopy (), "virtio,mmio", 12)) return nullptr;
  return IOService::probe (provider, score);
}

bool Y700RoVirtio::reset ()
{
  w (0x70, 0);
  uint64_t deadline;
  clock_interval_to_deadline (30000, kMillisecondScale, &deadline);
  while (r (0x70)) { if (mach_absolute_time () >= deadline) return false; spinMicros (1); }
  return true;
}

bool Y700RoVirtio::configure ()
{
  if (!reset ()) return false;
  w (0x70, 1); w (0x70, 3);
  w (0x14, 0); const uint32_t low = r (0x10);
  w (0x14, 1); const uint32_t high = r (0x10);
  if (!(low & (1U << 5)) || !(high & 1)) return false;    // VIRTIO_BLK_F_RO and VIRTIO_F_VERSION_1 are required
  w (0x24, 0); w (0x20, 1U << 5); w (0x24, 1); w (0x20, 1);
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

// The device is quiet (reset, so it owns no buffer) before its DMA memory and mapping go; a device that does not reset keeps them (a leak,
// never a buffer the device could still write).
void Y700RoVirtio::quiesce ()
{
  if (owned && regs && !reset ()) { IOLog ("Y700RoVirtio: the device did not reset; keeping its DMA memory\n"); return; }
  owned = false;
  online = false;
  if (queueMemory) { queueMemory->release (); queueMemory = nullptr; }
  if (transferMemory) { transferMemory->release (); transferMemory = nullptr; }
  if (mapping) { mapping->release (); mapping = nullptr; }
  regs = 0;
}

void Y700RoVirtio::stop (IOService *provider)
{
  quiesce ();
  IOService::stop (provider);
}

void Y700RoVirtio::free ()
{
  quiesce ();
  IOService::free ();
}

IOReturn Y700RoVirtio::readSectors (uint64_t sector, uint32_t bytes)
{
  if (!online || !bytes || bytes > kTransferBytes || (bytes & 511) || sector >= sectors || bytes / 512 > sectors - sector) return kIOReturnBadArgument;
  uint8_t *queue = static_cast<uint8_t *> (queueMemory->getBytesNoCopy ());
  Descriptor *descriptors = reinterpret_cast<Descriptor *> (queue);
  Request *request = reinterpret_cast<Request *> (queue + 512);
  volatile uint8_t *status = queue + 528;
  *request = { kVirtioBlkTIn, 0, sector };
  *status = 0xff;
  descriptors[0] = { queuePhysical + 512, sizeof (Request), 1, 1 };
  descriptors[1] = { transferPhysical, bytes, 3, 2 };     // device-writable: the data comes in
  descriptors[2] = { queuePhysical + 528, 1, 2, 0 };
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
  const bool valid = used[1] == uint16_t (usedIndex + 1) && element->id == 0 && element->length == bytes + 1 && *status == 0;
  ++usedIndex;
  if (const uint32_t pending = r (0x60) & 3) w (0x64, pending);
  if (!valid) { reset (); online = false; return kIOReturnIOError; }
  return kIOReturnSuccess;
}

IOReturn Y700RoVirtio::readBlocks (void *context, uint64_t lba, uint32_t count, void *dst)
{
  Y700RoVirtio *self = static_cast<Y700RoVirtio *> (context);
  const uint64_t blocks = self->sectors / kSectorsPerBlock;
  if (!count || lba >= blocks || count > blocks - lba) return kIOReturnBadArgument;   // then no sector number below can wrap
  for (uint32_t done = 0; done < count;) {
    const uint32_t n = count - done > kTransferBytes / kBlock ? kTransferBytes / kBlock : count - done;
    if (const IOReturn e = self->readSectors ((lba + done) * kSectorsPerBlock, n * kBlock)) return e;
    memcpy (static_cast<uint8_t *> (dst) + uint64_t (done) * kBlock, self->transferMemory->getBytesNoCopy (), n * kBlock);
    done += n;
  }
  return kIOReturnSuccess;
}

bool Y700RoVirtio::start (IOService *provider)
{
  if (!IOService::start (provider)) return false;
  // A string, even "65". y700-roblock-part, or else the tablet's own y700-ufs-publish (the desktop recipe names macos_root the same way).
  if ((!PE_parse_boot_arg_str ("y700-roblock-part", partition, sizeof (partition)) || !partition[0]) &&
      (!PE_parse_boot_arg_str ("y700-ufs-publish", partition, sizeof (partition)) || !partition[0])) {
    IOLog ("Y700RoVirtio: y700-roblock-virtio=1 without y700-roblock-part=NAME; nothing published\n");
    return false;
  }
  mapping = provider->mapDeviceMemoryWithIndex (0, kIOMapAnywhere | kIOMapInhibitCache);
  if (!mapping || mapping->getLength () < 0x108) return false;
  regs = static_cast<uintptr_t> (mapping->getVirtualAddress ());
  if (r (0x00) != 0x74726976 || r (0x04) != 2 || r (0x08) != 2) return false;   // "virt", version 2, block device; not ours otherwise
  owned = true;
  if (!configure ()) { IOLog ("Y700RoVirtio: setup failed (a read-only device and VIRTIO_F_VERSION_1 are required)\n"); return false; }
  transport = { "virtio test disk", kBlock, sectors / kSectorsPerBlock, kTransferBytes / kBlock, this, readBlocks, nullptr };
  IOLog ("Y700RoVirtio: read-only virtio disk, %llu blocks of %u bytes; looking for '%s'\n", transport.blocks, kBlock, partition);
  uint8_t *scratch = static_cast<uint8_t *> (IOMallocData (32 * kBlock));
  uint64_t first = 0, last = 0;
  const bool found = scratch && y700roFindPartition (transport, partition, scratch, &first, &last);
  if (scratch) IOFreeData (scratch, 32 * kBlock);
  if (!found || !y700roPublish (this, transport, first, last, partition)) return false;
  return true;
}
