# SPDX-License-Identifier: MIT AND BSD-2-Clause-Patent
import sys, pathlib
N = pathlib.Path(sys.argv[1])
def edit(rel, old, new, count=1):
    p = N / rel; s = p.read_text()
    if s.count(old) != count: sys.exit(f'{rel}: anchor found {s.count(old)} times: {old[:70]!r}')
    p.write_text(s.replace(old, new))
(N / 'adreno830/Y700Hooks.h').write_text('''/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* UniXNU-y700 (task G2, docs/gpu-g1.md section 2.2): the hooks the Y700 port adds to the core. drivers/Y700A830/core.patch calls them;
 * drivers/Y700A830/Y700A830Board.cpp defines them. The core itself is reference A's (onepluspad-2pro-macos@403128f
 * drivers/soc/gpu/PianoA830 = UniXNU-xiaomipad8pro 5ba8df86, the core 5aaee9 builds), unchanged apart from these calls. */
#ifndef Y700_HOOKS_H
#define Y700_HOOKS_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* P1: nonzero = RPMh writes go through the kernel's piano_rpmh_write_batch (boot argument y700-gpu-rpmh=kernel); 0 (default) = the
 * driver's own sender (transact() under the DRV-2 lock), which does not start the kernel's RPMh initialisation (kernel/0003). */
int y700_gpu_rpmh_kernel(void);
/* P3: nonzero = the recovery may run. 0 in task G2's build: no recover(), no runPending(), no tier probe, no self-test recovery. */
int y700_gpu_recovery_allowed(void);
/* The end of each stage the core ran: S index, its result and failure record (for the board's PASS/FAIL lines). */
void y700_gpu_stage_end(unsigned stage, int result, unsigned step, unsigned reason, uint64_t reg, uint64_t value, uint64_t expect);
/* P7 (desk5): a GPU perf vote the GMU did not acknowledge (annibale then ends the frequency changes for the boot). Nonzero from
 * y700_gpu_vote_hold_lowest = try one last vote to the lowest level first. y700_gpu_vote_unacked reports what happened: the level
 * wanted, the level acknowledged last, the level now (1 when the last vote went through), the failed vote's result and the last one's. */
int y700_gpu_vote_hold_lowest(void);
void y700_gpu_vote_unacked(unsigned wanted, unsigned kept, unsigned now, unsigned result, unsigned last);
#ifdef __cplusplus
}
#endif
#endif
''')
# P1.
edit('adreno830/platform/sm8750/Sm8750Rpmh.c', '''    for (unsigned i = 0; i < n; i++)
        if (!command_ok(&cmds[i]))
            return Sm8750RpmhArgument;
#ifdef ADRENO830_MACOS
    if (!response) {''', '''    for (unsigned i = 0; i < n; i++)
        if (!command_ok(&cmds[i]))
            return Sm8750RpmhArgument;
#ifdef ADRENO830_MACOS
    /* UniXNU-y700 (P1): the kernel's sender only with y700-gpu-rpmh=kernel; by default the driver's own transact() below, under the
     * DRV-2 lock, so the kernel's RPMh initialisation (kernel/0003 keeps it off) is not started. */
    if (!response && y700_gpu_rpmh_kernel()) {''')
edit('adreno830/platform/sm8750/Sm8750Rpmh.c', '#include "Sm8750Rpmh.h"\n', '#include "Sm8750Rpmh.h"\n#include "Y700Hooks.h"   /* UniXNU-y700 */\n')
# P6.
edit('adreno830/platform/sm8750/Sm8750GpuPower.c', '    GdscSwCollapse = 1u << 0, GdscRetainFf = 1u << 11, GdscPwrOn = 1u << 31, GdscPowerDownComplete = 1u << 15,',
     '    GdscSwCollapse = 1u << 0, GdscRetainFf = 1u << 11, GdscPwrOn = 1u << 31, GdscPowerDownComplete = 1u << 15,\n'
     '    GdscPowerUpComplete = 1u << 16,         /* UniXNU-y700 (P6): CFG_GDSCR POWER_UP_COMPLETE */')
edit('adreno830/platform/sm8750/Sm8750GpuPower.c', '''static const uint32_t critical_cbcrs[] =''', '''/* UniXNU-y700 (P6): after GDS_HW_CTRL PWR_ON, CFG_GDSCR POWER_UP_COMPLETE (bit 16) before the next GPU_CC access, as reference A's
 * e96b233 does (docs/gpu-plan.md, section 1); an all-ones read (an unclocked block) never counts as done. 2 ms, 1 us apart. */
static Sm8750GpuPowerStatus cx_power_up_complete(Ctx *c)
{
    for (unsigned spent = 0;; spent++) {
        uint32_t value;
        Sm8750GpuPowerStatus s = rd(c, Sm8750GpuGpuCc, CxCfgGdscr, &value);
        if (s)
            return s;
        if (value != UINT32_MAX && (value & GdscPowerUpComplete))
            return Sm8750GpuPowerOk;
        if (spent == 2000)
            return Sm8750GpuPowerTimeout;
        if ((s = wait_us(c, 1)))
            return s;
    }
}

static const uint32_t critical_cbcrs[] =''')
edit('adreno830/platform/sm8750/Sm8750GpuPower.c', '''        (s = poll(c, Sm8750GpuGpuCc, CxGdsHwCtrl, GdscPwrOn, GdscPwrOn, 2000)) || (s = wait_us(c, 1)) ||
        (s = update(c, Sm8750GpuGpuCc, CxGdscr, GdscRetainFf, GdscRetainFf)))''',
'''        (s = poll(c, Sm8750GpuGpuCc, CxGdsHwCtrl, GdscPwrOn, GdscPwrOn, 2000)) || (s = cx_power_up_complete(c)) ||
        (s = wait_us(c, 1)) || (s = update(c, Sm8750GpuGpuCc, CxGdscr, GdscRetainFf, GdscRetainFf)))''')
# P4.
edit('adreno830/Adreno830Start.cpp', '''    if(Sm8750ScmWaitqInfo(&d->scm,&queues,&intid,&info)!=Sm8750ScmOk || intid<32 || intid>=1020)intid=b->irq_scm_waitq;
''', '''    if(Sm8750ScmWaitqInfo(&d->scm,&queues,&intid,&info)!=Sm8750ScmOk || intid<32 || intid>=1020)intid=b->irq_scm_waitq;
    intid=0;   /* UniXNU-y700 (P4): never attach TrustZone's wait-queue interrupt; GET_WQ_CTX is polled every 1 ms */
''')
# P5.
edit('adreno830/Adreno830Start.cpp', '        if(fatal || attempt>=3)return r;\n',
     '        if(fatal || attempt>=1)return r;   /* UniXNU-y700 (P5): one GMU cold boot, no forceOff() and no retry */\n')
# P3.
edit('adreno830/Adreno830Start.cpp', '    env.recovery=nullptr;env.recover=selfTestRecover;\n',
     '    env.recovery=nullptr;env.recover=y700_gpu_recovery_allowed()?selfTestRecover:nullptr;   /* UniXNU-y700 (P3) */\n')
edit('adreno830/Adreno830Start.cpp', '''#if defined(ADRENO830_MACOS) && !defined(ADRENO830_HOST_TEST)
    TierProbe tier{d};
    NativeAdrenoMemory::qualifyTier(d->gpu_context.outputBits(),native_adreno_wc_enabled,
        b->knobs.coherent==2 || d->selftest.coherence.level>=A830CoherenceFull,tierProbe,&tier,tierProbeLine);
    if(tier.blocked)
        return refuse(f,A830S8StepStart,A830ReasonSmmuFault,ProbeIova,0,0,kIOReturnIOError);
#endif''', '''#if defined(ADRENO830_MACOS) && !defined(ADRENO830_HOST_TEST)
    if(y700_gpu_recovery_allowed()) {   /* UniXNU-y700 (P3): the tier probe calls recover() (tierProbe), so it runs only with the recovery */
    TierProbe tier{d};
    NativeAdrenoMemory::qualifyTier(d->gpu_context.outputBits(),native_adreno_wc_enabled,
        b->knobs.coherent==2 || d->selftest.coherence.level>=A830CoherenceFull,tierProbe,&tier,tierProbeLine);
    if(tier.blocked)
        return refuse(f,A830S8StepStart,A830ReasonSmmuFault,ProbeIova,0,0,kIOReturnIOError);
    }
#endif''')
edit('adreno830/Adreno830Start.cpp', '    recovery.enabled=true;   /* M10: a global loss is recovered first */\n',
     '    recovery.enabled=y700_gpu_recovery_allowed()!=0;   /* UniXNU-y700 (P3); upstream: true (M10) */\n')
# P2.
edit('adreno830/Adreno830Start.cpp', '    d->irq.attachCxHost(b->irq_cx_host);\n    return kIOReturnSuccess;\n',
     '    (void)b->irq_cx_host;   /* UniXNU-y700 (P2): no attachCxHost (INTID 112 is not in the tablet\'s tree; it writes CX_MISC interrupt registers) */\n    return kIOReturnSuccess;\n')
# Stage-end hook (logging only).
edit('adreno830/Adreno830Start.cpp', '''        traceStageEnd(stage,result,failure,elapsed,stop);
''', '''        traceStageEnd(stage,result,failure,elapsed,stop);
        y700_gpu_stage_end(stage,int(result),failure.step,failure.reason,failure.reg,failure.value,failure.expect);   /* UniXNU-y700 */
''')
edit('adreno830/Adreno830Start.cpp', '#include "Adreno830Start.h"\n', '#include "Adreno830Start.h"\n#include "Y700Hooks.h"   /* UniXNU-y700 */\n')
# P3 in the recovery itself (A830Recovery.cpp).
edit('adreno830/A830Recovery.cpp', '#include "A830Recovery.h"\n', '#include "A830Recovery.h"\n#include "Y700Hooks.h"   /* UniXNU-y700 */\n')
edit('adreno830/A830Recovery.cpp', 'IOReturn A830Recovery::runPending()\n{\n',
     'IOReturn A830Recovery::runPending()\n{\n'
     '    /* UniXNU-y700 (P3): no recovery unless the board allows it: the report is dropped, nothing is read or written. */\n'
     '    if(!y700_gpu_recovery_allowed()) {__atomic_store_n(&pendingCause_,uint8_t(A830FaultNone),__ATOMIC_RELEASE);return A830ReturnNotResponding;}\n')
edit('adreno830/A830Recovery.cpp', 'IOReturn A830Recovery::recover(uint8_t cause,uint64_t detail)\n{\n',
     'IOReturn A830Recovery::recover(uint8_t cause,uint64_t detail)\n{\n'
     '    if(!y700_gpu_recovery_allowed())return A830ReturnNotResponding;   /* UniXNU-y700 (P3) */\n')
edit('adreno830/A830Recovery.cpp', 'IOReturn A830Recovery::recoverLocked(uint8_t cause,uint64_t detail)\n{\n',
     'IOReturn A830Recovery::recoverLocked(uint8_t cause,uint64_t detail)\n{\n'
     '    if(!y700_gpu_recovery_allowed()) {__atomic_store_n(&running_,false,__ATOMIC_RELEASE);return A830ReturnNotResponding;}   /* UniXNU-y700 (P3) */\n')
# P7 (desk5): an unacknowledged perf vote is reported loudly, and one last vote to the lowest level is tried before the changes end.
edit('adreno830/A830Dcvs.cpp', '#include "A830Dcvs.h"\n', '#include "A830Dcvs.h"\n#include "Y700Hooks.h"   /* UniXNU-y700 */\n')
edit('adreno830/A830Dcvs.cpp', '''            stopped_=true;stats_.votesStopped=true;
            power_->setTarget(level_,bus_);
            return;''', '''            stopped_=true;stats_.votesStopped=true;
            /* UniXNU-y700 (P7): reported, and one last vote to the lowest level (160 MHz) before the changes end. */
            const uint8_t kept=level_;
            IOReturn last=A830ReturnNotResponding;
            if(y700_gpu_vote_hold_lowest()) {   /* also when level_ is 1: the unacknowledged vote may still have taken effect */
                const uint8_t lowBus=busOf(1);
                power_->lock();
                last=power_->phase()==A830PowerActive?ops_.perfVote(ops_.context,1,annibale_?uint32_t(lowBus):lowBus|A830_HFI_BW_NO_AB)
                                                      :A830ReturnNotResponding;
                if(last==kIOReturnSuccess)power_->noteVoted(1,lowBus);
                power_->unlock();
                if(last==kIOReturnSuccess) {account(now);level_=1;bus_=lowBus;}
            }
            y700_gpu_vote_unacked(level,kept,level_,unsigned(result),unsigned(last));
            power_->setTarget(level_,bus_);
            return;''')
# P8 (desk5, Codex): the AOSS QMP message only while the GPU holds the mailbox lock word; after the 3 s wait it is not sent (fail
# closed: ACD stays off and the GPU stays under the 342 MHz cap).
edit('adreno830/Adreno830Start.cpp', '''            const int rc=Sm8750AossQmpSendAcdState(&d->qmp,b->knobs.acd?1:0);
            if(qmpLocked) {''', '''            const int rc=qmpLocked?Sm8750AossQmpSendAcdState(&d->qmp,b->knobs.acd?1:0):int(Sm8750AossQmpBusy);   /* UniXNU-y700 (P8) */
            if(qmpLocked) {''')
# P9 (task WF, kernel/0070): the GCC vote and AOSS mailbox lock words are the kernel's, one copy for every native kext (Y700Wifi,
# Y700Touch, Y700Usb take them too); the weak definitions here would be the GPU's own copies. (The DRV-2 word is already extern with
# ADRENO830_MACOS: Sm8750Rpmh.c defines it weak only without it.)
edit('adreno830/platform/sm8750/Sm8750GpuPower.c', '__attribute__((weak)) volatile uint32_t sm8750_gcc_vote_owner;\n',
     'extern volatile uint32_t sm8750_gcc_vote_owner;   /* UniXNU-y700 (P9): the kernel word (kernel/0070), not a weak copy */\n')
edit('adreno830/Adreno830Start.cpp', 'extern "C" {__attribute__((weak)) volatile uint32_t sm8750_aoss_qmp_owner;}\n',
     'extern "C" {extern volatile uint32_t sm8750_aoss_qmp_owner;}   /* UniXNU-y700 (P9): the kernel\'s word (kernel/0070) */\n')
print('patched')
