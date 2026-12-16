// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task W1, docs/w1-ufs-data.md 1.3): where the store may write, as constants, and the pure check that LUN 0's GPT (both copies), the boot
// argument y700-ufs-data=GUID,FIRST,LAST and READ CAPACITY all agree with them. Pure functions: tests/gpt_test.cpp runs them on the build machine.
// Facts behind the constants: desk7v's GPT log (tablet-logs/desk7v-usb-live.txt:92-112: usable 6..123871226, backup header 123871231, 32 entries
// of 128 bytes at LBA 2, entries 17 and 18), docs/tablet-desktop.md:113,222 and docs/root-disk.md:99 (backup entries at 123871227), the
// coordinator's brief (disk GUID, the unique GUIDs of entries 17 and 18), the desk-6 seed's DBRDISK1 header (25,769,803,776 bytes: 6,291,456 pages,
// so 1 + 192 + 6,291,456 window blocks, reference A PersistOverlay.h:71-74 windowBlocks). The GPT header checks follow reference A RootLayout.h
// (onepluspad-2pro-macos@403128f:drivers/soc/ufs/RootLayout.h:80-150) and K4's Y700UfsRead.cpp; the backup checks are ours.
#ifndef Y700_UFS_DATA_PLACE_H
#define Y700_UFS_DATA_PLACE_H
#include <stdint.h>

namespace y700ufs {

constexpr uint64_t kLun0LastLba = 123871231;              // READ CAPACITY: 123,871,232 blocks of 4096 bytes
constexpr uint64_t kGptUsableFirst = 6, kGptUsableLast = 123871226;
constexpr uint64_t kGptPrimaryEntries = 2, kGptBackupEntries = 123871227, kGptBackupHeader = 123871231;
constexpr uint32_t kGptEntryCount = 32, kGptEntryBytes = 128;
constexpr uint64_t kRootFirst = 10168320, kRootLast = 22751231;      // entry 17 macos_root
constexpr uint64_t kDataFirst = 22751232, kDataLast = 123871226;     // entry 18 macos_data
constexpr unsigned kRootIndex = 16, kDataIndex = 17;                 // entries 17 and 18, zero-based
constexpr uint64_t kStoreBitmapBlocks = 192, kStorePages = 6291456;
constexpr uint64_t kStoreWindowBlocks = 1 + kStoreBitmapBlocks + kStorePages;   // 6,291,649: LBA 22,751,232..29,042,880
constexpr uint64_t kWtestBlocks = 256;                               // T1: LBA 22,751,232..22,751,487
constexpr uint32_t kMaxWriteBlocks = 32;                             // per WRITE(10): K4's 128 KiB data area
static const char kDiskGuid[] = "74CB5D8F-E2DC-C4F9-3A97-F32FE53ADFAA";
static const char kRootGuid[] = "168CE3E6-0BE3-40A6-8AA2-12094E07DD35";
static const char kDataGuid[] = "0DAA0B20-CF3C-4661-B2D8-AD6C53337EC8";
static const char kApfsType[] = "7C3457EF-0000-11AA-AA11-00306543ECAC";

static inline uint32_t placeLe32 (const uint8_t *p) { return uint32_t (p[0]) | (uint32_t (p[1]) << 8) | (uint32_t (p[2]) << 16) | (uint32_t (p[3]) << 24); }
static inline uint64_t placeLe64 (const uint8_t *p) { return uint64_t (placeLe32 (p)) | (uint64_t (placeLe32 (p + 4)) << 32); }

// zlib's CRC-32; header=true zeroes bytes 16..19 (the header's own CRC field), as reference A RootLayout.h rootCrc32.
static inline uint32_t placeCrc32 (const uint8_t *p, uint64_t bytes, bool header = false)
{
  uint32_t crc = 0xffffffffU;
  for (uint64_t i = 0; i < bytes; ++i) {
    crc ^= header && i >= 16 && i < 20 ? 0 : p[i];
    for (unsigned bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1)));
  }
  return ~crc;
}

// "XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX" (either case) to the 16 bytes a GPT stores (the first three fields little endian). false: malformed.
static inline bool guidBytes (const char *s, uint8_t out[16])
{
  uint8_t raw[16]; unsigned n = 0;
  for (unsigned i = 0; i < 36; ++i) {
    const char c = s[i];
    if (i == 8 || i == 13 || i == 18 || i == 23) { if (c != '-') return false; continue; }
    unsigned v;
    if (c >= '0' && c <= '9') v = unsigned (c - '0'); else if (c >= 'a' && c <= 'f') v = unsigned (c - 'a' + 10);
    else if (c >= 'A' && c <= 'F') v = unsigned (c - 'A' + 10); else return false;
    if (n & 1) raw[n / 2] = uint8_t (raw[n / 2] | v); else raw[n / 2] = uint8_t (v << 4);
    ++n;
  }
  if (s[36] != 0 && s[36] != ',') return false;
  const uint8_t order[16] = { 3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15 };
  for (unsigned i = 0; i < 16; ++i) out[i] = raw[order[i]];
  return true;
}
static inline bool sameBytes (const uint8_t *a, const uint8_t *b, unsigned n) { unsigned d = 0; for (unsigned i = 0; i < n; ++i) d |= unsigned (a[i] ^ b[i]); return !d; }
static inline bool sameGuid (const uint8_t *at, const char *text) { uint8_t g[16]; return guidBytes (text, g) && sameBytes (at, g, 16); }

// y700-ufs-data=GUID,FIRST,LAST: exactly a 36-character GUID, a comma, 1..10 decimal digits without a leading zero, a comma, the same, nothing else; and the
// three must be macos_data's constants. Returns nullptr when they are.
static inline const char *checkDataArg (const char *s)
{
  if (!s) return "y700-ufs-data not given";
  uint8_t g[16], want[16];
  if (!guidBytes (s, g) || s[36] != ',') return "y700-ufs-data: not GUID,FIRST,LAST";
  uint64_t v[2] = { 0, 0 };
  const char *p = s + 37;
  for (unsigned k = 0; k < 2; ++k) {
    unsigned digits = 0;
    if (p[0] == '0') return "y700-ufs-data: a leading zero";
    for (; *p >= '0' && *p <= '9'; ++p, ++digits) { if (digits == 10) return "y700-ufs-data: a number too long"; v[k] = v[k] * 10 + uint64_t (*p - '0'); }
    if (!digits) return "y700-ufs-data: not GUID,FIRST,LAST";
    if (k == 0) { if (*p != ',') return "y700-ufs-data: not GUID,FIRST,LAST"; ++p; }
  }
  if (*p) return "y700-ufs-data: trailing characters";
  if (!guidBytes (kDataGuid, want) || !sameBytes (g, want, 16)) return "y700-ufs-data: GUID is not macos_data's";
  if (v[0] != kDataFirst || v[1] != kDataLast) return "y700-ufs-data: range is not macos_data's";
  return nullptr;
}

// One GPT header (a 4096-byte block). isBackup: the copy at the end. Returns nullptr when it is the expected header of its kind.
static inline const char *checkGptHeader (const uint8_t *h, bool isBackup, uint8_t diskGuid[16], uint32_t *entriesCrc)
{
  if (placeLe32 (h) != 0x20494645U || placeLe32 (h + 4) != 0x54524150U) return isBackup ? "backup GPT: no signature" : "GPT: no signature";
  const uint32_t headerBytes = placeLe32 (h + 12);
  if (placeLe32 (h + 8) != 0x00010000 || headerBytes != 92 || placeLe32 (h + 20)) return isBackup ? "backup GPT: revision/size (not 92 bytes)" : "GPT: revision/size (not 92 bytes)";
  if (placeCrc32 (h, headerBytes, true) != placeLe32 (h + 16)) return isBackup ? "backup GPT: header CRC" : "GPT: header CRC";
  for (uint32_t i = headerBytes; i < 4096; ++i) if (h[i]) return isBackup ? "backup GPT: nonzero bytes after the header" : "GPT: nonzero bytes after the header";
  const uint64_t my = placeLe64 (h + 24), other = placeLe64 (h + 32), entries = placeLe64 (h + 72);
  if (my != (isBackup ? kGptBackupHeader : 1) || other != (isBackup ? 1 : kGptBackupHeader)) return isBackup ? "backup GPT: my/alternate LBA" : "GPT: my/alternate LBA";
  if (placeLe64 (h + 40) != kGptUsableFirst || placeLe64 (h + 48) != kGptUsableLast) return isBackup ? "backup GPT: usable range" : "GPT: usable range";
  if (entries != (isBackup ? kGptBackupEntries : kGptPrimaryEntries)) return isBackup ? "backup GPT: entry array LBA" : "GPT: entry array LBA";
  if (placeLe32 (h + 80) != kGptEntryCount || placeLe32 (h + 84) != kGptEntryBytes) return isBackup ? "backup GPT: entry count/size" : "GPT: entry count/size";
  if (!sameGuid (h + 56, kDiskGuid)) return isBackup ? "backup GPT: disk GUID" : "GPT: disk GUID";
  for (unsigned i = 0; i < 16; ++i) diskGuid[i] = h[56 + i];
  *entriesCrc = placeLe32 (h + 88);
  return nullptr;
}

// The whole check (docs/w1-ufs-data.md 1.3 step 1, (a), (c), (d)): READ CAPACITY's last LBA, the primary header (LBA 1) and its entry block (LBA 2),
// the backup header (kGptBackupHeader) and its entry block (kGptBackupEntries). Every used entry well formed; exactly one entry named macos_data,
// it is entry 18 with the APFS type, macos_data's unique GUID, range and no attribute bits, overlapping no other entry; entry 17 is macos_root as
// built in and wholly below it. The backup layout lies between the usable range and the end. nullptr: everything agrees.
static inline const char *checkDataPartition (uint64_t lastLba, const uint8_t *primary, const uint8_t *primaryEntries, const uint8_t *backup,
                                              const uint8_t *backupEntries)
{
  if (lastLba != kLun0LastLba) return "READ CAPACITY: LUN 0 is not 123,871,232 blocks";
  static_assert (kGptEntryCount * kGptEntryBytes == 4096, "one entry block");
  static_assert (kGptPrimaryEntries + 1 <= kGptUsableFirst && kGptUsableLast < kGptBackupEntries && kGptBackupEntries < kGptBackupHeader &&
                 kGptBackupHeader == kLun0LastLba, "GPT layout");
  uint8_t g1[16], g2[16]; uint32_t c1 = 0, c2 = 0;
  if (const char *why = checkGptHeader (primary, false, g1, &c1)) return why;
  if (const char *why = checkGptHeader (backup, true, g2, &c2)) return why;
  if (!sameBytes (g1, g2, 16) || c1 != c2) return "backup GPT: disk GUID or entries CRC differs from the primary";
  if (placeCrc32 (primaryEntries, 4096) != c1) return "GPT: entries CRC";
  if (placeCrc32 (backupEntries, 4096) != c2) return "backup GPT: entries CRC";
  if (!sameBytes (primaryEntries, backupEntries, 4096)) return "backup GPT: entries differ from the primary";
  unsigned dataNamed = 0;
  for (unsigned i = 0; i < kGptEntryCount; ++i) {
    const uint8_t *e = primaryEntries + i * kGptEntryBytes;
    bool used = false;
    for (unsigned k = 0; k < 16; ++k) used |= e[k] != 0;
    if (!used) continue;
    const uint64_t f = placeLe64 (e + 32), l = placeLe64 (e + 40);
    if (f < kGptUsableFirst || l < f || l > kGptUsableLast) return "GPT: a used entry outside the usable range or malformed";
    bool isData = true;                                       // the name, raw UTF-16, exactly "macos_data" and zeros after it
    const char name[] = "macos_data";
    for (unsigned k = 0; k < 36; ++k) {
      const unsigned ch = e[56 + 2 * k] | (unsigned (e[57 + 2 * k]) << 8);
      isData &= ch == (k < sizeof (name) - 1 ? unsigned (uint8_t (name[k])) : 0U);
    }
    dataNamed += isData;
    if (isData && i != kDataIndex) return "GPT: macos_data is not entry 18";
  }
  if (dataNamed != 1) return "GPT: not exactly one entry named macos_data";
  const uint8_t *d = primaryEntries + kDataIndex * kGptEntryBytes, *r = primaryEntries + kRootIndex * kGptEntryBytes;
  if (!sameGuid (d, kApfsType)) return "GPT: macos_data's type is not Apple APFS";
  if (!sameGuid (d + 16, kDataGuid)) return "GPT: macos_data's unique GUID";
  if (placeLe64 (d + 32) != kDataFirst || placeLe64 (d + 40) != kDataLast) return "GPT: macos_data's range";
  if (placeLe64 (d + 48)) return "GPT: macos_data has attribute bits";
  const char rootName[] = "macos_root";
  bool isRoot = sameGuid (r, kApfsType) && sameGuid (r + 16, kRootGuid) && placeLe64 (r + 32) == kRootFirst && placeLe64 (r + 40) == kRootLast;
  for (unsigned k = 0; k < 36; ++k) {
    const unsigned ch = r[56 + 2 * k] | (unsigned (r[57 + 2 * k]) << 8);
    isRoot &= ch == (k < sizeof (rootName) - 1 ? unsigned (uint8_t (rootName[k])) : 0U);
  }
  if (!isRoot || kRootLast >= kDataFirst) return "GPT: entry 17 is not macos_root as built in";
  for (unsigned i = 0; i < kGptEntryCount; ++i) {           // no other used entry overlaps macos_data or repeats its (or macos_root's) unique GUID
    if (i == kDataIndex) continue;
    const uint8_t *e = primaryEntries + i * kGptEntryBytes;
    bool used = false;
    for (unsigned k = 0; k < 16; ++k) used |= e[k] != 0;
    if (used && placeLe64 (e + 32) <= kDataLast && kDataFirst <= placeLe64 (e + 40)) return "GPT: an entry overlaps macos_data";
    if (used && (sameGuid (e + 16, kDataGuid) || (i != kRootIndex && sameGuid (e + 16, kRootGuid)))) return "GPT: a unique GUID repeated";
  }
  return nullptr;
}
}
#endif
