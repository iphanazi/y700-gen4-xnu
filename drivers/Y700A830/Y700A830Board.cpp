// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task G2): the A830 board glue, ported from tb322fc-unixnu-macos@8341b1c package/Tb322fcA830/Tb322fcA830Board.cpp (5aaee9's port of
// this tablet): fillBoard, the boot-argument getter, the SMEM SoC id, the status/event/trace hooks and the secure-call lock are that file's,
// with tb322fc-a830-* renamed y700-gpu-* and TB322FC_* renamed Y700_*. Changed for us, each marked "Y700:":
//   - the stage (y700-gpu-stage=2..6, Y700A830.cpp) sets the core's stop knob; nothing past S8 runs in this build;
//   - the lock words of 5aaee9's other kexts (WCN rails, MM votes, SPMI, LLCC island) are left out: nothing here references them;
//   - the hooks of drivers/Y700A830/core.patch (P1 sender choice, P3 recovery off, the per-stage PASS/FAIL lines).
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/libkern.h>
#include <mach/vm_param.h>
#include <pexpert/pexpert.h>
#include <string.h>
#include <stdarg.h>
#include <kern/thread.h>
#include <machine/machine_routines.h>
#include <kern/clock.h>
#include <IOKit/graphics/IOAccelerator.h>
#include <IOKit/IOUserClient.h>
#include <sys/proc.h>
#include "NativeAdrenoPublish.h"
#include "NativeAdrenoMemory.h"
#include "NativeAdrenoVm.h"           // G10: the paged VM's switches (native_adreno_gpu_mem_*) and NativeAdrenoVmPagedStats
#include "NativeAdrenoGpuContext.h"   // G10: NativeAdrenoGpuContextVm

extern "C" int get_preemption_level(void);   // as reference A's board declares it (PianoA830.cpp:241)

#include "Adreno830Board.h"
#include "Adreno830Status.h"
#include "Sm8750SocInfo.h"
#include "Y700A830.h"
#include "Y700GpuFirmwarePins.h"
#include "Y700GpuInputs.h"
#include "Y700Hooks.h"
#include "FrameTrace.h"
#define PIANO_SCM_LOCK_KERNEL 1
#include <PianoScmLock.h>

extern "C" const uint8_t native_adreno_firmware_image[];
extern "C" const uint8_t native_adreno_sqe_firmware_image[];
extern "C" const uint8_t native_adreno_aqe_firmware_image[];
extern "C" const uint8_t native_adreno_zap_image[];
extern "C" const uint64_t native_adreno_firmware_image_size;
extern "C" const uint64_t native_adreno_sqe_firmware_image_size;
extern "C" const uint64_t native_adreno_aqe_firmware_image_size;
extern "C" const uint64_t native_adreno_zap_image_size;

namespace {

Adreno830Board gBoard;
unsigned gRunLevel = 0;
unsigned gStage = 0;          // Y700: the y700-gpu-stage asked for (2..6)
uint32_t gStop = 0;           // Y700: the core's last S index for that stage
uint32_t gTraceEnabled = 0;
uint32_t gHangMs = 0;
uint32_t gEventLogged = 0;
uint32_t gRpmhKernel = 0;     // Y700 (P1): 1 with y700-gpu-rpmh=kernel
char gLastRow0[Adreno830StatusRowBytes] = {};
char gLastRow3[Adreno830StatusRowBytes] = {};

static_assert(Y700_GPU_IRQ_SMMU_CB_COUNT == 4 &&
                  Y700_GPU_DDR_KBPS_COUNT <= 255 &&
                  Y700_GPU_CNOC_LEVELS_COUNT == 2 &&
                  Y700_GPU_GMU_KHZ_COUNT == 2 &&
                  Y700_GPU_GMU_VLVL_COUNT == 2 &&
                  Y700_GPU_BIN_COUNT == Adreno830BinCount &&
                  Y700_GPU_WINDOW_LLCC_COUNT == Adreno830LlccWindows,
              "Y700 GPU table sizes must match Adreno830Board");

const uint32_t kDdrKbps[] = Y700_GPU_DDR_KBPS;
const Adreno830Level kBin0[] = Y700_GPU_BIN0_LEVELS;
const Adreno830Level kBin1[] = Y700_GPU_BIN1_LEVELS;
const Adreno830Level kBin2[] = Y700_GPU_BIN2_LEVELS;
const Adreno830Level kBin3[] = Y700_GPU_BIN3_LEVELS;
const Adreno830Level kBin4[] = Y700_GPU_BIN4_LEVELS;
const Adreno830Level kBin5[] = Y700_GPU_BIN5_LEVELS;
const Adreno830Level *const kBinLevels[Adreno830BinCount] = {kBin0, kBin1, kBin2, kBin3, kBin4, kBin5};
const uint8_t kBinCounts[Adreno830BinCount] = {
    Y700_GPU_BIN0_COUNT, Y700_GPU_BIN1_COUNT, Y700_GPU_BIN2_COUNT,
    Y700_GPU_BIN3_COUNT, Y700_GPU_BIN4_COUNT, Y700_GPU_BIN5_COUNT,
};
const uint32_t kSocIds[] = Y700_GPU_SOC_IDS;

Adreno830Firmware makeFirmware(const uint8_t *bytes, uint64_t length, const uint8_t (&pin)[32])
{
    Adreno830Firmware fw = {bytes, length, {}};
    for (unsigned i = 0; i < 32; ++i) {
        fw.sha256[i] = pin[i];
    }
    return fw;
}

// Y700 (desk7u, desk7v): reference A's BO pool default, a quarter of XNU's RAM in 256 MiB steps (onepluspad-2pro-macos@403128f
// drivers/soc/gpu/PianoA830/board/PianoA830.h:38-47 piano_a830_pool_default), at most 1024 MiB: what reference A really gets, since the
// pool is one contiguous block and the core never asks XNU for 2 GiB or more (NativeAdrenoMemory.h NativeAdrenoContiguousMaxBytes),
// so its 2048 halves to 1024 (Codex). A larger pool is no help here: the pool is kernel-mapped, and kmem's data range (about 2.6 GiB
// with a 13 GiB window, reference A tools/build volatile_data_mib) is what ran out on desk7t: NativeRamBlock's chunks (1012 MiB held),
// the 1 GiB pool and 686 MB of kernel-mapped BOs. Reference A's desktop runs piano-gpu-user-vm=1 (BOs outside the pool unmapped) and a
// volatile Data budget of at most 1536 MiB; desk7v does the same (y700-gpu-user-vm=1, data-volatile-mib=1536). 5aaee9's eighth,
// capped at 1024 MiB (tb322fc@8341b1c Tb322fcA830Board.cpp defaultPoolMib), ran out on desk7t: the pool full at 1066 of 1024+ MiB with
// Maps, Messages, Mail and Photos open, and the allocations outside the pool (IOBufferMemoryDescriptor in kernel_task) all refused, so
// WindowServer's own 10-16 MiB BOs failed and the screen stopped (see above for why outside the pool failed).
uint32_t defaultPoolMib(uint64_t ramBytes)
{
    const uint64_t mib = (ramBytes >> 20) / 4 / 256 * 256;
    return mib < 512 ? 512u : mib > 1024 ? 1024u : uint32_t(mib);
}
static_assert(sizeof(uint64_t) == 8, "");

// Y700 (task G10): the paged GPU VM's mapped-bytes cap from the RAM XNU has, reference A's default (onepluspad-2pro-macos@f083cd2
// drivers/soc/gpu/PianoA830/board/PianoA830.h piano_a830_paged_cap_default, "gpu: scale paged GPU mapped-memory cap dynamically from
// physical RAM", v0.10.0): 75% of the RAM but at least 2 GiB left to XNU, down to 256 MiB steps, at least 4096 MiB; 7168 MiB (the core's
// own default) when the size is unknown. This tablet's XNU has max_mem 14148 MiB: 10496 MiB. The cap bounds every client's GPU-mapped
// bytes together (own BOs, imports, scanout), so it bounds the user pages the GPU path keeps wired.
constexpr uint32_t pagedCapMib(uint64_t ramBytes)
{
    const uint64_t mib = ramBytes >> 20;
    if (!mib) {
        return 7168u;
    }
    const uint64_t quarters = mib * 3u / 4u;
    const uint64_t headroom = mib > 2048u ? mib - 2048u : 0u;
    const uint64_t cap = (quarters < headroom ? quarters : headroom) / 256u * 256u;
    return cap < 4096u ? 4096u : uint32_t(cap);
}
static_assert(pagedCapMib(0) == 7168 && pagedCapMib(6ull << 30) == 4096 && pagedCapMib(8ull << 30) == 6144 &&
                  pagedCapMib(12ull << 30) == 9216 && pagedCapMib(15144ull << 20) == 11264 && pagedCapMib(16ull << 30) == 12288 &&
                  pagedCapMib(24ull << 30) == 18432 && pagedCapMib(14148ull << 20) == 10496,
              "reference A's steps (f083cd2) and this tablet's 14148 MiB");

// Y700 (task G10): the GPU memory model, chosen once before S3 (y700_a830_board_start). 1 = paged, 0 = the BO pool.
uint32_t gMemPaged = 0;
uint32_t gMemCapMib = 0;       // the cap handed to the core (paged only)
// The paged VM's figures for the run page's MEM row, sampled once a second by the logger thread (pagedStats takes the VM's lock,
// which the status hook, called under the status block's spin lock, may not): MiB mapped now, the peak, the cap, KiB of page
// tables, BoMaps refused (cap, the render server's reserve, tables) and failed table growths. Plain words: each is read alone.
uint32_t gPgMapped = 0, gPgPeak = 0, gPgCap = 0, gPgTablesKib = 0, gPgRefused = 0, gPgGrowFail = 0, gPgSampled = 0;
// Set (release) once adreno830_start has returned success in paged mode: the GPU context and its VM are built and published, and
// the core publishes its context pointer without ordering of its own (Codex G10 round 1, P1), so the logger reads none before it.
uint32_t gPgReady = 0;

void fillBoard(Adreno830Board *b)
{
    *b = {};
    b->magic = Adreno830BoardMagic;
    b->version = Adreno830BoardVersion;
    b->gpu = Y700_GPU_WINDOW_GPU;
    b->rscc = Y700_GPU_WINDOW_RSCC;
    b->cx_dbgc = Y700_GPU_WINDOW_CX_DBGC;
    b->cx_misc = Y700_GPU_WINDOW_CX_MISC;
    b->gmu = Y700_GPU_WINDOW_GMU;
    b->gmu_ao = Y700_GPU_WINDOW_GMU_AO;
    b->gpucc = Y700_GPU_WINDOW_GPUCC;
    b->gcc = Y700_GPU_WINDOW_GCC;
    b->smmu = Y700_GPU_WINDOW_SMMU;
    b->cmd_db = Y700_GPU_WINDOW_CMD_DB;
    b->smem = Y700_GPU_WINDOW_SMEM;
    b->zap = Y700_GPU_WINDOW_ZAP;
    b->qfprom = Y700_GPU_WINDOW_QFPROM;
    b->rsc_drv2 = Y700_GPU_WINDOW_RSC_DRV2;
    b->aoss_msgram = Y700_GPU_WINDOW_AOSS_MSGRAM;
    b->ipcc = Y700_GPU_WINDOW_IPCC;
    b->tsens_tm = Y700_GPU_WINDOW_TSENS_TM;

    const Adreno830Window llcc[] = Y700_GPU_WINDOW_LLCC;
    for (unsigned i = 0; i < Adreno830LlccWindows; ++i) {
        b->llcc[i] = llcc[i];
    }

    b->chip_id = Y700_GPU_CHIP_ID;
    b->soc_id = Y700_GPU_SOC_ID;
    b->irq_gpu = Y700_GPU_IRQ_GPU;
    b->irq_cx_host = Y700_GPU_IRQ_CX_HOST;
    b->irq_hfi = Y700_GPU_IRQ_HFI;
    b->irq_gmu = Y700_GPU_IRQ_GMU;
    b->irq_smmu_global = Y700_GPU_IRQ_SMMU_GLOBAL;
    const uint32_t banks[] = Y700_GPU_IRQ_SMMU_CB;
    for (unsigned i = 0; i < 4; ++i) {
        b->irq_smmu_cb[i] = banks[i];
    }
    b->irq_scm_waitq = Y700_GPU_IRQ_SCM_WAITQ;

    b->sid_gpu = Y700_GPU_SID_GPU;
    b->sid_lpac = Y700_GPU_SID_LPAC;
    b->sid_gmu = Y700_GPU_SID_GMU;
    b->slot_gpu = 0;
    b->slot_lpac = 3;
    b->slot_gmu = 1;
    b->cb_gpu = 0;
    b->cb_gmu = 2;
    b->smmu_actlr = Y700_GPU_SMMU_ACTLR;
    b->pool_mib = defaultPoolMib(max_mem);

    b->qfprom_speedbin_offset = Y700_GPU_QFPROM_SPEEDBIN_OFFSET;
    b->speedbin_bits = Y700_GPU_SPEEDBIN_BITS;
    const uint32_t speed[] = Y700_GPU_BIN_SPEED;
    const uint32_t skuCount[] = Y700_GPU_BIN_SKU_COUNT;
    const uint32_t sku[][Adreno830BinSkus] = Y700_GPU_BIN_SKU;
    const uint32_t initial[] = Y700_GPU_BIN_INITIAL;
    for (unsigned i = 0; i < Adreno830BinCount; ++i) {
        b->levels[i] = kBinLevels[i];
        b->level_count[i] = kBinCounts[i];
        b->initial_level[i] = uint8_t(initial[i]);
        b->bin_speed[i] = speed[i];
        b->bin_sku_count[i] = skuCount[i];
        for (unsigned k = 0; k < Adreno830BinSkus; ++k) {
            b->bin_sku[i][k] = sku[i][k];
        }
    }
    b->common_level_count = Y700_GPU_COMMON_LEVEL_COUNT;
    b->ddr_kbps = kDdrKbps;
    b->ddr_levels = uint8_t(Y700_GPU_DDR_KBPS_COUNT);

    const uint32_t cnoc[] = Y700_GPU_CNOC_LEVELS;
    const uint32_t gmuKhz[] = Y700_GPU_GMU_KHZ;
    const uint32_t gmuVlvl[] = Y700_GPU_GMU_VLVL;
    for (unsigned i = 0; i < 2; ++i) {
        b->cnoc_levels[i] = cnoc[i];
        b->gmu_khz[i] = gmuKhz[i];
        b->gmu_vlvl[i] = gmuVlvl[i];
    }

    b->ubwc_mode = Y700_GPU_UBWC_MODE;
    b->min_access_length = Y700_GPU_MIN_ACCESS_LENGTH;
    b->highest_bank_bit = 16;

    b->gmu_fw = makeFirmware(native_adreno_firmware_image, native_adreno_firmware_image_size, Y700_GPU_FW_GMU_SHA256);
    b->sqe_fw = makeFirmware(native_adreno_sqe_firmware_image, native_adreno_sqe_firmware_image_size, Y700_GPU_FW_SQE_SHA256);
    b->aqe_fw = makeFirmware(native_adreno_aqe_firmware_image, native_adreno_aqe_firmware_image_size, Y700_GPU_FW_AQE_SHA256);
    b->zap_fw = makeFirmware(native_adreno_zap_image, native_adreno_zap_image_size, Y700_GPU_FW_ZAP_SHA256);
}

bool bootArgument(void *, const char *name, uint32_t *value)
{
    char mapped[64];
    if (!strncmp(name, "pagani-gpu-", 11)) {
        snprintf(mapped, sizeof(mapped), "y700-gpu-%s", name + 11);
        name = mapped;
    } else if (!strncmp(name, "pagani-", 7)) {
        snprintf(mapped, sizeof(mapped), "y700-%s", name + 7);
        name = mapped;
    }

    if (!strcmp(name, "y700-gpu-stop")) {        // Y700: from the stage only; a y700-gpu-stop argument is not looked at
        if (gStage == 9) {
            return false;                            // stage 9: no stop, every stage (S10 last), the core's running state
        }
        *value = gStop;
        return true;
    }
    // Y700 (G7/G8; Codex review): fixed in this build whatever the boot arguments say. 0: the DCVS governor (one fixed level:
    // GX_BW_PERF_VOTE {perf 2, bus}), slumber, IFPC, the CX_AHB timeout check, GPU interrupt 332, the screen-off slumber and the
    // qualification modes stay off. The level knobs and the profile keep their defaults (perf 2, maxlevel 0, DCVS limits, annibale).
    // Stage 9 only (G7/G8 desk4): y700-gpu-level=N (1..3) is the fixed level instead of perf 2: 1 160 MHz, 2 222 MHz, 3 342 MHz,
    // the highest without ACD (the core caps a level with qcom,acd-level at the fastest one without while ACD is off, A830Dcvs::setAcd).
    // y700-gpu-dcvs-governor=1: the DCVS governor as the references run it (annibale: 160..342 MHz under the same ceilings).
    // desk5 (ACD): y700-gpu-acd=1 at stage 9 turns ACD on as the references run it (acd=1, qmp=1: S1 tells the AOP over AOSS QMP
    // "{class: gpu, res: acd, val: 1}", S5 sends the GMU HFI FEATURE_CTRL ACD and the ACD table built from the tablet's own
    // qcom,acd-level values; reference A forces the same, onepluspad-2pro-macos@403128f board/PianoA830Board.cpp:147-149). With it,
    // y700-gpu-level may go up to 8 (660 MHz); 9..11 (734, 832, 900 MHz, the top of the 11 common levels) also need
    // y700-gpu-level-top=1. The level is also the ceiling (maxlevel), which lifts the annibale 342 MHz cap. If the AOP does not take
    // the message, the GMU starts without ACD and the core caps the GPU at 342 MHz again (A830Dcvs::setAcd).
    if (gStage == 9 && (!strcmp(name, "y700-gpu-perf") || !strcmp(name, "y700-gpu-maxlevel"))) {
        uint32_t level = 0, acd = 0, top = 0;
        PE_parse_boot_argn("y700-gpu-acd", &acd, sizeof(acd));
        PE_parse_boot_argn("y700-gpu-level-top", &top, sizeof(top));
        const uint32_t highest = acd != 1 ? 3 : top == 1 ? 11 : 8;
        if (!PE_parse_boot_argn("y700-gpu-level", &level, sizeof(level)) || level < 1 || level > highest) {
            return false;                            // perf 2, maxlevel 0 (the annibale 342 MHz cap)
        }
        if (!strcmp(name, "y700-gpu-maxlevel") && level <= 3) {
            return false;
        }
        *value = level;
        return true;
    }
    if (gStage == 9 && (!strcmp(name, "y700-gpu-acd") || !strcmp(name, "y700-gpu-qmp"))) {
        uint32_t acd = 0;
        *value = PE_parse_boot_argn("y700-gpu-acd", &acd, sizeof(acd)) && acd == 1 ? 1 : 0;
        return true;
    }
    if (gStage == 9 && !strcmp(name, "y700-gpu-dcvs")) {
        uint32_t governor = 0;
        *value = PE_parse_boot_argn("y700-gpu-dcvs-governor", &governor, sizeof(governor)) && governor == 1 ? 1 : 0;
        return true;
    }
    static const char *const kForcedOff[] = {"y700-gpu-dcvs", "y700-gpu-slumber", "y700-gpu-ifpc", "y700-gpu-ahbto", "y700-gpu-irq",
                                              "y700-screenoff", "y700-gpu-r3b", "y700-gpu-r3b-exit-test", "y700-gpu-daily",
                                              "y700-gpu-fullopp", "y700-gpu-governor", "y700-gpu-input-floor",
                                              "y700-gpu-acd", "y700-gpu-qmp"};   // ACD off below stage 9 and without y700-gpu-acd=1
    static const char *const kDefaultOnly[] = {"y700-gpu-perf", "y700-gpu-maxlevel", "y700-gpu-dcvs-min", "y700-gpu-dcvs-max",
                                               "y700-gpu-profile", "y700-gpu-speedbin"};   // profile: annibale (the design profile attaches 332 in S8)
    for (const char *forced : kForcedOff) {
        if (!strcmp(name, forced)) {
            *value = 0;
            return true;
        }
    }
    for (const char *fixed : kDefaultOnly) {
        if (!strcmp(name, fixed)) {
            return false;
        }
    }
    if (PE_parse_boot_argn(name, value, sizeof(*value))) {
        return true;
    }
    if (!strcmp(name, "y700-gpu-trace")) {
        *value = gTraceEnabled;
        return true;
    }
    if (gRunLevel >= 2 && !strcmp(name, "y700-gpu-status")) {
        *value = 2;
        return true;
    }
    return false;
}

int socRead(void *context, uint32_t offset, uint32_t *value)
{
    const Adreno830Window smem = Y700_GPU_WINDOW_SMEM;
    if ((offset & 3) || uint64_t(offset) + 4 > smem.bytes) {
        return 1;
    }
    *value = *reinterpret_cast<volatile const uint32_t *>(static_cast<volatile uint8_t *>(context) + offset);
    return 0;
}

uint32_t measuredSocId(uint32_t *found)
{
    *found = 0;
    const Adreno830Window smem = Y700_GPU_WINDOW_SMEM;
    IODeviceMemory *memory = IODeviceMemory::withRange(smem.phys, smem.bytes);
    IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (memory) {
        memory->release();
    }
    if (!map) {
        return Y700_GPU_SOC_ID;
    }
    Sm8750SocInfoIo io = {reinterpret_cast<void *>(map->getVirtualAddress()), socRead};
    Sm8750SocInfo info = {};
    const Sm8750SocInfoStatus status = Sm8750SocInfoRead(&io, &info);
    map->release();
    if (status != Sm8750SocInfoOk) {
        return Y700_GPU_SOC_ID;
    }
    *found = info.id;
    for (uint32_t id : kSocIds) {
        if (info.id == id) {
            return id;
        }
    }
    return Y700_GPU_SOC_ID;
}

// Y700: the line ring, its logger thread and the synchronous drain, as reference A's board does it (onepluspad-2pro-macos@403128f
// drivers/soc/gpu/PianoA830/board/PianoA830.cpp:280-366 "the line ring", :409-425 and :576-588 the synchronous trace). The core calls
// its hooks where nothing may be printed: the register trace inside its tracer lock with this CPU's interrupts off (TraceLock,
// Adreno830Start.cpp), the status rows under the status block's spin lock (Adreno830Status.cpp adreno830_status_publish). XNU
// panics on console output from an interrupt-disabled context: the first gpu-s2 run (2026-12-13) printed the trace's first line,
// "t g start p1 stop 1", and panicked "Console I/O from interrupt-disabled context" (5aaee9's glue printed straight from the hooks).
// So every hook and every line of this file only copies its text into the ring (a short spin lock with interrupts off and a
// bounded copy, nothing else). Lines are printed in two places, both with gPrintLock held so they keep their order:
//  - boot_progress_trace_sync, which the core calls right after the tracer's lock is given back and before the access its line
//    names (Adreno830Start.cpp traceAccess), and this file after its own lines: it prints only from thread context with interrupts
//    on and preemption enabled, else it leaves the lines to the logger. So the console's last "t" line is the access in flight;
//  - the logger thread, every 5 ms, for whatever was pushed elsewhere (a caller that had interrupts off).
// printf appears nowhere else in this driver; drivers/Y700A830/compile.py checks the objects for it. A full ring drops lines and the
// next print says how many.
enum : unsigned { RingLines = 4096, RingBytes = 192 };
char (*gRingText)[RingBytes] = nullptr;      // IOMalloc'd at the start (too big for the kext's __DATA)
uint32_t gRingHead = 0, gRingTail = 0, gRingDrops = 0, gRingLock = 0;
IOLock *gPrintLock = nullptr;                // one printer at a time (the bring-up thread or the logger)

uintptr_t ringLock()
{
    const uintptr_t irq = uintptr_t(ml_set_interrupts_enabled(FALSE));
    while (__atomic_exchange_n(&gRingLock, 1u, __ATOMIC_ACQUIRE)) {
    }
    return irq;
}
void ringUnlock(uintptr_t irq)
{
    __atomic_store_n(&gRingLock, 0u, __ATOMIC_RELEASE);
    ml_set_interrupts_enabled(boolean_t(irq));
}
// Any context but a primary interrupt handler; never blocks, never prints.
void ringPush(const char *prefix, const char *text)
{
    if (!gRingText || !text) {
        return;
    }
    const uintptr_t irq = ringLock();
    if (gRingHead - gRingTail >= RingLines) {
        gRingDrops++;
    } else {
        char *line = gRingText[gRingHead % RingLines];
        size_t n = 0;
        for (size_t i = 0; prefix && prefix[i] && n < RingBytes - 1; ++i) {
            line[n++] = prefix[i];
        }
        for (size_t i = 0; text[i] && n < RingBytes - 1; ++i) {
            line[n++] = text[i];
        }
        line[n] = 0;
        gRingHead++;
    }
    ringUnlock(irq);
}
bool ringPop(char *out, uint32_t *drops)
{
    const uintptr_t irq = ringLock();
    const bool any = gRingTail != gRingHead;
    if (any) {
        memcpy(out, gRingText[gRingTail % RingLines], RingBytes);
        gRingTail++;
    }
    *drops = gRingDrops;
    gRingDrops = 0;
    ringUnlock(irq);
    return any;
}
// The only place that prints. The caller holds gPrintLock, in thread context with interrupts on. noinline (and syncDrain's): the
// object audit (compile.py) allows printf in drainRing alone and drainRing's callers to be loggerThread and syncDrain alone.
__attribute__((noinline)) void drainRing()
{
    char line[RingBytes];
    uint32_t drops = 0;
    while (ringPop(line, &drops)) {
        if (drops) {
            printf("Y700A830: (%u lines dropped: the ring was full)\n", drops);
        }
        printf("Y700A830: %s\n", line);
    }
    if (drops) {
        printf("Y700A830: (%u lines dropped: the ring was full)\n", drops);
    }
}
bool canPrintHere()
{
    return gPrintLock && gRingText && ml_get_interrupts_enabled() && !ml_at_interrupt_context() && get_preemption_level() == 0;
}
__attribute__((noinline)) void syncDrain()
{
    if (!canPrintHere()) {
        return;   // the logger prints it
    }
    IOLockLock(gPrintLock);
    drainRing();
    IOLockUnlock(gPrintLock);
}
void note(const char *format, ...) __attribute__((format(printf, 1, 2)));
void note(const char *format, ...)
{
    char line[RingBytes];
    va_list ap;
    va_start(ap, format);
    vsnprintf(line, sizeof(line), format, ap);   // formatting into a buffer only, no console
    va_end(ap);
    ringPush("", line);
    syncDrain();
}
uint32_t mibUp(uint64_t bytes)
{
    const uint64_t mib = (bytes + (1ull << 20) - 1) >> 20;
    return mib > 0xffffffffull ? 0xffffffffu : uint32_t(mib);
}
// G10: the paged VM's figures for the MEM row, from the logger thread with gPrintLock not held: pagedStats waits for the VM's lock,
// and a holder of that lock may print (note -> syncDrain takes gPrintLock), so the two locks are never held here together.
// Before S3 has built the VM there is nothing to read.
void samplePaged()
{
    if (!__atomic_load_n(&gPgReady, __ATOMIC_ACQUIRE)) {
        return;
    }
    NativeAdrenoVm *vm = NativeAdrenoGpuContextVm();
    if (!vm || !vm->paged()) {
        return;
    }
    NativeAdrenoVmPagedStats s;
    vm->pagedStats(&s);
    __atomic_store_n(&gPgMapped, mibUp(s.mapped), __ATOMIC_RELAXED);
    __atomic_store_n(&gPgPeak, mibUp(s.mapped_peak), __ATOMIC_RELAXED);
    __atomic_store_n(&gPgCap, mibUp(s.cap), __ATOMIC_RELAXED);
    __atomic_store_n(&gPgTablesKib, uint32_t(s.table_pages * 4u > 0xffffffffull ? 0xffffffffull : s.table_pages * 4u), __ATOMIC_RELAXED);
    const uint64_t refused = s.refused_cap + s.refused_reserve + s.refused_tables;
    __atomic_store_n(&gPgRefused, uint32_t(refused > 0xffffffffull ? 0xffffffffull : refused), __ATOMIC_RELAXED);
    __atomic_store_n(&gPgGrowFail, uint32_t(s.grow_failures > 0xffffffffull ? 0xffffffffull : s.grow_failures), __ATOMIC_RELAXED);
    __atomic_store_n(&gPgSampled, 1u, __ATOMIC_RELEASE);
}
void loggerThread(void *, wait_result_t)
{
    for (unsigned tick = 0;; ++tick) {
        IOLockLock(gPrintLock);
        drainRing();
        IOLockUnlock(gPrintLock);
        if (tick % 200u == 0) {
            samplePaged();   // about once a second, outside gPrintLock
        }
        IOSleep(5);
    }
}
bool startLogger()
{
    if (gRingText) {
        return true;
    }
    gPrintLock = IOLockAlloc();
    char (*text)[RingBytes] = static_cast<char (*)[RingBytes]>(IOMallocZero(size_t(RingLines) * RingBytes));
    if (!gPrintLock || !text) {
        if (text) {
            IOFree(text, size_t(RingLines) * RingBytes);
        }
        if (gPrintLock) {
            IOLockFree(gPrintLock);
            gPrintLock = nullptr;
        }
        return false;
    }
    gRingText = text;
    thread_t thread = nullptr;
    if (kernel_thread_start(loggerThread, nullptr, &thread) != KERN_SUCCESS) {
        return false;   // the ring stays; the synchronous drain still prints from the bring-up thread
    }
    thread_deallocate(thread);
    return true;
}

bool containsTag(const char *haystack, const char *needle)
{
    if (!haystack || !needle || !needle[0]) {
        return false;
    }
    const size_t nlen = strlen(needle);
    for (const char *p = haystack; *p; ++p) {
        if (strncmp(p, needle, nlen) == 0) {
            return true;
        }
    }
    return false;
}

// Y700: our stage numbers (y700-gpu-stage) and the core's S indexes (Adreno830Start.cpp stages[]).
const char *const kStageName[] = {"S0 inputs", "S1 power", "S2 secure CX", "S3 SMMU", "S4 firmware", "S5 GMU", "S6 CP",
                                  "S7 ZAP", "S8 fence/self-test", "S9 publish", "S10 DCVS"};
unsigned stageOf(unsigned s)
{
    return s <= 1 ? 2 : s <= 4 ? 3 : s == 5 ? 4 : s <= 7 ? 5 : s == 8 ? 6 : 9;
}
uint32_t lastOf(unsigned stage)
{
    return stage == 2 ? 1 : stage == 3 ? 4 : stage == 4 ? 5 : stage == 5 ? 7 : stage == 6 ? 8 : 10;
}

}  // namespace

extern "C" void boot_progress_gpu_rows(const char (*rows)[Adreno830StatusRowBytes], unsigned count)
{
    if (!rows || !count) {
        return;
    }
    const char *row3 = (count > 3) ? rows[3] : "";
    if (strncmp(gLastRow0, rows[0], sizeof(gLastRow0)) == 0 &&
        strncmp(gLastRow3, row3, sizeof(gLastRow3)) == 0) {
        return;
    }
    // Y700 (stage 9): once the GPU runs, its rows change every second (counters); one set every 30 s then, as reference A holds
    // running rows back (board/PianoA830.cpp:594-640, 10 s there), so they do not crowd the desktop's lines out of the log.
    static uint64_t runShown = 0;
    const bool running = !strncmp(rows[0], "GPU RUN", 7);
    const uint64_t now = mach_absolute_time();
    uint64_t every = 0;
    nanoseconds_to_absolutetime(30ull * 1000000000ull, &every);
    if (running && !strncmp(gLastRow0, "GPU RUN", 7) && now - runShown < every) {
        return;
    }
    if (running) {
        runShown = now;
    }
    strlcpy(gLastRow0, rows[0], sizeof(gLastRow0));
    strlcpy(gLastRow3, row3, sizeof(gLastRow3));
    ringPush("", rows[0]);   // Y700: through the ring (called under the status block's spin lock)
    if (count > 1 && (containsTag(rows[0], "FAIL") || containsTag(rows[0], "RUN"))) {
        for (unsigned i = 1; i < count && i < 4; ++i) {
            if (!rows[i][0]) {
                continue;
            }
            // G10: the run page's MEM row gets the GPU memory model's figures. Paged: "| paged <mapped>/<cap> MiB peak <MiB>
            // pt <KiB> refused <n> grow <n>" (the core's "pool 0 used 0" then only says no pool is reserved; "vm" is its own
            // rounding of the same mapped bytes). Pool (y700-gpu-mem=pool): "| pool mode". Formatting from plain words only.
            if (i == 2 && !strncmp(rows[i], "MEM pool ", 9)) {
                char line[RingBytes];
                if (__atomic_load_n(&gMemPaged, __ATOMIC_RELAXED) && __atomic_load_n(&gPgSampled, __ATOMIC_ACQUIRE)) {
                    snprintf(line, sizeof(line), "%s | paged %u/%u MiB peak %u pt %u KiB refused %u grow %u", rows[i],
                             __atomic_load_n(&gPgMapped, __ATOMIC_RELAXED), __atomic_load_n(&gPgCap, __ATOMIC_RELAXED),
                             __atomic_load_n(&gPgPeak, __ATOMIC_RELAXED), __atomic_load_n(&gPgTablesKib, __ATOMIC_RELAXED),
                             __atomic_load_n(&gPgRefused, __ATOMIC_RELAXED), __atomic_load_n(&gPgGrowFail, __ATOMIC_RELAXED));
                } else {
                    snprintf(line, sizeof(line), "%s | %s", rows[i],
                             __atomic_load_n(&gMemPaged, __ATOMIC_RELAXED) ? "paged (not sampled yet)" : "pool mode");
                }
                ringPush("  ", line);
                continue;
            }
            ringPush("  ", rows[i]);
        }
    }
}

extern "C" void boot_progress_gpu_event(const char *line)
{
    if (!line || !line[0]) {
        return;
    }
    if (__atomic_fetch_add(&gEventLogged, 1u, __ATOMIC_RELAXED) < 160u) {
        ringPush("gpu ", line);
    }
}

extern "C" void boot_progress_trace(const char *line)
{
    if (!line || !line[0] || !__atomic_load_n(&gTraceEnabled, __ATOMIC_RELAXED)) {
        return;
    }
    ringPush("t ", line);   // Y700: inside the tracer's lock, interrupts off: the ring only
}

extern "C" int boot_progress_trace_enabled(void)
{
    return __atomic_load_n(&gTraceEnabled, __ATOMIC_RELAXED) ? 1 : 0;
}
// Y700: called by the core after the tracer's lock is given back, before the access (Adreno830Start.cpp traceAccess).
extern "C" void boot_progress_trace_sync(void)
{
    syncDrain();
}

extern "C" uint32_t adreno830_board_hang_ms(void)
{
    return __atomic_load_n(&gHangMs, __ATOMIC_RELAXED);
}

extern "C" bool adreno830_qualification_log_ready(void)
{
    return false;
}

/* The secure-call lock word PianoScmLock.h declares (5aaee9 defines it in the same file). */
extern "C" {
volatile uint32_t sm8750_scm_owner = 0;
}

/* Y700: two symbols reference A's core (403128f) takes from reference A's board (board/PianoA830.cpp:51, :69-70), which 5aaee9's older
 * core does not have: the diagnostics switch (off) and the frame timeline ring (off, as there by default). */
extern "C" {
bool erhai_gpu_diagnostics = false;
}
extern "C" ErhaiTraceRing erhai_trace_gpu;
ErhaiTraceRing erhai_trace_gpu = {0, 32768, 0, nullptr};

namespace {
PIANO_SCM_KERNEL_LOCK(gY700ScmLock, PianoScmTagA830, "Y700A830");
}  // namespace

extern "C" void adreno830_board_scm_hold(int take)
{
    if (take) {
        piano_scm_kernel_take(&gY700ScmLock);
    } else {
        piano_scm_kernel_give(&gY700ScmLock);
    }
}

// Y700: the hooks of drivers/Y700A830/core.patch.
extern "C" int y700_gpu_rpmh_kernel(void)
{
    return __atomic_load_n(&gRpmhKernel, __ATOMIC_RELAXED) ? 1 : 0;
}

// P7 (desk5): an unacknowledged perf vote. Always try the lowest level once more; the line is loud on purpose.
extern "C" int y700_gpu_vote_hold_lowest(void)
{
    return 1;
}
extern "C" void y700_gpu_vote_unacked(unsigned wanted, unsigned kept, unsigned now, unsigned result, unsigned last)
{
    char line[RingBytes];
    snprintf(line, sizeof(line), "GPU PERF VOTE NOT ACKNOWLEDGED (level %u, ior %#x): frequency changes end for this boot; %s (level %u, last vote %#x)",
             wanted, result, last == 0 ? "the vote to the lowest level was acknowledged: HELD AT 160 MHz"
                                       : "the vote to the lowest level failed too: FREQUENCY UNKNOWN, no thermal step-down any more",
             now, last);
    (void)kept;
    ringPush("!!! ", line);   // the DCVS service thread: never printed from here (the logger prints it)
}

extern "C" int y700_gpu_recovery_allowed(void)
{
    return 0;   // P3: never in this build (docs/gpu-g2.md)
}

extern "C" void y700_gpu_stage_end(unsigned s, int result, unsigned step, unsigned reason, uint64_t reg, uint64_t value, uint64_t expect)
{
    const char *name = s < sizeof(kStageName) / sizeof(kStageName[0]) ? kStageName[s] : "S?";
    const unsigned stage = stageOf(s);
    if (result) {
        note("%s FAIL: step %#x reason %u ior %#x reg %#llx value %#llx expect %#llx", name, step, reason, unsigned(result),
             (unsigned long long)reg, (unsigned long long)value, (unsigned long long)expect);
        note("stage %u FAIL (at %s); nothing after it runs", stage, name);
        return;
    }
    note("%s PASS", name);
    if (s == lastOf(stage)) {
        note("stage %u PASS", stage);
    }
}

extern "C" IOReturn y700_a830_board_start(unsigned stage)
{
    static uint32_t started = 0;
    if (__atomic_exchange_n(&started, 1u, __ATOMIC_ACQ_REL)) {
        return kIOReturnBusy;
    }
    if ((stage < 2 || stage > 6) && stage != 9) {
        return kIOReturnBadArgument;
    }
    if (!startLogger()) {
        return kIOReturnNoMemory;   // no ring, no logger: nothing is started (Y700A830.cpp logs the return)
    }
    gRunLevel = 2;
    gStage = stage;
    gStop = lastOf(stage);

    uint32_t trace = 0;
    if (PE_parse_boot_argn("y700-gpu-trace", &trace, sizeof(trace))) {
        __atomic_store_n(&gTraceEnabled, trace ? 1u : 0u, __ATOMIC_RELEASE);
    }
    uint32_t hangMs = 0;
    if (PE_parse_boot_argn("y700-gpu-hang-ms", &hangMs, sizeof(hangMs))) {
        if (hangMs >= 1000u && hangMs <= 60000u) {
            __atomic_store_n(&gHangMs, hangMs, __ATOMIC_RELEASE);
        }
    }
    char sender[16] = "";
    if (PE_parse_boot_arg_str("y700-gpu-rpmh", sender, sizeof(sender)) && !strcmp(sender, "kernel")) {
        __atomic_store_n(&gRpmhKernel, 1u, __ATOMIC_RELEASE);
    }

    fillBoard(&gBoard);
    uint32_t smemId = 0;
    gBoard.soc_id = measuredSocId(&smemId);
    Adreno830ParseKnobs(&gBoard, bootArgument, nullptr);
    // Y700 (desk7u): y700-gpu-user-vm=1, reference A's piano-gpu-user-vm (onepluspad-2pro-macos@403128f board/PianoA830.cpp:2122): a
    // BO the pool has no room for comes from pageable, unmapped memory (no permanent kernel mapping) instead of a kernel_task buffer.
    // Off by default, as there.
    uint32_t userVm = 0;
    const bool userVmArg = PE_parse_boot_argn("y700-gpu-user-vm", &userVm, sizeof(userVm)) && userVm == 1;
    // Y700 (task G10): the GPU memory model, reference A's GPU-PAGED P1 (onepluspad-2pro-macos@403128f board/PianoA830.cpp:1447-1457,
    // 2122-2127; the core's paged VM is already in our core, Adreno830Start.cpp stageSmmu, NativeAdrenoGpuContext.cpp bringUp,
    // NativeAdrenoVm.cpp *Paged*): stage 9 (the desktop) runs it by default; y700-gpu-mem=pool keeps the BO pool exactly as before G10
    // (desk7v: defaultPoolMib, 1024 MiB here, kernel-mapped; y700-gpu-user-vm as given), and stages 2..6 always do (their S3 writes
    // stay those of docs/gpu-g2.md). Paged: no BO pool is reserved (1 GiB less of kmem's data range, desk7v's real limit), every
    // user BO is a pageable named entry wired by prepare() with no kernel mapping (the unmapped user path, so it is forced on), the
    // page tables of the same CB0 context are built on demand, and the GPU-mapped bytes of all clients together are capped:
    // y700-gpu-mem-cap-mib=N (256..RAM) or pagedCapMib(max_mem) (reference A f083cd2), of which the render server alone may use the
    // last y700-gpu-mem-ws-reserve-mib (0: the core's 1536). y700-gpu-pt-audit=N: the tick audits the tables every N s (0: never).
    char memMode[16] = "";
    const bool poolAsked = PE_parse_boot_arg_str("y700-gpu-mem", memMode, sizeof(memMode)) && !strcmp(memMode, "pool");
    const bool paged = stage == 9 && !poolAsked;
    uint32_t capMib = 0, capArg = 0, reserveMib = 0, auditS = 0;
    const uint32_t ramMib = uint32_t(max_mem >> 20);
    const bool capGiven = PE_parse_boot_argn("y700-gpu-mem-cap-mib", &capArg, sizeof(capArg)) && capArg >= 256 && capArg <= ramMib;
    capMib = capGiven ? capArg : pagedCapMib(max_mem);
    PE_parse_boot_argn("y700-gpu-mem-ws-reserve-mib", &reserveMib, sizeof(reserveMib));
    if (reserveMib >= capMib) {
        reserveMib = 0;   // the core's 1536 (or a quarter of a smaller cap, NativeAdrenoGpuContext.cpp)
    }
    PE_parse_boot_argn("y700-gpu-pt-audit", &auditS, sizeof(auditS));
    NativeAdrenoMemory::setUnmappedUser(paged || userVmArg);
    __atomic_store_n(&gMemPaged, paged ? 1u : 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&gMemCapMib, paged ? capMib : 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&native_adreno_gpu_mem_paged, paged ? 1u : 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&native_adreno_gpu_mem_cap_mib, paged ? capMib : 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&native_adreno_gpu_mem_reserve_mib, paged ? reserveMib : 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&native_adreno_gpu_pt_audit_s, paged ? auditS : 0u, __ATOMIC_RELEASE);

    note("stage %u: core stages S0..S%u%s; RPMh sender %s", stage, unsigned(gStop), stage == 9 ? " (no stop: the core's running state)" : "",
           gRpmhKernel ? "kernel (piano_rpmh_write_batch)" : "driver (own TCS transaction)");
    note("soc smem=%u board=%u (DT %s) pool=%u MiB ram=%llu MiB fw=%llu/%llu/%llu/%llu",
           smemId, gBoard.soc_id, Y700_GPU_SOC_IDS_TEXT, gBoard.pool_mib,
           (unsigned long long)(max_mem >> 20),
           (unsigned long long)gBoard.gmu_fw.length,
           (unsigned long long)gBoard.sqe_fw.length,
           (unsigned long long)gBoard.aqe_fw.length,
           (unsigned long long)gBoard.zap_fw.length);
    if (paged) {
        note("gpu mem: paged (G10, reference A's GPU-PAGED P1): no BO pool, page tables on demand in CB0, user BOs unmapped; cap %u MiB "
             "(%s; RAM %u MiB), render-server reserve %u MiB, audit every %u s; y700-gpu-mem=pool for the BO pool",
             capMib, capGiven ? "y700-gpu-mem-cap-mib" : "75% of RAM, >= 2 GiB left, 256 MiB steps", ramMib,
             reserveMib ? reserveMib : uint32_t(NativeAdrenoVmPagedReserveDefault >> 20) < capMib ? uint32_t(NativeAdrenoVmPagedReserveDefault >> 20) : capMib / 4,
             auditS);
    } else {
        note("gpu mem: pool (%s): BO pool %u MiB as before G10, user BOs outside it %s", poolAsked ? "y700-gpu-mem=pool" : "stage 2..6",
             gBoard.pool_mib, userVmArg ? "unmapped (y700-gpu-user-vm=1)" : "kernel-mapped");
    }
    note("knobs stop=%d status=%u profile=%u trace=%u irq=%u dcvs=%u perf=%u va=%u maxlevel=%u rails=%u ddr=%u/%u actlr=%#x acd=%u qmp=%u llcc=%u",
           int(gBoard.knobs.stop), gBoard.knobs.status, gBoard.knobs.profile, gBoard.knobs.trace,
           gBoard.knobs.irq, gBoard.knobs.dcvs, gBoard.knobs.perf, gBoard.knobs.va, gBoard.knobs.maxlevel, gBoard.knobs.rails,
           gBoard.knobs.ddr_boot, gBoard.knobs.ddr_floor, gBoard.knobs.actlr, gBoard.knobs.acd, gBoard.knobs.qmp, gBoard.knobs.llcc);

    const IOReturn rc = adreno830_start(&gBoard);
    if (paged && rc == kIOReturnSuccess) {
        __atomic_store_n(&gPgReady, 1u, __ATOMIC_RELEASE);   // G10: the logger may sample the VM from now on
    }
    note("adreno830_start returned %#x: stages up to %u %s", rc, stage, rc == kIOReturnSuccess ? "PASS" : "FAIL");
    return rc;
}

// ---- the macOS accelerator (G7/G8, y700-gpu-stage=9) ------------------------------------------------------------------------------
// Reference A's (onepluspad-2pro-macos@403128f drivers/soc/gpu/PianoA830/board/PianoA830.cpp:2402-2463) with its personality
// (native tooling k27/kext/PianoA830.json "AGXAccelerator", in drivers/Y700A830/Y700A830.json): Metal's discovery watches
// IOServiceMatching("IOAccelerator"); IOGPU's +[IOGPUMetalDevice registerAcceleratorService:] loads <MetalPluginName>.bundle from
// /Library/GPUBundles and takes MetalPluginClassName. The personality matches NativeAdrenoGpuPublished, which S9's
// native_adreno_publish registers, so nothing of this runs before S9 has passed. Opens go to native_adreno_new_user_client (ABI v2,
// type 0x4147). Its lines go into the ring only (never printed from here: property reads come in any context).
class AGXAccelerator : public IOAccelerator {
    OSDeclareDefaultStructors(AGXAccelerator)
public:
    bool start(IOService *provider) override;
    IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties, IOUserClient **handler) override;
    OSObject *copyProperty(const OSSymbol *key) const override;
    OSObject *copyProperty(const OSString *key) const override;
    OSObject *copyProperty(const char *key) const override;
};

OSDefineMetaClassAndStructors(AGXAccelerator, IOAccelerator)

bool AGXAccelerator::start(IOService *provider)
{
    if (!IOAccelerator::start(provider)) {
        return false;
    }
    registerService();
    char line[RingBytes];
    snprintf(line, sizeof(line), "Metal accelerator AGXAccelerator on %s (MetalPluginName NativeAdrenoMetal)", provider->getName());
    ringPush("", line);
    return true;
}

IOReturn AGXAccelerator::newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties, IOUserClient **handler)
{
    uint32_t limit = 0;   // y700-gpu-metal-opens: connections ever granted to the plugin (0 = no limit), as piano-gpu-metal-opens
    PE_parse_boot_argn("y700-gpu-metal-opens", &limit, sizeof(limit));
    const IOReturn r = native_adreno_new_user_client(this, owningTask, securityID, type, properties, handler, limit);
    static uint32_t logged = 0;
    if (__atomic_fetch_add(&logged, 1u, __ATOMIC_RELAXED) < 96u) {
        char name[24] = {}, line[RingBytes];
        proc_selfname(name, sizeof(name));
        snprintf(line, sizeof(line), "%s opens AGXAccelerator type %#x: %#x", name, unsigned(type), unsigned(r));
        ringPush("", line);
    }
    return r;
}

static OSObject *notePropertyRead(const char *key, OSObject *value)
{
    native_adreno_note_property_read(key);
    static uint32_t logged = 0;
    if (key && (!strcmp(key, "MetalPluginName") || !strcmp(key, "MetalPluginClassName")) &&
        __atomic_fetch_add(&logged, 1u, __ATOMIC_RELAXED) < 160u) {
        char name[24] = {}, line[RingBytes];
        proc_selfname(name, sizeof(name));
        const OSString *string = OSDynamicCast(OSString, value);
        snprintf(line, sizeof(line), "%s reads %s = %s (pid %d)", name, key, string ? string->getCStringNoCopy() : (value ? "present" : "absent"),
                 proc_selfpid());
        ringPush("", line);
    }
    return value;
}

OSObject *AGXAccelerator::copyProperty(const OSSymbol *key) const
{
    return notePropertyRead(key ? key->getCStringNoCopy() : nullptr, IORegistryEntry::copyProperty(key));
}

OSObject *AGXAccelerator::copyProperty(const OSString *key) const
{
    return notePropertyRead(key ? key->getCStringNoCopy() : nullptr, IORegistryEntry::copyProperty(key));
}

OSObject *AGXAccelerator::copyProperty(const char *key) const
{
    return notePropertyRead(key, IORegistryEntry::copyProperty(key));
}
