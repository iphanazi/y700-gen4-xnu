// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task K4): the read-only block layer (Y700RoBlock.h). Its IOBlockStorageDevice part is ported from K1's NativeVirtioBlock
// (drivers/Desktop/NativeVirtioBlock.cpp, itself onepluspad-2pro-macos@403128f's builder UniXNU-droidvm 854aac2
// overlay/droidvm/drivers/NativeVirtioBlock): the same overrides, write protection reported, writes refused before anything else, a short
// transfer is an error, registration after IOBSD. Changed for this port: the device is one partition of any read-only transport (reads in
// the transport's blocks through a bounce buffer), synchronize and unmap are refused too, and registration runs in a thread of its own. The
// GPT check is reference A's RootLayout.h findRootLayout (header, CRCs, bounds), as in Y700UfsRead.cpp, for any block size. SHNGROOT windows
// (Y700RoManifest.h): reference A's NativeUfsBlock (drivers/soc/ufs/NativeUfs.cpp, 512-byte sectors on 4096-byte blocks) and its reader
// RootWindowRead.h ufsReadWindow (whole transport blocks covering the request into a bounce buffer, only the bytes asked for copied out).
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/storage/IOBlockStorageDevice.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSString.h>
#include <libkern/libkern.h>
#include <kern/thread.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include <libkern/crypto/sha2.h>
#include "Y700RoBlock.h"
#include "Y700RoManifest.h"

class Y700RoBlock : public IOBlockStorageDevice {
  OSDeclareDefaultStructors (Y700RoBlock)
  Y700RoTransport transport;                       // with the transport's shared lock
  uint64_t absolute = 0, bytes = 0;                // what this device shows: transport byte offset and length
  uint32_t logical = 0;                            // its block: the transport's (a partition) or 512 (an SHNGROOT window)
  uint8_t *bounce = nullptr;
  uint32_t bounceBytes = 0;
  char product[48], info[64], plain[32];           // plain: the name alone (a window's or the partition's), for machdep.y700_roblock
public:
  bool setup (const Y700RoTransport &t, uint64_t absoluteBytes, uint64_t lengthBytes, uint32_t logicalBlock, const char *label);
  const char *transportName () const { return transport.name; }
  const char *label () const { return product; }
  const char *name () const { return plain; }
  uint64_t firstByte () const { return absolute; }
  uint64_t byteCount () const { return bytes; }
  uint32_t logicalBlock () const { return logical; }
  void free () override;
  IOReturn doEjectMedia () override { return kIOReturnUnsupported; }
  IOReturn doFormatMedia (UInt64) override { return kIOReturnNotWritable; }
  UInt32 doGetFormatCapacities (UInt64 *, UInt32) const override { return 0; }
  char *getVendorString () override { return const_cast<char *> ("Y700"); }
  char *getProductString () override { return product; }
  char *getRevisionString () override { return const_cast<char *> ("1.0"); }
  char *getAdditionalDeviceInfoString () override { return info; }
  IOReturn reportBlockSize (UInt64 *value) override { *value = logical; return kIOReturnSuccess; }
  IOReturn reportEjectability (bool *value) override { *value = false; return kIOReturnSuccess; }
  IOReturn reportMaxValidBlock (UInt64 *value) override { *value = bytes / logical - 1; return kIOReturnSuccess; }
  IOReturn reportMediaState (bool *present, bool *changed) override { *present = true; if (changed) *changed = false; return kIOReturnSuccess; }
  IOReturn reportRemovability (bool *value) override { *value = false; return kIOReturnSuccess; }
  IOReturn reportWriteProtection (bool *value) override { *value = true; return kIOReturnSuccess; }
  // Read-only: nothing to synchronize, nothing to unmap, and no write cache. Every one of them is refused.
  IOReturn doSynchronizeCache () override { return kIOReturnNotWritable; }
  IOReturn doSynchronize (UInt64, UInt64, IOOptionBits) override { return kIOReturnNotWritable; }
  IOReturn doUnmap (IOBlockStorageDeviceExtent *, UInt32, IOStorageUnmapOptions) override { return kIOReturnNotWritable; }
  IOReturn getWriteCacheState (bool *value) override { *value = false; return kIOReturnSuccess; }
  IOReturn setWriteCacheState (bool) override { return kIOReturnNotWritable; }
  IOReturn doAsyncReadWrite (IOMemoryDescriptor *, UInt64, UInt64, IOStorageAttributes *, IOStorageCompletion *) override;
};
OSDefineMetaClassAndStructors (Y700RoBlock, IOBlockStorageDevice)

bool Y700RoBlock::setup (const Y700RoTransport &t, uint64_t absoluteBytes, uint64_t lengthBytes, uint32_t logicalBlock, const char *name)
{
  const uint32_t B = t.blockBytes;
  if (!t.read || !t.lock || !B || !t.maxBlocks || t.blocks > UINT64_MAX / B) return false;
  const uint64_t total = t.blocks * B;
  // reference A RootWindowRead.h ufsWindowGeometry, for both kinds: the start on a transport block, whole logical blocks, inside the transport.
  if ((logicalBlock != 512 && logicalBlock != B) || B % logicalBlock || (absoluteBytes % B) || !lengthBytes || (lengthBytes % logicalBlock) ||
      absoluteBytes >= total || lengthBytes > total - absoluteBytes) return false;
  transport = t; absolute = absoluteBytes; bytes = lengthBytes; logical = logicalBlock;
  bounceBytes = B * t.maxBlocks;
  bounce = static_cast<uint8_t *> (IOMallocData (bounceBytes));
  snprintf (product, sizeof (product), "read-only %s", name);
  if (strlen (name) < sizeof (plain)) strlcpy (plain, name, sizeof (plain));
  else plain[0] = 0;                               // a longer name (GPT allows 36) is never cut short: not listed in machdep.y700_roblock at all
  snprintf (info, sizeof (info), "%s bytes %llu+%llu, %u-byte blocks", t.name, absoluteBytes, lengthBytes, logicalBlock);
  return bounce != nullptr;
}

void Y700RoBlock::free ()
{
  if (bounce) IOFreeData (bounce, bounceBytes);
  IOBlockStorageDevice::free ();
}

// Reference A RootWindowRead.h ufsReadWindow: each round reads the whole transport blocks that cover the rest of the request (at most a
// bounce buffer's worth) and copies out only the bytes asked for. With logical == the transport's block, skip is always 0.
IOReturn Y700RoBlock::doAsyncReadWrite (IOMemoryDescriptor *buffer, UInt64 block, UInt64 blocks, IOStorageAttributes *,
                                        IOStorageCompletion *completion)
{
  if (!buffer || !completion || !completion->action) return kIOReturnBadArgument;
  if (buffer->getDirection () != kIODirectionIn) return kIOReturnNotWritable;           // before anything else: no write reaches a transport
  const uint64_t count = bytes / logical;
  if (!blocks || block >= count || blocks > count - block || buffer->getLength () < blocks * logical) return kIOReturnBadArgument;
  const uint32_t B = transport.blockBytes;
  const uint64_t start = absolute + block * logical;                                     // inside the device, so inside the transport
  uint64_t remaining = blocks * logical, done = 0;
  IOReturn result = kIOReturnSuccess;
  IOLockLock (transport.lock);
  while (remaining) {
    const uint64_t at = start + done, lba = at / B, skip = at % B;
    uint64_t n = (skip + remaining + B - 1) / B;
    if (n > transport.maxBlocks) n = transport.maxBlocks;
    if ((result = transport.read (transport.context, lba, uint32_t (n), bounce)) != kIOReturnSuccess) break;
    uint64_t usable = n * B - skip;
    if (usable > remaining) usable = remaining;
    if (buffer->writeBytes (done, bounce + skip, usable) != usable) { result = kIOReturnIOError; break; }   // into the caller's memory
    done += usable; remaining -= usable;
  }
  IOLockUnlock (transport.lock);
  if (result == kIOReturnSuccess && remaining) result = kIOReturnIOError;                 // a short transfer is never a success
  completion->action (completion->target, completion->parameter, result, done);
  return kIOReturnSuccess;
}

// Reference A RootLayout.h rootCrc32.
static uint32_t gptCrc32 (const uint8_t *p, size_t bytes, bool header)
{
  uint32_t crc = 0xffffffffU;
  for (size_t i = 0; i < bytes; ++i) {
    crc ^= header && i >= 16 && i < 20 ? 0 : p[i];
    for (unsigned bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1)));
  }
  return ~crc;
}
static uint32_t gptLe32 (const uint8_t *p) { return uint32_t (p[0]) | (uint32_t (p[1]) << 8) | (uint32_t (p[2]) << 16) | (uint32_t (p[3]) << 24); }
static uint64_t gptLe64 (const uint8_t *p) { return uint64_t (gptLe32 (p)) | (uint64_t (gptLe32 (p + 4)) << 32); }

bool y700roFindPartition (const Y700RoTransport &t, const char *name, uint8_t *scratch, uint64_t *first, uint64_t *last)
{
  const uint32_t B = t.blockBytes;
  if (B < 512 || t.read (t.context, 1, 1, scratch) != kIOReturnSuccess) { IOLog ("Y700RoBlock: %s: GPT header read failed\n", t.name); return false; }
  const uint8_t *h = scratch;
  const uint32_t headerBytes = gptLe32 (h + 12);
  if (gptLe32 (h) != 0x20494645U || gptLe32 (h + 4) != 0x54524150U || gptLe32 (h + 8) != 0x00010000 || headerBytes < 92 || headerBytes > B ||
      gptLe32 (h + 20) || gptLe64 (h + 24) != 1 || gptCrc32 (h, headerBytes, true) != gptLe32 (h + 16)) {
    IOLog ("Y700RoBlock: %s: no valid GPT header at block 1\n", t.name); return false;
  }
  const uint64_t alternate = gptLe64 (h + 32), usableFirst = gptLe64 (h + 40), usableLast = gptLe64 (h + 48), entriesLba = gptLe64 (h + 72);
  const uint32_t entries = gptLe32 (h + 80), entryBytes = gptLe32 (h + 84), entriesCrc = gptLe32 (h + 88);
  if (entryBytes != 128 || !entries || entries > 128) { IOLog ("Y700RoBlock: %s: GPT geometry\n", t.name); return false; }
  const uint32_t blocks = (entries * 128 + B - 1) / B;            // at most 16 KiB: at most 32 blocks of 512
  // Every comparison by subtraction, so that no sum of the table's numbers can wrap: the entries lie between block 2 and the usable range,
  // the usable range ends before the backup header, and that lies on the disk.
  if (blocks > t.maxBlocks || blocks > 32 || entriesLba < 2 || entriesLba >= usableFirst || blocks > usableFirst - entriesLba ||
      usableLast < usableFirst || alternate <= usableLast || alternate >= t.blocks || alternate - usableLast <= blocks) {   // room for the backup entries too
    IOLog ("Y700RoBlock: %s: GPT geometry\n", t.name); return false;
  }
  if (t.read (t.context, entriesLba, blocks, scratch) != kIOReturnSuccess || gptCrc32 (scratch, entries * 128, false) != entriesCrc) {
    IOLog ("Y700RoBlock: %s: GPT entries unreadable or CRC wrong\n", t.name); return false;
  }
  // The requested name: printable ASCII, 1..36 characters; it is compared with the raw UTF-16 of each entry (below), never with the logged form.
  const size_t want = strlen (name);
  bool ascii = want && want <= 36;
  for (size_t k = 0; ascii && k < want; ++k) ascii = name[k] >= 0x20 && name[k] <= 0x7e;
  if (!ascii) { IOLog ("Y700RoBlock: %s: a partition name must be 1..36 printable ASCII characters\n", t.name); return false; }
  bool found = false;
  uint32_t chosen = 0;
  for (uint32_t i = 0; i < entries; ++i) {
    const uint8_t *e = scratch + i * 128;
    bool used = false;
    for (unsigned k = 0; k < 16; ++k) used |= e[k] != 0;
    if (!used) continue;
    char label[37]; unsigned n = 0;
    for (; n < 36; ++n) { const unsigned ch = e[56 + 2 * n] | (unsigned (e[57 + 2 * n]) << 8); if (!ch) break; label[n] = ch >= 32 && ch <= 126 ? char (ch) : '?'; }
    label[n] = 0;
    const uint64_t f = gptLe64 (e + 32), l = gptLe64 (e + 40);
    bool match = true;                                          // exact: each requested character as UTF-16, then zeros to the end
    for (unsigned k = 0; k < 36 && match; ++k) {
      const unsigned ch = e[56 + 2 * k] | (unsigned (e[57 + 2 * k]) << 8);
      match = ch == (k < want ? unsigned (uint8_t (name[k])) : 0U);
    }
    IOLog ("Y700RoBlock: %s: GPT entry %u '%s' blocks %llu..%llu%s\n", t.name, i + 1, label, f, l, match ? " <- this one" : "");
    if (match) IOLog ("Y700RoBlock: %s: picked entry %u, start %llu, size %llu blocks of %u, name '%s'\n", t.name, i + 1, f, l >= f ? l - f + 1 : 0, B, label);
    if (!match) continue;
    if (found) { IOLog ("Y700RoBlock: %s: two partitions named '%s'\n", t.name, name); return false; }
    if (f < usableFirst || l < f || l > usableLast) { IOLog ("Y700RoBlock: %s: '%s' outside the usable range\n", t.name, name); return false; }
    *first = f; *last = l; found = true; chosen = i;
  }
  if (!found) { IOLog ("Y700RoBlock: %s: no partition named '%s'\n", t.name, name); return false; }
  // The chosen partition must not overlap any other used entry: through it nothing of another partition may be read.
  for (uint32_t i = 0; i < entries; ++i) {
    const uint8_t *e = scratch + i * 128;
    bool used = false;
    for (unsigned k = 0; k < 16; ++k) used |= e[k] != 0;
    if (!used || i == chosen) continue;
    const uint64_t f = gptLe64 (e + 32), l = gptLe64 (e + 40);
    if (f <= *last && *first <= l) { IOLog ("Y700RoBlock: %s: '%s' overlaps GPT entry %u\n", t.name, name, i + 1); return false; }
  }
  return true;
}

// machdep.y700_roblock (read-only): each registered device's name and the BSD name of its IOMedia, "SystemOS disk0 OS disk2", so that
// process 1 (init-rdisk-mib=) finds a window by its name and not by the order of the BSD names: on the tablet APFS attached SystemOS's
// container as disk1 before OS registered (2026-12-13). Only names of letters, digits, . _ - and whole entries go in. Filled in at run
// time, not by SYSCTL_OID's static initializer, whose parent and handler are signed pointers on arm64e: ported from
// UniXNU-native@2438556:package/PianoWifi/PianoWifi.cpp (registerPhySysctls). Registered once, by the first y700roPublish, never removed.
SYSCTL_DECL (_machdep);
static char gNames[192];
static IOLock *gNamesLock;
static struct sysctl_oid gNamesOid;
static volatile SInt32 gNamesState;                // 0 not yet, 1 being registered, 2 ready, 3 failed (no lock)

static int namesSysctl (struct sysctl_oid *, void *, int, struct sysctl_req *req)
{
  if (req->newptr) return EPERM;                   // CTLFLAG_RD already refuses a new value; this is the second lock
  char line[sizeof (gNames)];
  IOLockLock (gNamesLock);
  memcpy (line, gNames, sizeof (line));
  IOLockUnlock (gNamesLock);
  line[sizeof (line) - 1] = 0;
  return SYSCTL_OUT (req, line, strlen (line) + 1);
}

static bool namesReady ()
{
  if (OSCompareAndSwap (0, 1, &gNamesState)) {
    if (!(gNamesLock = IOLockAlloc ())) { __atomic_store_n (&gNamesState, 3, __ATOMIC_RELEASE); return false; }
    gNamesOid.oid_parent = &sysctl__machdep_children;
    gNamesOid.oid_number = OID_AUTO;
    gNamesOid.oid_kind = int (CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED | CTLFLAG_OID2);
    gNamesOid.oid_arg1 = nullptr;
    gNamesOid.oid_arg2 = 0;
    gNamesOid.oid_name = "y700_roblock";
    gNamesOid.oid_handler = namesSysctl;
    gNamesOid.oid_fmt = "A";
    gNamesOid.oid_descr = "Y700RoBlock's read-only devices: name and BSD name, in the order registered";
    gNamesOid.oid_version = SYSCTL_OID_VERSION;
    gNamesOid.oid_refcnt = 0;
    sysctl_register_oid (&gNamesOid);
    __atomic_store_n (&gNamesState, 2, __ATOMIC_RELEASE);        // the lock and the oid are set before anyone sees 2
  }
  SInt32 state;
  while ((state = __atomic_load_n (&gNamesState, __ATOMIC_ACQUIRE)) == 1) IOSleep (1);
  return state == 2;
}

static bool plainWord (const char *w, size_t max)
{
  size_t n = 0;
  for (; w[n] && n < max; ++n)
    if (!((w[n] >= 'A' && w[n] <= 'Z') || (w[n] >= 'a' && w[n] <= 'z') || (w[n] >= '0' && w[n] <= '9') || w[n] == '.' || w[n] == '_' || w[n] == '-')) return false;
  return n && n < max;
}

static void namesAdd (const char *name, const char *bsd)
{
  if (!namesReady () || !plainWord (name, 32) || strncmp (bsd, "disk", 4) || !plainWord (bsd, 16)) return;
  IOLockLock (gNamesLock);
  const size_t used = strlen (gNames), need = (used ? 1 : 0) + strlen (name) + 1 + strlen (bsd);
  if (used + need < sizeof (gNames)) snprintf (gNames + used, sizeof (gNames) - used, "%s%s %s", used ? " " : "", name, bsd);
  IOLockUnlock (gNamesLock);
}

// After IOBSD: register the devices in their order, then report the BSD name of each IOMedia that IOStorageFamily makes (for the log and tests).
struct PublishJob { unsigned count; Y700RoBlock *device[4]; };

static void bsdNameOf (Y700RoBlock *device, char *bsd, size_t size)
{
  bsd[0] = 0;
  for (unsigned tries = 0; tries < 200 && !bsd[0]; ++tries) {                // up to about 20 s; every registry object held while used
    IORegistryEntry *driver = device->copyChildEntry (gIOServicePlane);
    IORegistryEntry *media = driver ? driver->copyChildEntry (gIOServicePlane) : nullptr;
    OSObject *property = media ? media->copyProperty ("BSD Name") : nullptr;
    if (OSString *name = OSDynamicCast (OSString, property)) strlcpy (bsd, name->getCStringNoCopy (), size);
    if (property) property->release ();
    if (media) media->release ();
    if (driver) driver->release ();
    if (!bsd[0]) IOSleep (100);
  }
}

static void publishThread (void *argument, wait_result_t)
{
  PublishJob *job = static_cast<PublishJob *> (argument);
  if (OSDictionary *matching = IOService::resourceMatching ("IOBSD")) {
    if (IOService *resources = IOService::waitForMatchingService (matching)) resources->release ();
    matching->release ();
  }
  for (unsigned i = 0; i < job->count; ++i) {
    Y700RoBlock *device = job->device[i];
    device->registerService ();
    char bsd[32];
    bsdNameOf (device, bsd, sizeof (bsd));
    if (bsd[0]) namesAdd (device->name (), bsd);
    IOLog ("Y700RoBlock: %s: %s, bytes %llu+%llu in %u-byte blocks, registered, IOMedia %s\n", device->transportName (), device->label (),
           device->firstByte (), device->byteCount (), device->logicalBlock (), bsd[0] ? bsd : "(no BSD name yet)");
    device->release ();
  }
  IOFree (job, sizeof (*job));
  thread_terminate (current_thread ());
}

static void sha256Of (const uint8_t *data, size_t length, uint8_t out[32])
{
  SHA256_CTX context;
  SHA256_Init (&context);
  SHA256_Update (&context, data, length);
  SHA256_Final (out, &context);
}

bool y700roPublish (IOService *provider, const Y700RoTransport &given, uint64_t first, uint64_t last, const char *partition)
{
  const uint32_t B = given.blockBytes;
  if (!given.read || B < 512 || B > 65536 || (B & (B - 1)) || last < first || last >= given.blocks) return false;
  const uint32_t headBlocks = B >= 4096 ? 1 : 4096 / B, headBytes = headBlocks * B;   // the first 4 KiB, in whole transport blocks
  if (given.maxBlocks < headBlocks || last - first + 1 < headBlocks) return false;
  Y700RoTransport t = given;
  const bool ownLock = !t.lock;                                         // allocated here: freed again if nothing is published
  if (!t.lock && !(t.lock = IOLockAlloc ())) return false;                // one lock for every device of this transport, kept for good
  const uint64_t partFirst = first * t.blockBytes, partBytes = (last - first + 1) * t.blockBytes;
  PublishJob *job = static_cast<PublishJob *> (IOMalloc (sizeof (PublishJob)));
  if (!job) { if (ownLock) IOLockFree (t.lock); return false; }
  *job = PublishJob {};
  // The partition's first 4 KiB: an SHNGROOT manifest?
  uint8_t *head = static_cast<uint8_t *> (IOMallocData (headBytes));
  y700ro::RootManifest manifest;
  bool root = false, ok = head != nullptr;
  if (ok) {
    IOLockLock (t.lock);
    ok = t.read (t.context, first, headBlocks, head) == kIOReturnSuccess;
    IOLockUnlock (t.lock);
  }
  if (ok && y700ro::isRootManifest (head)) {
    const char *why = y700ro::parseRootManifest (head, partBytes, sha256Of, &manifest);
    if (why) { IOLog ("Y700RoBlock: %s: '%s' has an SHNGROOT manifest that is refused: %s; nothing published\n", t.name, partition, why); ok = false; }
    else root = true;
  }
  if (head) IOFreeData (head, headBytes);
  if (ok) {
    const unsigned n = root ? manifest.windows : 1;
    for (unsigned k = 0; k < n && ok; ++k) {
      Y700RoBlock *device = OSTypeAlloc (Y700RoBlock);
      const y700ro::RootWindow *w = root ? &manifest.window[manifest.order[k]] : nullptr;
      ok = device && device->init (nullptr) &&
           (root ? device->setup (t, partFirst + w->offset, w->size, 512, w->name) : device->setup (t, partFirst, partBytes, t.blockBytes, partition)) &&
           device->attach (provider);
      if (ok) {
        job->device[job->count++] = device;                              // the job's reference
        if (root) IOLog ("Y700RoBlock: %s: '%s' SHNGROOT window %u of %u '%s', offset %llu, %llu bytes (%llu MiB), 512-byte blocks\n", t.name, partition,
                         k + 1, n, w->name, w->offset, w->size, w->size >> 20);
      } else if (device) {
        device->release ();
      }
    }
  }
  thread_t thread = nullptr;
  const unsigned published = job->count;                                // the thread owns the job (and frees it) from its start on
  if (ok && kernel_thread_start (publishThread, job, &thread) == KERN_SUCCESS) {
    thread_deallocate (thread);
    IOLog ("Y700RoBlock: %s: '%s' (blocks %llu..%llu, %llu MiB): %u read-only device(s) will be registered once IOBSD is up\n", t.name, partition,
           first, last, partBytes >> 20, published);
    return true;
  }
  for (unsigned i = 0; i < job->count; ++i) { job->device[i]->detach (provider); job->device[i]->release (); }
  IOFree (job, sizeof (*job));
  if (ownLock) IOLockFree (t.lock);                                      // no device holds it
  IOLog ("Y700RoBlock: %s: '%s': nothing published\n", t.name, partition);
  return false;
}
