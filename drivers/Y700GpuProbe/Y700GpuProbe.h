// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task G0): the read-only GPU probe (Y700GpuProbeRead.cpp), called by Y700GpuProbe.cpp after its guards.
#ifndef Y700_GPU_PROBE_H
#define Y700_GPU_PROBE_H
#include "Y700GpuProbeHw.h"
void y700gpuProbe (const Y700GpuPlace *place);
// The DRAM tables (Y700GpuProbeMem.cpp): 16 bytes, returned in registers.
struct Y700GpuMemResult {
  const char *cmddb;
  uint32_t soc;
  bool socRead;
};
Y700GpuMemResult y700gpuProbeMemory (const Y700GpuPlace *place);
#endif
