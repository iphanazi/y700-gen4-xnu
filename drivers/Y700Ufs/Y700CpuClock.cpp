// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026, Leo Zhang (PianoThermal, from which this is ported); the y700-gen4-xnu contributors.
// Y700CpuClock (task K4, 2026-12-13): without DVFS the cores may run at whatever clock ABL left them at. y700-cpu-mhz=1: once all cores are up
// (at most 30 s after this driver starts), each running core's clock is estimated on that core and logged, one line per core;
// y700-cpu-mhz=N (10..3600): again every N s for the rest of the boot. Default (unset or 0): nothing at all.
// Method: 1,000,000 dependent adds (add x, x, #1: each needs the last one's result, so they run one per cycle on a core whose integer add
// has a latency of one cycle, as Oryon's has), timed with mach_absolute_time (the generic timer, 19.2 MHz on SM8750: 52.0 ns), the fastest
// of five runs (an interrupt only makes a run slower). No device access at all, no register written: arithmetic, the timer, the scheduler.
// Ported from UniXNU-native@2438556:package/PianoThermal/PianoThermal.cpp (chainMhz, measureClocks, readTopology, processorRunning):
// the same thread_bind + thread_block placement and add chain; here 1,000,000 adds and five runs instead of 200,000 and three, a thread of
// its own that waits for the cores, only cores whose time accounting advances, and one bound worker per core with a time limit.
#include <IOKit/IOLib.h>
#include <libkern/OSAtomic.h>
#include <kern/clock.h>
#include <kern/cpu_number.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <mach/mach_types.h>
#include <mach/processor_info.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include "Y700CpuClock.h"

extern "C" {
// The kernel (resolved from its symbol table by the KC builder, as for PianoThermal).
kern_return_t processor_info (processor_t processor, processor_flavor_t flavor, host_t *host, processor_info_t info, mach_msg_type_number_t *count);
processor_t thread_bind (processor_t processor);
processor_t cpu_to_processor (int cpu);
}

namespace {

constexpr unsigned kMaxCpus = 16, kRuns = 5;
constexpr uint64_t kAdds = 1000000;
struct Cpu { unsigned id, cluster; uint32_t phys; processor_t processor; };
Cpu gCpus[kMaxCpus];
unsigned gCpuCount;
uint32_t gPeriodS;
volatile SInt32 gStarted;

void readTopology ()
{
  const ml_topology_info_t *t = ml_get_topology_info ();
  gCpuCount = 0;
  for (unsigned i = 0; t && i < t->num_cpus && gCpuCount < kMaxCpus; ++i) {
    Cpu &c = gCpus[gCpuCount++];
    c.id = t->cpus[i].cpu_id;
    c.phys = t->cpus[i].phys_id;
    c.cluster = (c.phys >> 16) & 0xff;      // MPIDR Aff2: on SM8750 cluster 0 = cpu0-5, cluster 1 = cpu6-7
    c.processor = cpu_to_processor (int (c.id));
  }
}

bool processorRunning (processor_t p)
{
  processor_basic_info_data_t info;
  mach_msg_type_number_t count = PROCESSOR_BASIC_INFO_COUNT;
  host_t host;
  return p && processor_info (p, PROCESSOR_BASIC_INFO, &host, processor_info_t (&info), &count) == KERN_SUCCESS && info.running;
}

// The core's own time accounting (idle, user, system ticks; processor_info's PROCESSOR_CPU_LOAD_INFO, as top(1) reads it): it advances on a
// core that runs, idle or not, and stands still on one that never started. processor_info's "running" alone is not enough: in the emulator
// (2026-12-13) a core that never came up was "running", and a thread bound to it would wait for it for good.
bool loadTicks (processor_t p, uint64_t &ticks)
{
  processor_cpu_load_info_data_t info;
  mach_msg_type_number_t count = PROCESSOR_CPU_LOAD_INFO_COUNT;
  host_t host;
  if (!p || processor_info (p, PROCESSOR_CPU_LOAD_INFO, &host, processor_info_t (&info), &count) != KERN_SUCCESS) return false;
  ticks = 0;
  for (unsigned k = 0; k < CPU_STATE_MAX; ++k) ticks += info.cpu_ticks[k];
  return true;
}

// Which cores run: "running" and their ticks advance within 300 ms. Returns how many.
unsigned aliveCores (bool alive[kMaxCpus])
{
  uint64_t before[kMaxCpus] = {};
  bool known[kMaxCpus] = {};
  for (unsigned i = 0; i < gCpuCount; ++i) known[i] = processorRunning (gCpus[i].processor) && loadTicks (gCpus[i].processor, before[i]);
  IOSleep (300);
  unsigned n = 0;
  for (unsigned i = 0; i < gCpuCount; ++i) {
    uint64_t after = 0;
    alive[i] = known[i] && loadTicks (gCpus[i].processor, after) && after != before[i];
    n += alive[i];
  }
  return n;
}

// The fastest of kRuns runs of kAdds dependent adds, in ns.
uint64_t chainNs ()
{
  uint64_t best = ~0ull;
  for (unsigned run = 0; run < kRuns; ++run) {
    uint64_t x = 0;
    const uint64_t t0 = mach_absolute_time ();
    for (unsigned i = 0; i < kAdds / 1000; ++i) __asm__ volatile (".rept 1000\n\tadd %0, %0, #1\n\t.endr" : "+r" (x));
    const uint64_t dt = mach_absolute_time () - t0;
    if (dt < best) best = dt;
  }
  uint64_t ns = 0;
  absolutetime_to_nanoseconds (best, &ns);
  return ns;
}

// One core's measurement runs on a worker thread of its own that binds itself to the core, so that a core which stops between aliveCores and
// the bind strands only that worker (asleep, holding nothing), never the rounds: the round waits kWaitMs for it, then reports "not reached"
// and skips that core while its worker is still out. A worker that comes back late stores its result under its own round, which a later
// round does not take for its own. Worker argument: round << 8 | core index.
constexpr unsigned kWaitMs = 2000;
struct Result { uint32_t round; uint64_t ns; };
Result gResult[kMaxCpus];
bool gOut[kMaxCpus];                                   // a worker of some round has not come back from this core yet

void worker (void *argument, wait_result_t)
{
  const uintptr_t a = uintptr_t (argument);
  const unsigned i = unsigned (a & 0xff), round = unsigned (a >> 8);
  thread_bind (gCpus[i].processor);
  thread_block (THREAD_CONTINUE_NULL);
  const uint64_t ns = unsigned (cpu_number ()) == gCpus[i].id ? chainNs () : 0;
  __atomic_store_n (&gResult[i].ns, ns, __ATOMIC_RELAXED);
  __atomic_store_n (&gResult[i].round, round, __ATOMIC_RELEASE);
  __atomic_store_n (&gOut[i], false, __ATOMIC_RELEASE);
  thread_terminate (current_thread ());
}

void measure (unsigned round)
{
  bool alive[kMaxCpus] = {};
  const unsigned running = aliveCores (alive);
  uint64_t up = 0, tick = 0;
  absolutetime_to_nanoseconds (mach_absolute_time (), &up);
  absolutetime_to_nanoseconds (1000, &tick);                    // ns of 1000 timer ticks: the resolution to a tenth of a ns
  IOLog ("Y700CpuClock: round %u at %llu s: %u of %u cores run; %llu dependent adds on each, the fastest of %u runs, timer tick %llu.%llu ns\n",
         round, up / 1000000000ull, running, gCpuCount, kAdds, kRuns, tick / 1000, tick % 1000 / 100);
  for (unsigned i = 0; i < gCpuCount; ++i) {                    // one core at a time
    const char *why = nullptr;
    uint64_t ns = 0;
    if (!alive[i]) why = "not running (its time accounting stands still)";
    else if (__atomic_load_n (&gOut[i], __ATOMIC_ACQUIRE)) why = "skipped: an earlier round's worker has not come back from it";
    else {
      __atomic_store_n (&gOut[i], true, __ATOMIC_RELEASE);
      thread_t thread = nullptr;
      if (kernel_thread_start (worker, reinterpret_cast<void *> (uintptr_t (round) << 8 | i), &thread) != KERN_SUCCESS) {
        __atomic_store_n (&gOut[i], false, __ATOMIC_RELEASE);
        why = "no worker thread";
      } else {
        thread_deallocate (thread);
        for (unsigned waited = 0; waited < kWaitMs && __atomic_load_n (&gResult[i].round, __ATOMIC_ACQUIRE) != round; waited += 10) IOSleep (10);
        if (__atomic_load_n (&gResult[i].round, __ATOMIC_ACQUIRE) != round) why = "not reached within 2 s (its worker stays bound to it)";
        else if (!(ns = __atomic_load_n (&gResult[i].ns, __ATOMIC_RELAXED))) why = "not reached (the worker ran elsewhere)";
      }
    }
    if (why) IOLog ("Y700CpuClock: cpu %u (cluster %u, MPIDR 0x%x): %s\n", gCpus[i].id, gCpus[i].cluster, gCpus[i].phys, why);
    else IOLog ("Y700CpuClock: cpu %u (cluster %u, MPIDR 0x%x): %llu adds in %llu ns, about %llu MHz\n", gCpus[i].id, gCpus[i].cluster,
                gCpus[i].phys, kAdds, ns, kAdds * 1000ull / ns);
  }
}

void clockThread (void *, wait_result_t)
{
  readTopology ();
  bool alive[kMaxCpus];
  for (unsigned waited = 0; waited < 60 && aliveCores (alive) < gCpuCount; ++waited) IOSleep (200);   // the secondary cores start later
                                                                                                      // (sheng-smp=1): up to 30 s
  for (unsigned round = 1;; ++round) {
    measure (round);
    if (!gPeriodS) break;
    IOSleep (gPeriodS * 1000);
  }
  thread_terminate (current_thread ());
}

}   // namespace

void y700CpuClockStart ()
{
  uint32_t value = 0;
  if (!PE_parse_boot_argn ("y700-cpu-mhz", &value, sizeof (value)) || value == 0) return;
  if (value != 1 && (value < 10 || value > 3600)) { IOLog ("Y700CpuClock: y700-cpu-mhz=%u refused: 1, or 10..3600 s\n", value); return; }
  if (!OSCompareAndSwap (0, 1, &gStarted)) return;              // once per boot
  gPeriodS = value == 1 ? 0 : value;
  thread_t thread = nullptr;
  if (kernel_thread_start (clockThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate (thread);
  else IOLog ("Y700CpuClock: no thread\n");
}
