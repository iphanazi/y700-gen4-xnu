// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host-test stand-in: only the types and options that Y700PmicReset.h uses.
#pragma once
#include <stdint.h>

typedef uint32_t IOOptionBits;
typedef uint64_t IOPhysicalAddress;
typedef uint64_t IOPhysicalLength;
typedef uintptr_t IOVirtualAddress;

enum : IOOptionBits {
  kIOMapAnywhere = 0x1,
  kIOMapInhibitCache = 0x100,
  kIOMapReadOnly = 0x1000,
};
