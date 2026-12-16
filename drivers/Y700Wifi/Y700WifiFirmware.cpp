// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task WF): the core's firmware interface (refA PianoWifi/WifiFirmware.h), in place of reference A's WifiFirmware.cpp
// (onepluspad-2pro-macos@403128f drivers/soc/wifi/WifiFirmware.cpp). Two sources, never both:
//   - the holders (the ladder's collections): compile.py checked each file of the build host's inputs/firmware/y700-wifi-20261213
//     against data/y700-wifi-board.toml [[wifi.firmware]] (the board file is the single ELF of the tablet's board-2.bin,
//     qmi-board-id=255), laid them out page-aligned in one blob, and cut the blob into Y700_WIFI_FW_PARTS holder kexts of 1 MiB
//     (Y700WifiFw0..7): the collection has no gap for 7 MiB in one kext's segment, and our collections refuse an instruction that
//     reaches another native kext, so each holder publishes its part as the IOResources property y700-wifi-fw-N (an OSData over its
//     bytes) when it starts, before this kext (its descriptor names them). open() checks every size again and hashes every image
//     once against its pin; nothing is served when one differs. An upload is then answered kIOReturnUnsupported.
//   - the upload (the desk collection, which has no room for the holders: docs/wifi-macos.md 6.5, WM's tools/wifi/y700-wifi-firmware.c):
//     reference A's receiver, unchanged in its protocol, with our pins (ERHAI_WIFI_IMAGES, from the same board file): amss20.bin in
//     order from offset 0, alone in the dictionary; the chunk that ends it carries every other member whole; offset 0 restarts an
//     unfinished upload; every member's size and sha256 checked before the set is published. PianoWifi::setProperties starts the
//     ladder's thread on the last chunk (core.patch). Stages 1-3 need no firmware: an upload is answered kIOReturnUnsupported there too.
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <string.h>
#include "ErhaiWifiBoard.h"
#include "WifiFirmware.h"
#include "WifiSha256.h"
#include "Y700WifiFwPins.h"   // generated: Y700_WIFI_FW(X) = X(core name, blob offset, size, digest), the part count and size
#include <libkern/libkern.h>

extern "C" uint32_t y700_wifi_stage(void);   // Y700WifiBoard.cpp

namespace {
struct Image {
  const char *name;
  uint64_t offset, size;
  uint8_t digest[32];
};
#define Y700_FW_ROW(nm, off, sz, ...) {nm, off, sz, __VA_ARGS__},
const Image gImages[] = {Y700_WIFI_FW(Y700_FW_ROW)};
#undef Y700_FW_ROW
const uint8_t *gPart[Y700_WIFI_FW_PARTS];
uint64_t gPartBytes[Y700_WIFI_FW_PARTS];
volatile int gChecked;   // the holders: 0 not yet, 1 every image matches its pin, -1 one does not

// The upload's members, reference A's table (amss20.bin first, the chunked one).
struct FirmwareFile {
  const char *name;
  uint32_t size;
  uint8_t digest[32];
};
constexpr FirmwareFile files[] = {ERHAI_WIFI_IMAGES};
static_assert(sizeof(files) / sizeof(files[0]) == sizeof(gImages) / sizeof(gImages[0]), "the upload's members are the holders' images");
OSDictionary *images;   // the checked upload, published once; the worker retains it across the restarts

const Image *find(const char *name)
{
  if (!name || gChecked != 1) return nullptr;
  for (const Image &i : gImages)
    if (!strcmp(i.name, name)) return &i;
  return nullptr;
}

// `length` bytes of the blob at `at`, across parts.
template <class Sink>
bool blob(uint64_t at, uint64_t length, Sink sink)
{
  while (length) {
    const uint64_t part = at / Y700_WIFI_FW_PART_BYTES, in = at % Y700_WIFI_FW_PART_BYTES;
    if (part >= Y700_WIFI_FW_PARTS || !gPart[part] || in >= gPartBytes[part]) return false;
    const uint64_t n = length < gPartBytes[part] - in ? length : gPartBytes[part] - in;
    sink(gPart[part] + in, n);
    at += n;
    length -= n;
  }
  return true;
}

// The holders' parts from IOResources, taken once (Codex review: never refreshed under a reader): their OSData are retained and kept,
// gPart/gPartBytes are written only here. The holders publish from their constructors, before this kext starts (they are its
// libraries), so the first look, from start(), sees all of them or none. Returns how many published a part.
volatile int gHolderState;   // 0 not looked yet, -1 being looked at by one thread, else 1 + the number found
unsigned holders()
{
  for (;;) {
    int state = __atomic_load_n(&gHolderState, __ATOMIC_ACQUIRE);
    if (state > 0) return unsigned(state - 1);
    int idle = 0;
    if (state == 0 && __atomic_compare_exchange_n(&gHolderState, &idle, -1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) break;
    IODelay(10);   // another thread is taking them: a few property lookups
  }
  unsigned found = 0;
  IOService *resources = IOService::getResourceService();
  for (unsigned p = 0; p < Y700_WIFI_FW_PARTS; ++p) {
    char key[24];
    snprintf(key, sizeof key, "y700-wifi-fw-%u", p);
    OSData *d = resources ? OSDynamicCast(OSData, resources->getProperty(key)) : nullptr;
    if (d) {
      d->retain();   // kept for the boot
      gPart[p] = static_cast<const uint8_t *>(d->getBytesNoCopy());
      gPartBytes[p] = d->getLength();
      ++found;
    }
  }
  __atomic_store_n(&gHolderState, int(found) + 1, __ATOMIC_RELEASE);
  return found;
}
constexpr uint32_t kChunkMax = 0x280000;   // docs/wifi-macos.md 6.5: at most 0x280000 bytes of amss20.bin per call (the 4 MiB MIG limit)

const OSData *uploaded(const char *name)
{
  auto *input = __atomic_load_n(&images, __ATOMIC_ACQUIRE);
  return input && name ? OSDynamicCast(OSData, input->getObject(name)) : nullptr;
}
}  // namespace

// 1 when this collection carries the holders (start() then starts levels 4-8 itself; an upload is refused).
extern "C" int y700_wifi_firmware_builtin(void)
{
  return holders() != 0;
}

// Reference A's receiver (WifiFirmware.cpp erhai_wifi_accept_firmware), with the two Y700 refusals first. The service serialises the
// calls (firmwareLock). Answers as docs/wifi-macos.md 6.5: Success per accepted chunk, ExclusiveAccess for the same set again, BadMedia
// for bytes that differ from a pin or from the set installed, BadArgument for a malformed call, Unsupported when no upload is wanted.
IOReturn erhai_wifi_accept_firmware(OSData *&upload, OSDictionary *input, uint64_t offset, bool *complete)
{
  *complete = false;
  if (holders()) {
    IOLog("Y700Wifi: firmware upload refused: the holder kexts serve the firmware\n");
    return kIOReturnUnsupported;
  }
  if (y700_wifi_stage() < 4) {
    IOLog("Y700Wifi: firmware upload refused: stage %u needs no firmware\n", y700_wifi_stage());
    return kIOReturnUnsupported;
  }
  if (!input) return kIOReturnBadArgument;
  auto *chunk = OSDynamicCast(OSData, input->getObject(files[0].name));
  if (!chunk || !chunk->getLength() || chunk->getLength() > kChunkMax || offset > files[0].size || chunk->getLength() > files[0].size - offset)
    return kIOReturnBadArgument;
  const bool last = offset + chunk->getLength() == files[0].size;
  const size_t count = sizeof(files) / sizeof(files[0]);
  for (size_t i = 1; last && i < count; ++i) {
    auto *data = OSDynamicCast(OSData, input->getObject(files[i].name));
    if (!data || data->getLength() != files[i].size) {
      IOLog("Y700Wifi: firmware member %s needs %u bytes, received %u\n", files[i].name, files[i].size, data ? data->getLength() : 0u);
      return kIOReturnBadArgument;
    }
  }
  if (input->getCount() != (last ? count : 1)) return kIOReturnBadArgument;

  auto *active = __atomic_load_n(&images, __ATOMIC_ACQUIRE);
  if (active) {
    auto *amss = OSDynamicCast(OSData, active->getObject(files[0].name));
    const auto *bytes = static_cast<const uint8_t *>(amss->getBytesNoCopy());
    if (memcmp(bytes + offset, chunk->getBytesNoCopy(), chunk->getLength())) return kIOReturnBadMedia;
    for (size_t i = 1; last && i < count; ++i)
      if (!active->getObject(files[i].name)->isEqualTo(input->getObject(files[i].name))) return kIOReturnBadMedia;
    return kIOReturnExclusiveAccess;
  }
  if (!offset) {
    if (upload) upload->release();
    upload = OSData::withCapacity(files[0].size);
  }
  if (!upload) return offset ? kIOReturnNotReady : kIOReturnNoMemory;
  if (offset != upload->getLength()) return kIOReturnBadArgument;
  // The final dictionary is allocated before appending, so a failed allocation leaves this final offset retryable.
  OSDictionary *assembled = last ? OSDictionary::withDictionary(input) : nullptr;
  if (last && !assembled) return kIOReturnNoMemory;
  if (!upload->appendBytes(chunk)) {
    if (assembled) assembled->release();
    return kIOReturnNoMemory;
  }
  if (!last) return kIOReturnSuccess;
  const bool installed = assembled->setObject(files[0].name, upload);
  upload->release();
  upload = nullptr;
  if (!installed) {
    assembled->release();
    return kIOReturnNoMemory;
  }
  for (const auto &f : files) {
    auto *data = OSDynamicCast(OSData, assembled->getObject(f.name));
    pianowifi::Sha256 hash{};
    uint8_t result[32];
    const bool sized = data && data->getLength() == f.size;
    if (sized) {
      pianowifi::sha256Update(hash, data->getBytesNoCopy(), f.size);
      pianowifi::sha256Final(hash, result);
    }
    const bool same = sized && pianowifi::sha256Same(result, f.digest);
    IOLog("Y700Wifi: firmware %s: %u bytes uploaded, sha256 %s\n", f.name, f.size, same ? "matches its pin" : "DIFFERS from its pin");
    if (!same) {
      assembled->release();
      return kIOReturnBadMedia;
    }
  }
  __atomic_store_n(&images, assembled, __ATOMIC_RELEASE);
  *complete = true;
  return kIOReturnSuccess;
}

// Only called when the ladder's thread could not be created after a complete upload.
void erhai_wifi_release_firmware()
{
  OSDictionary *input = __atomic_exchange_n(&images, nullptr, __ATOMIC_ACQ_REL);
  if (input) input->release();
}

int piano_wifi_firmware_open(const char **partition)
{
  if (__atomic_load_n(&images, __ATOMIC_ACQUIRE)) {
    if (partition) *partition = "upload";
    return PianoWifiFwOk;
  }
  if (partition) *partition = "kext";
  if (gChecked) return gChecked == 1 ? PianoWifiFwOk : PianoWifiFwNotFound;
  const unsigned found = holders();
  if (!found) return PianoWifiFwNotReady;   // no holders and no upload yet
  int ok = found == Y700_WIFI_FW_PARTS;
  for (unsigned p = 0; p < Y700_WIFI_FW_PARTS; ++p)
    if (!gPart[p]) IOLog("Y700Wifi: firmware part %u (IOResources y700-wifi-fw-%u) is missing: its holder kext did not start\n", p, p);
  for (const Image &i : gImages) {
    uint8_t got[32];
    pianowifi::Sha256 h{};
    const bool read = blob(i.offset, i.size, [&](const uint8_t *b, uint64_t n) { pianowifi::sha256Update(h, b, size_t(n)); });
    pianowifi::sha256Final(h, got);
    const bool same = read && pianowifi::sha256Same(got, i.digest);
    if (!same) ok = 0;
    IOLog("Y700Wifi: firmware %s: %llu bytes, sha256 %s\n", i.name, (unsigned long long)i.size,
          same ? "matches its pin" : "DIFFERS from its pin: nothing is served");
  }
  gChecked = ok ? 1 : -1;
  return ok ? PianoWifiFwOk : PianoWifiFwNotFound;
}

int piano_wifi_firmware_stat(const char *name, uint32_t *size, const char **directory)
{
  if (const OSData *d = uploaded(name)) {
    if (size) *size = d->getLength();
    if (directory) *directory = "LENOVO/elden";
    return PianoWifiFwOk;
  }
  const Image *i = find(name);
  if (!i) return PianoWifiFwNotFound;
  if (size) *size = uint32_t(i->size);
  if (directory) *directory = "LENOVO/elden";
  return PianoWifiFwOk;
}

int piano_wifi_firmware_read(const char *name, uint64_t offset, void *output, size_t length)
{
  if (const OSData *d = uploaded(name)) {
    if (offset > d->getLength() || length > d->getLength() - offset || (length && !output)) return PianoWifiFwRange;
    if (length) memcpy(output, static_cast<const uint8_t *>(d->getBytesNoCopy()) + offset, length);
    return PianoWifiFwOk;
  }
  const Image *i = find(name);
  if (!i) return PianoWifiFwNotFound;
  if (offset > i->size || length > i->size - offset || (length && !output)) return PianoWifiFwRange;
  uint8_t *to = static_cast<uint8_t *>(output);
  if (length && !blob(i->offset + offset, length, [&](const uint8_t *b, uint64_t n) { memcpy(to, b, size_t(n)); to += n; }))
    return PianoWifiFwReadError;
  return PianoWifiFwOk;
}

void piano_wifi_firmware_close() {}
