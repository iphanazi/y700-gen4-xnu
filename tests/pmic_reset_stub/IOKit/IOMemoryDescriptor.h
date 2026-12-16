// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host-test stand-in. The test defines the member functions.
#pragma once
#include <IOKit/IOTypes.h>

class IOMemoryMap {
 public:
  IOVirtualAddress getVirtualAddress();
  void release();
  uint32_t id = 0;  // index in the test's list of mappings
};
