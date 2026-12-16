// SPDX-License-Identifier: BSD-2-Clause-Patent
// Task WF host test (tests/wifi.sh): drivers/Y700Wifi/Y700WifiFirmware.cpp, the firmware receiver of the desk collection (WM's upload
// contract, docs/wifi-macos.md 6.5) and the holders' path, against made-up firmware (three members, pinned by size and sha256) and the
// stubs in tests/wifi_fw_stub. Nothing of the real firmware is used.
#include <cassert>
#include <cstdlib>
#include "stub.h"
#include "WifiSha256.h"
int gStubLive;
static IOService gResources;
IOService *IOService::getResourceService() { return &gResources; }
static uint32_t gStage = 6;
extern "C" uint32_t y700_wifi_stage(void) { return gStage; }
// The made-up members: A (chunked, 0x600010 bytes: three chunks of 0x280000 at most), B and C.
static std::vector<uint8_t> gA(0x600010), gB(4097), gC(10);
static uint8_t gDa[32], gDb[32], gDc[32];
static struct Init { Init() {
  for (size_t i = 0; i < gA.size(); ++i) gA[i] = uint8_t(i * 7 + 3);
  for (size_t i = 0; i < gB.size(); ++i) gB[i] = uint8_t(i ^ 0x5a);
  for (size_t i = 0; i < gC.size(); ++i) gC[i] = uint8_t(100 + i);
  auto dg = [](const std::vector<uint8_t> &v, uint8_t *d) { pianowifi::Sha256 h{}; pianowifi::sha256Update(h, v.data(), v.size()); pianowifi::sha256Final(h, d); };
  dg(gA, gDa); dg(gB, gDb); dg(gC, gDc);
} } gInit;
#define DG(d) {d[0],d[1],d[2],d[3],d[4],d[5],d[6],d[7],d[8],d[9],d[10],d[11],d[12],d[13],d[14],d[15],d[16],d[17],d[18],d[19],d[20],d[21],d[22],d[23],d[24],d[25],d[26],d[27],d[28],d[29],d[30],d[31]}
#define ERHAI_WIFI_IMAGES {"a.bin", 0x600010, DG(gDa)}, {"b.elf", 4097, DG(gDb)}, {"c.cfg", 10, DG(gDc)},
#define Y700_WIFI_FW_PARTS 8
#define Y700_WIFI_FW_PART_BYTES 0x100000ull
#define Y700_WIFI_FW(X) X("a.bin", 0, 0x600010, DG(gDa)) X("b.elf", 0x601000, 4097, DG(gDb)) X("c.cfg", 0x603000, 10, DG(gDc))
#define constexpr const   // the made-up pins are computed at start-up, not at compile time
#include "Y700WifiFirmware.cpp"
#undef constexpr

static int fails;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++fails; } } while (0)
static OSData *slice(const std::vector<uint8_t> &v, size_t at, size_t n) { return OSData::withBytes(v.data() + at, uint32_t(n)); }
static IOReturn send(OSData *&upload, size_t at, size_t n, bool others, bool *complete, const char *extra = nullptr, OSData *bOverride = nullptr)
{
  OSDictionary *d = OSDictionary::withCapacity(4);
  OSData *a = slice(gA, at, n); d->setObject("a.bin", a); a->release();
  if (others) {
    OSData *b = bOverride ? bOverride : slice(gB, 0, gB.size()); d->setObject("b.elf", b); if (!bOverride) b->release();
    OSData *c = slice(gC, 0, gC.size()); d->setObject("c.cfg", c); c->release();
  }
  if (extra) { OSData *x = OSData::withBytes("x", 1); d->setObject(extra, x); x->release(); }
  const IOReturn r = erhai_wifi_accept_firmware(upload, d, at, complete);
  d->release();
  return r;
}
static IOReturn whole(OSData *&upload, bool *complete, OSData *bOverride = nullptr)
{
  IOReturn r = kIOReturnSuccess;
  for (size_t at = 0; at < gA.size() && r == kIOReturnSuccess;) {
    const size_t n = gA.size() - at < kChunkMax ? gA.size() - at : kChunkMax;
    r = send(upload, at, n, at + n == gA.size(), complete, nullptr, bOverride);
    at += n;
  }
  return r;
}

// The holders' build: eight parts in IOResources (blob layout of Y700_WIFI_FW); `flip` damages one byte of member C.
static int holdersCase(bool flip)
{
  std::vector<uint8_t> blob(0x700000);
  memcpy(blob.data(), gA.data(), gA.size()); memcpy(blob.data() + 0x601000, gB.data(), gB.size()); memcpy(blob.data() + 0x603000, gC.data(), gC.size());
  if (flip) blob[0x603004] ^= 0x80;
  for (unsigned p = 0; p < 8; ++p) {
    char key[24]; snprintf(key, sizeof key, "y700-wifi-fw-%u", p);
    const size_t at = size_t(p) * 0x100000, n = at < blob.size() ? (blob.size() - at < 0x100000 ? blob.size() - at : 0x100000) : 0;
    gResources.props[key] = n ? OSData::withBytes(blob.data() + at, uint32_t(n)) : OSData::withBytes("", 0);
  }
  OSData *upload = nullptr; bool complete = true;
  CHECK(y700_wifi_firmware_builtin() == 1);
  CHECK(send(upload, 0, kChunkMax, false, &complete) == kIOReturnUnsupported && !complete && !upload);
  const char *part = nullptr;
  if (flip) {
    CHECK(piano_wifi_firmware_open(&part) == PianoWifiFwNotFound);
    uint32_t size = 0; CHECK(piano_wifi_firmware_stat("c.cfg", &size, nullptr) == PianoWifiFwNotFound);
  } else {
    CHECK(piano_wifi_firmware_open(&part) == PianoWifiFwOk && !strcmp(part, "kext"));
    std::vector<uint8_t> got(gB.size());
    CHECK(piano_wifi_firmware_read("b.elf", 0, got.data(), got.size()) == PianoWifiFwOk && got == gB);
  }
  std::printf("wifi_fw_host holders%s: %s (%d failure(s))\n", flip ? " (one byte damaged)" : "", fails ? "FAILED" : "all passed", fails);
  return fails ? 1 : 0;
}

int main(int argc, char **argv)
{
  if (argc > 1) return holdersCase(!strcmp(argv[1], "holders-bad"));
  OSData *upload = nullptr;
  bool complete = true;
  // No holders: start() leaves levels 4-8 to the upload; open() is not ready until the set is complete.
  CHECK(y700_wifi_firmware_builtin() == 0);
  CHECK(piano_wifi_firmware_open(nullptr) == PianoWifiFwNotReady);
  // Below stage 4 an upload is not wanted.
  gStage = 3;
  CHECK(send(upload, 0, kChunkMax, false, &complete) == kIOReturnUnsupported && !complete && !upload);
  gStage = 6;
  // Malformed calls.
  CHECK(kChunkMax == 0x280000);                                                                        // the contract's limit itself
  CHECK(send(upload, 0, 0x280001, false, &complete) == kIOReturnBadArgument);                         // a chunk above 0x280000
  CHECK(send(upload, 0, kChunkMax, false, &complete, "b.elf") == kIOReturnBadArgument);              // not alone in a middle chunk
  CHECK(send(upload, kChunkMax, kChunkMax, false, &complete) == kIOReturnNotReady);                  // no upload begun at offset 0
  CHECK(send(upload, 0, kChunkMax, false, &complete) == kIOReturnSuccess && !complete);
  CHECK(send(upload, 2 * kChunkMax, 16, false, &complete) == kIOReturnBadArgument);                  // a gap
  CHECK(send(upload, 0, kChunkMax, false, &complete) == kIOReturnSuccess && !complete);              // offset 0 restarts
  CHECK(upload && upload->getLength() == kChunkMax);
  CHECK(send(upload, kChunkMax, kChunkMax, false, &complete) == kIOReturnSuccess && !complete);
  const size_t rest = gA.size() - 2 * kChunkMax;
  CHECK(send(upload, 2 * kChunkMax, rest, false, &complete) == kIOReturnBadArgument);                // the last chunk without the others
  CHECK(send(upload, 2 * kChunkMax, rest, true, &complete, "d.bin") == kIOReturnBadArgument);        // one member too many
  // A member that differs from its pin: refused as bad media, nothing published, the upload must start again.
  std::vector<uint8_t> badB = gB; badB[100] ^= 1;
  OSData *bad = OSData::withBytes(badB.data(), uint32_t(badB.size()));
  CHECK(send(upload, 2 * kChunkMax, rest, true, &complete, nullptr, bad) == kIOReturnBadMedia && !complete);
  CHECK(piano_wifi_firmware_open(nullptr) == PianoWifiFwNotReady && !upload);
  // The whole set: complete only on the last chunk; then served by name, byte for byte.
  CHECK(whole(upload, &complete) == kIOReturnSuccess && complete);
  const char *part = nullptr;
  CHECK(piano_wifi_firmware_open(&part) == PianoWifiFwOk && !strcmp(part, "upload"));
  uint32_t size = 0; const char *dir = nullptr;
  CHECK(piano_wifi_firmware_stat("b.elf", &size, &dir) == PianoWifiFwOk && size == 4097);
  std::vector<uint8_t> got(gA.size());
  CHECK(piano_wifi_firmware_read("a.bin", 0, got.data(), got.size()) == PianoWifiFwOk && got == gA);
  CHECK(piano_wifi_firmware_read("a.bin", gA.size() - 4, got.data(), 5) == PianoWifiFwRange);
  CHECK(piano_wifi_firmware_stat("nope", &size, &dir) == PianoWifiFwNotFound);
  // Again: the same set is ExclusiveAccess (the uploader stops with success); a different byte is BadMedia.
  CHECK(whole(upload, &complete) == kIOReturnExclusiveAccess && !complete);
  CHECK(send(upload, 2 * kChunkMax, rest, true, &complete, nullptr, bad) == kIOReturnBadMedia && !complete);   // the last chunk, B differs
  std::vector<uint8_t> badA = gA; badA[5] ^= 1; std::swap(gA, badA);
  CHECK(send(upload, 0, kChunkMax, false, &complete) == kIOReturnBadMedia);   // a chunk of A that differs from the set installed
  std::swap(gA, badA);
  bad->release();
  std::printf("wifi_fw_host: %s (%d failure(s)); upload path: chunks, restart, gap, size limit, pins, exclusive, bad media\n", fails ? "FAILED" : "all passed", fails);
  return fails ? 1 : 0;
}
