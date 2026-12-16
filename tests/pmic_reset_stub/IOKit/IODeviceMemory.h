// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host-test stand-in. The test defines the member functions.
#pragma once
#include <IOKit/IOMemoryDescriptor.h>

class IODeviceMemory {
 public:
  static IODeviceMemory *withRange(IOPhysicalAddress start, IOPhysicalLength length);
  IOMemoryMap *map(IOOptionBits options);
  void release();
  IOPhysicalAddress start = 0;
  IOPhysicalLength length = 0;
};
