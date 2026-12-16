// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task K4): the SHNGROOT v1 manifest at the start of macos_root (reference A's root image, tools/desktop/assemble_root.py), parsed
// strictly, and the order its windows are published in. Pure: the SHA-256 is passed in, so tests/manifest_test.cpp runs it on the build machine.
// Ported from onepluspad-2pro-macos@403128f:drivers/soc/ufs/RootLayout.h findRootLayout (the manifest part: magic, version, count, SHA-256 over
// the first 4064 bytes, image size, each window 4096-aligned, 512-byte blocks and flag 1, inside the image, names printable and unique, no
// overlap with the 4 KiB rounding a 4096-byte read fetches) and RootPublication.h ufsBuildRootPlan (SystemOS first, OS last). Changed: version 1
// only (version 2's data objects are not used here), at most 4 windows, both OS and SystemOS required, the image must lie inside the partition,
// and nothing is ever partly accepted.
#ifndef Y700_RO_MANIFEST_H
#define Y700_RO_MANIFEST_H
#include <stdint.h>

namespace y700ro {
struct RootWindow { char name[32]; uint64_t offset, size; };   // bytes from the partition's start
struct RootManifest { uint32_t windows; RootWindow window[4]; uint64_t imageBytes; uint32_t order[4]; };

static inline uint32_t mLe32 (const uint8_t *p) { return uint32_t (p[0]) | (uint32_t (p[1]) << 8) | (uint32_t (p[2]) << 16) | (uint32_t (p[3]) << 24); }
static inline uint64_t mLe64 (const uint8_t *p) { return uint64_t (mLe32 (p)) | (uint64_t (mLe32 (p + 4)) << 32); }
static inline bool mSame (const char *a, const char *b) { while (*a && *a == *b) { ++a; ++b; } return *a == *b; }

static inline bool isRootManifest (const uint8_t *block) { return mLe32 (block) == 0x474e4853U && mLe32 (block + 4) == 0x544f4f52U; }   // "SHNGROOT"

// block: the partition's first 4096 bytes; partitionBytes: its size; sha256 (data, length, out[32]). nullptr: valid, *m filled; else why not.
template <typename Sha256>
static const char *parseRootManifest (const uint8_t *block, uint64_t partitionBytes, Sha256 sha256, RootManifest *m)
{
  *m = RootManifest {};
  if (!isRootManifest (block)) return "no SHNGROOT magic";
  const uint32_t version = mLe32 (block + 8), n = mLe32 (block + 12);
  const uint64_t imageBytes = mLe64 (block + 16);
  if (version != 1) return "SHNGROOT version is not 1";
  if (n < 2 || n > 4) return "SHNGROOT window count is not 2..4";
  uint8_t digest[32];
  sha256 (block, 4064, digest);
  for (unsigned i = 0; i < 32; ++i) if (digest[i] != block[4064 + i]) return "SHNGROOT manifest SHA-256 does not match";
  if (imageBytes < 4096 || (imageBytes & 4095) || imageBytes > partitionBytes) return "SHNGROOT image size";
  for (uint32_t i = 0; i < n; ++i) {
    const uint8_t *e = block + 24 + 128 * i;
    const uint64_t offset = mLe64 (e + 32), size = mLe64 (e + 40);
    if (mLe32 (e + 48) != 512 || mLe32 (e + 52) != 1) return "SHNGROOT entry is not a window of 512-byte blocks";
    for (unsigned k = 88; k < 128; ++k) if (e[k]) return "SHNGROOT entry padding is not zero";   // assemble_root.py writes 40 zero bytes there
    if ((offset & 4095) || offset < 4096 || !size || (size & 511) || offset >= imageBytes || size > imageBytes - offset ||
        ((size + 4095) & ~4095ULL) > imageBytes - offset) return "SHNGROOT window outside the image";
    unsigned length = 0;
    while (length < 32 && e[length] >= 0x20 && e[length] <= 0x7e) ++length;
    if (!length || length == 32 || e[length] != 0) return "SHNGROOT window name";
    for (unsigned k = length; k < 32; ++k) if (e[k]) return "SHNGROOT window name not padded with zeros";
    RootWindow &w = m->window[i];
    for (unsigned k = 0; k < 32; ++k) w.name[k] = char (e[k]);
    w.offset = offset; w.size = size;
    for (uint32_t j = 0; j < i; ++j) {
      const RootWindow &o = m->window[j];
      if (mSame (w.name, o.name)) return "SHNGROOT window names repeat";
      if (offset < o.offset + ((o.size + 4095) & ~4095ULL) && o.offset < offset + ((size + 4095) & ~4095ULL)) return "SHNGROOT windows overlap";
    }
  }
  for (unsigned k = 24 + 128 * n; k < 4064; ++k) if (block[k]) return "SHNGROOT bytes after the entries";
  // Publication order (reference A RootPublication.h ufsBuildRootPlan): SystemOS first, the others, OS last.
  uint32_t system = n, os = n;
  for (uint32_t i = 0; i < n; ++i) {
    if (mSame (m->window[i].name, "SystemOS")) system = i;
    if (mSame (m->window[i].name, "OS")) os = i;
  }
  if (system == n || os == n) return "SHNGROOT has no OS and SystemOS windows";
  uint32_t position = 0;
  m->order[position++] = system;
  for (uint32_t i = 0; i < n; ++i) if (i != system && i != os) m->order[position++] = i;
  m->order[position] = os;
  m->windows = n; m->imageBytes = imageBytes;
  return nullptr;
}
}
#endif
