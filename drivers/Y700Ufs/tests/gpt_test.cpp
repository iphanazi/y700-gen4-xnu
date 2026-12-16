// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task W1): runs Y700UfsDataPlace.h's checkDataPartition and checkDataArg on the build machine. The table is LUN 0's as the tablet logged it
// (tablet-logs/desk7v-usb-live.txt:92-112: names, types, ranges, 32 entries at LBA 2, backup header at 123871231) with the coordinator's GUIDs for
// the disk and entries 17 and 18 (the other entries' unique GUIDs are made up: the check does not look at them). The original must pass; every
// single-field mutation must be refused. drivers/Y700Ufs/compile.py builds and runs it.
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <vector>
#include "Y700UfsDataPlace.h"
using namespace y700ufs;

static int failures = 0, passed = 0;
static void expect (bool ok, const char *what, const char *detail = "")
{
  if (ok) { ++passed; return; }
  ++failures;
  std::printf ("FAIL %s %s\n", what, detail);
}
static void put32 (uint8_t *p, uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = uint8_t (v >> (8 * i)); }
static void put64 (uint8_t *p, uint64_t v) { for (int i = 0; i < 8; ++i) p[i] = uint8_t (v >> (8 * i)); }

struct Entry { const char *name, *type; uint64_t first, last, attr; };
static const Entry kTable[18] = {
  {"proinfo", "1DFD76D9-7E4F-434B-9DC6-28F9C983CD91", 6, 773, 0}, {"lenovolock", "CBFB84FE-2179-43E2-BCAF-49C5CD50F79B", 774, 901, 0},
  {"lenovocust", "AF02CEE5-F4E0-48EA-8009-0147B8979F92", 902, 77701, 0}, {"lenovoraw", "5594C694-C871-4B5F-90B1-690A6F68E0F7", 77702, 81797, 0},
  {"ssd", "2C86E742-745E-4FDD-BFD8-B6A7AC638772", 81798, 81799, 0}, {"persist", "6C95E238-E343-4BA8-B489-8681ED22AD0B", 81800, 89991, 0},
  {"misc", "82ACC91F-357C-4A68-9C8F-689E1B1A23A1", 89992, 90247, 0}, {"keystore", "DE7D4029-0F5B-41C8-AE7E-F6C023A02B33", 90248, 90375, 0},
  {"frp", "91B72D4D-71E0-4CBF-9B8E-236381CFF17A", 90376, 90503, 0}, {"super", "89A12DE1-5E41-4CB3-8B4C-B1441EB5DA38", 90504, 5857671, 0},
  {"vbmeta_system_a", "1344859D-3A6A-4C14-A316-9E696B3A5400", 5857672, 5857687, 0x1004000000000000ULL},
  {"vbmeta_system_b", "FE3AB853-5B66-4D4A-BF85-8D90AF1C2C4A", 5857688, 5857703, 0x1000000000000000ULL},
  {"metadata", "988A98C9-2910-4123-AAEC-1CF6B1BC28F9", 5857704, 5874087, 0}, {"rawdump", "66C9B323-F7FC-48B6-BF96-6F32E335A428", 5874088, 5939623, 0},
  {"pstoredump", "71D24153-E4E2-4275-815C-08E10959803B", 5939624, 5972391, 0}, {"userdata", "1B81E7E6-F50D-419B-A739-2AEEF8DA3335", 5972392, 10166695, 0},
  {"macos_root", kApfsType, kRootFirst, kRootLast, 0}, {"macos_data", kApfsType, kDataFirst, kDataLast, 0},
};

struct Disk { std::vector<uint8_t> primary, entries, backup, backupEntries; uint64_t last = kLun0LastLba; };

static void fixHeaders (Disk &d)
{
  const uint32_t ec = placeCrc32 (d.entries.data (), 4096);
  put32 (d.primary.data () + 88, ec); put32 (d.primary.data () + 16, 0); put32 (d.primary.data () + 16, placeCrc32 (d.primary.data (), placeLe32 (d.primary.data () + 12), true));
  const uint32_t bc = placeCrc32 (d.backupEntries.data (), 4096);
  put32 (d.backup.data () + 88, bc); put32 (d.backup.data () + 16, 0); put32 (d.backup.data () + 16, placeCrc32 (d.backup.data (), placeLe32 (d.backup.data () + 12), true));
}
static void header (uint8_t *h, uint64_t my, uint64_t other, uint64_t entries)
{
  std::memcpy (h, "EFI PART", 8); put32 (h + 8, 0x00010000); put32 (h + 12, 92);
  put64 (h + 24, my); put64 (h + 32, other); put64 (h + 40, kGptUsableFirst); put64 (h + 48, kGptUsableLast);
  guidBytes (kDiskGuid, h + 56); put64 (h + 72, entries); put32 (h + 80, kGptEntryCount); put32 (h + 84, kGptEntryBytes);
}
static Disk original ()
{
  Disk d; d.primary.assign (4096, 0); d.entries.assign (4096, 0); d.backup.assign (4096, 0);
  for (unsigned i = 0; i < 18; ++i) {
    uint8_t *e = d.entries.data () + i * 128;
    guidBytes (kTable[i].type, e);
    if (i == kRootIndex) guidBytes (kRootGuid, e + 16); else if (i == kDataIndex) guidBytes (kDataGuid, e + 16);
    else { for (unsigned k = 0; k < 16; ++k) e[16 + k] = uint8_t (0x40 + i + k); }
    put64 (e + 32, kTable[i].first); put64 (e + 40, kTable[i].last); put64 (e + 48, kTable[i].attr);
    for (unsigned k = 0; kTable[i].name[k]; ++k) e[56 + 2 * k] = uint8_t (kTable[i].name[k]);
  }
  d.backupEntries = d.entries;
  header (d.primary.data (), 1, kGptBackupHeader, kGptPrimaryEntries);
  header (d.backup.data (), kGptBackupHeader, 1, kGptBackupEntries);
  fixHeaders (d);
  return d;
}
static const char *check (const Disk &d) { return checkDataPartition (d.last, d.primary.data (), d.entries.data (), d.backup.data (), d.backupEntries.data ()); }

// A mutation applied to the disk, then (refix) the CRCs recomputed so that only the field itself is wrong, or (not) left as is.
template <class F> static void refused (const char *what, F mutate, bool refix = true)
{
  Disk d = original ();
  mutate (d);
  if (refix) fixHeaders (d);
  const char *why = check (d);
  expect (why != nullptr, what, why ? why : "(passed)");
}

int main ()
{
  { Disk d = original (); const char *why = check (d); expect (!why, "the tablet's table passes", why ? why : ""); }
  uint8_t *const e17 = nullptr; (void) e17;
  auto entry = [](Disk &d, unsigned i) { return d.entries.data () + i * 128; };
  auto both = [&](Disk &d, unsigned i, unsigned off, uint8_t x) { entry (d, i)[off] ^= x; d.backupEntries[i * 128 + off] ^= x; };
  // macos_data's fields, in both copies (so only the field is wrong).
  refused ("data name", [&](Disk &d) { both (d, kDataIndex, 56, 0x20); });
  refused ("data name longer", [&](Disk &d) { both (d, kDataIndex, 56 + 2 * 10, 'x'); });
  refused ("data type", [&](Disk &d) { both (d, kDataIndex, 0, 1); });
  refused ("data unique GUID", [&](Disk &d) { both (d, kDataIndex, 31, 1); });
  refused ("data first", [&](Disk &d) { both (d, kDataIndex, 32, 1); });
  refused ("data last", [&](Disk &d) { both (d, kDataIndex, 40, 1); });
  refused ("data last high byte", [&](Disk &d) { both (d, kDataIndex, 47, 1); });
  refused ("data attributes", [&](Disk &d) { both (d, kDataIndex, 55, 0x80); });
  refused ("root name", [&](Disk &d) { both (d, kRootIndex, 58, 1); });
  refused ("root unique GUID", [&](Disk &d) { both (d, kRootIndex, 16, 1); });
  refused ("root range", [&](Disk &d) { both (d, kRootIndex, 40, 1); });
  refused ("a duplicate macos_data", [&](Disk &d) { std::memcpy (entry (d, 18), entry (d, kDataIndex), 128); put64 (entry (d, 18) + 32, 22751232); std::memcpy (d.backupEntries.data () + 18 * 128, entry (d, 18), 128); });
  refused ("macos_data moved to entry 19", [&](Disk &d) { std::memcpy (entry (d, 18), entry (d, kDataIndex), 128); std::memset (entry (d, kDataIndex), 0, 128); d.backupEntries = d.entries; });
  refused ("an entry overlapping macos_data", [&](Disk &d) { uint8_t *e = entry (d, 19); guidBytes (kApfsType, e); e[16] = 1; put64 (e + 32, 123871000); put64 (e + 40, 123871226); e[56] = 'z'; d.backupEntries = d.entries; });
  refused ("a malformed used entry", [&](Disk &d) { uint8_t *e = entry (d, 20); e[0] = 1; put64 (e + 32, 50); put64 (e + 40, 40); d.backupEntries = d.entries; });
  refused ("a used entry past the usable range", [&](Disk &d) { uint8_t *e = entry (d, 20); e[0] = 1; put64 (e + 32, 123871227); put64 (e + 40, 123871228); d.backupEntries = d.entries; });
  refused ("userdata reaching into macos_data by one block", [&](Disk &d) { put64 (entry (d, 15) + 40, kDataFirst); d.backupEntries = d.entries; });
  refused ("another entry with macos_data's unique GUID", [&](Disk &d) { std::memcpy (entry (d, 3) + 16, entry (d, kDataIndex) + 16, 16); d.backupEntries = d.entries; });
  refused ("another entry with macos_root's unique GUID", [&](Disk &d) { std::memcpy (entry (d, 3) + 16, entry (d, kRootIndex) + 16, 16); d.backupEntries = d.entries; });
  refused ("header size 96 (zeros after)", [&](Disk &d) { put32 (d.primary.data () + 12, 96); });
  // Headers.
  refused ("disk GUID", [&](Disk &d) { d.primary[60] ^= 1; d.backup[60] ^= 1; });
  refused ("primary disk GUID only", [&](Disk &d) { d.primary[60] ^= 1; });
  refused ("usable first", [&](Disk &d) { put64 (d.primary.data () + 40, 7); put64 (d.backup.data () + 40, 7); });
  refused ("usable last", [&](Disk &d) { put64 (d.primary.data () + 48, 123871230); put64 (d.backup.data () + 48, 123871230); });
  refused ("entry count", [&](Disk &d) { put32 (d.primary.data () + 80, 128); put32 (d.backup.data () + 80, 128); });
  refused ("primary my LBA", [&](Disk &d) { put64 (d.primary.data () + 24, 2); });
  refused ("primary alternate", [&](Disk &d) { put64 (d.primary.data () + 32, 123871230); });
  refused ("backup entries LBA", [&](Disk &d) { put64 (d.backup.data () + 72, 123871230); });
  refused ("backup alternate", [&](Disk &d) { put64 (d.backup.data () + 32, 2); });
  refused ("revision", [&](Disk &d) { put32 (d.primary.data () + 8, 0x00010001); });
  refused ("header size 91", [&](Disk &d) { put32 (d.primary.data () + 12, 91); });
  refused ("nonzero byte after the header", [&](Disk &d) { d.backup[200] = 1; });
  refused ("primary header CRC", [&](Disk &d) { d.primary[16] ^= 1; }, false);
  refused ("backup header CRC", [&](Disk &d) { d.backup[16] ^= 1; }, false);
  refused ("primary entries CRC", [&](Disk &d) { d.entries[4000] ^= 1; }, false);
  refused ("backup entries CRC", [&](Disk &d) { d.backupEntries[4000] ^= 1; }, false);
  refused ("backup entries differ (CRCs consistent each)", [&](Disk &d) { d.backupEntries[4000] ^= 1; });
  refused ("backup header missing", [&](Disk &d) { std::memset (d.backup.data (), 0, 4096); }, false);
  refused ("READ CAPACITY one block less", [&](Disk &d) { d.last = kLun0LastLba - 1; });
  // The boot argument.
  expect (!checkDataArg ("0DAA0B20-CF3C-4661-B2D8-AD6C53337EC8,22751232,123871226"), "y700-ufs-data good");
  expect (!checkDataArg ("0daa0b20-cf3c-4661-b2d8-ad6c53337ec8,22751232,123871226"), "y700-ufs-data lower case");
  const char *bad[] = { "0DAA0B20-CF3C-4661-B2D8-AD6C53337EC9,22751232,123871226", "0DAA0B20-CF3C-4661-B2D8-AD6C53337EC8,22751233,123871226",
    "0DAA0B20-CF3C-4661-B2D8-AD6C53337EC8,22751232,123871227", "0DAA0B20-CF3C-4661-B2D8-AD6C53337EC8,22751232,123871226,", "0DAA0B20-CF3C-4661-B2D8-AD6C53337EC8,22751232",
    "0DAA0B20-CF3C-4661-B2D8-AD6C53337EC8,022751232,123871226", "0DAA0B20-CF3C-4661-B2D8-AD6C53337EC8, 22751232,123871226", "0DAA0B20CF3C-4661-B2D8-AD6C53337EC8,22751232,123871226",
    "168CE3E6-0BE3-40A6-8AA2-12094E07DD35,10168320,22751231", "0DAA0B20-CF3C-4661-B2D8-AD6C53337EC8,22751232,99999999999", "", "," };
  for (const char *b : bad) expect (checkDataArg (b) != nullptr, "y700-ufs-data refused", b);
  expect (checkDataArg (nullptr) != nullptr, "y700-ufs-data absent");
  // The constants themselves.
  expect (kStoreWindowBlocks == 6291649 && kDataFirst + kStoreWindowBlocks - 1 == 29042880 && kDataFirst + kWtestBlocks - 1 == 22751487, "window constants");
  std::printf ("%s gpt_test: %d checks passed, %d failed\n", failures ? "FAIL" : "ok  ", passed, failures);
  return failures ? 1 : 0;
}
