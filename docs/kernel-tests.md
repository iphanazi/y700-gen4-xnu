<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Kernel tests: boot path, memory, the memory root disk, several cores, a kernel that stops

These are the first tests of a kernel on the tablet, from December 2026. They need no driver and touch no storage but `\y700\run\` on the SD card.
`tools/bundle.sh`, `tests/*.sh` and `tools/on-tablet.sh` are run as [BUILD.md](BUILD.md) describes.

## Two ways to start a kernel

**From the SD card.** Lenovo's bootloader -> Aloha UEFI (EDK II, in `boot_a`) -> GRUB on the SD card -> `loader/run.efi`. GRUB runs it through the
guarded entry in `loader/custom-run.cfg`; every other boot goes to the Linux on the same card.

`run.efi` runs on two consecutive boots. The first does the test named in `\y700\run\mode`; the second saves the retained log area to the card, after
which GRUB boots Linux again. Each boot first writes its marker (`ran`, then `done`) and checks it, so a hang or reset later on cannot repeat it. What
remains: a hang in the firmware while the card is opened or the marker is written repeats after the 3 minute UEFI watchdog, until `y700/run/go` is
deleted from the card on another computer. Modes:

- `retain`: fill the log area with a pattern, reset through UEFI. On the tablet about 4 % of the bits decayed (1->0 7.5 %, 0->1 0.65 %).
- `bite`: arm the Gunyah hypervisor watchdog and hang on purpose. On the tablet it reset 22 s later.
- `xnu`: load `BOOT.BIN` (kernel and Apple device tree from `tools/mkadt.py`) and enter it (`loader/xnu.h`). It arms the watchdog for 30/32 s
  first and refuses to start without it.
- `speed`: read the card, to see how fast the firmware is.

**With `fastboot boot`.** Lenovo's bootloader starts the kernel from RAM, sent over USB: [fastboot.md](fastboot.md). This needs an unlocked bootloader
and is how every later test was done.

## Memory

`tools/y700-memory.py` builds `data/y700-memory.json` from the UEFI map in `data/probe-20261211.txt` and the live device tree (not in the repository).
The kernel gets 0x880000000..0xc00000000 minus its holes. The log area is 0xaff800000, 8 MiB, excluded from the kernel's memory: 0 pstore ring
(64 KiB), 0x10000 sixteen copies of 0x7ef00 bytes with the odd ones inverted (`kernel/0001-*.patch`, decoded by `tools/logdec.py`), 0x7ff000 the
loader's page. `tools/bundle.sh` takes the layout from this repository's `data/`, so that addresses and layout cannot be of different versions.

## Does the tablet come back from a kernel that stopped?

`bite` showed the watchdog working before the kernel starts, not after it took over. `tools/bundle.sh y700 "reset-test=hang"` makes the bundle that
checks this (mode `xnu`): 20 s into the boot every core masks its interrupts and stops. The second boot prints `seconds alive after the kernel
stopped`: about 31 means the watchdog reset the tablet, 90 that it did not and the kernel's own PSCI reset had to. `reset-test=panic` checks the
reset after a panic. `tests/stop.sh` runs both in QEMU, where there is no watchdog and the hang must end at 90. On the tablet (2026-12-11, one core) the
watchdog reset it 32 s after the hang, and it reset itself at once after the panic. A hang with more than one core has not been tried there.

## Memory root disk

`tools/mkramdisk.sh` (in the container) builds a 4 MiB HFS+ volume whose `/sbin/launchd` is `ramdisk/init.c`, a static test program of our own,
and the trust cache that lets AMFI run it. Nothing in it comes from Apple. `DISK=out/root tools/bundle.sh qemu|y700` puts both behind the
kernel in `BOOT.BIN` and adds `rd=md0`; the loader fills in `RAMDisk` and `TrustCache` in `/chosen/memory-map`. The reference's kernel insists on its
SystemOS and Data volumes before process 1; `kernel/0004-*.patch` skips them for `rd=md0`.

Process 1 checks mounting, remounting read-write, file I/O, fork, exec, wait and timers, prints a `Y700 init:` line for each, then
`ALL STEPS DONE` and a line every 10 s. Secondary cores start only with the boot argument `sheng-smp=1`
(`tools/bundle.sh qemu "sheng-smp=1"`, emulator option `-smp 8`). `tests/disk.sh` boots all of this in QEMU. On the tablet (2026-12-11, one
core) every step was `ok`, with 14635 MiB of memory, until the timed reset at 60 s. For more cores follow the steps below.

**APFS, the size of Apple's restore RAM disk (368 MiB).** `tools/mkapfs.sh HOST` on a Mac makes the disk with macOS itself, with the same test program and
a 256 MiB file of known content, and puts it on the build host; `DISK=out/apfs tools/bundle.sh qemu` bundles it and `tests/apfs.sh` boots it in an
emulator with 6 GiB. Run `mkapfs.sh` again after every change of `ramdisk/init.c`. The root is read-only in this test. Not on
the tablet yet: the bundle has 471 MiB and the card's FAT partition has too little room.

## More than one core

`sheng-smp=1` lets the kernel's ArmCpu driver start the secondary cores; `smp-mask=MASK` (`kernel/0006-*.patch`) limits it to the cores whose bit is
set. Bits 0 to 5 are the first cluster (MPIDR 0x0 to 0x500), 6 and 7 the second (0x10000, 0x10100), the same as in the tablet's live device
tree. The boot core always runs. Run the steps in this order on the tablet, the next one only after the last one printed `ALL STEPS DONE` and
the tablet reset itself:

| Step | Cores | Build the bundle with |
|---|---|---|
| 0 | boot core only | `DISK=out/root tools/bundle.sh y700` |
| 1 | 0 1 | `DISK=out/root tools/bundle.sh y700 "sheng-smp=1 smp-mask=0x3"` |
| 2 | 0 1 6, the first of the second cluster | `DISK=out/root tools/bundle.sh y700 "sheng-smp=1 smp-mask=0x43"` |
| 3 | 0 to 5 | `DISK=out/root tools/bundle.sh y700 "sheng-smp=1 smp-mask=0x3f"` |
| 4 | all | `DISK=out/root tools/bundle.sh y700 "sheng-smp=1 smp-mask=0xff"` |

Do not use XNU's own `cpus=` and `cpumask=`: they also shrink the topology, and this kernel panics when only one kind of cluster is left
(`cpus=2` and `cpumask=0x3f` both did in QEMU).

How a core starts: ArmCpu registers the cores in ascending order. For each, XNU calls `cpu_start`, and ArmCpu writes the reset code back to memory
and calls PSCI `CPU_ON` (0xc4000003, SMC on the tablet) with the core's MPIDR and the physical address of XNU's reset vector. The core finds its
data by MPIDR, turns its MMU on, sets up its interrupt controller frame and is up when it has taken an interrupt it sent to itself.
Before the patch XNU did not wait for that, nothing was logged, and a core that never came was silently left out. ArmCpu's own line
`ArmCpu: ... secondary cores running` is printed before the first core is started, so it always says 0 and means nothing.

Read the `smp:` lines in the saved log. A good core gives three: `calling CPU_ON`, `CPU_ON returned 0`, `arrived after N ms`. Otherwise:

| Last `smp:` line of a core | What it means |
|---|---|
| `calling CPU_ON` | the call never came back: the boot core is stuck in the hypervisor or the secure firmware |
| `CPU_ON returned 0` | the whole kernel stopped while the new core was starting |
| `STUCK after 0 ms` | the firmware refused; `CPU_ON returned` has the PSCI error (-2 no such core, -4 already on) |
| `STUCK ... in the kernel no` | it never reached the kernel's C code. `AFFINITY_INFO` 2 or 1: the firmware has not let it go. 0: it has, so the core stopped in the reset code (EL1, MMU off) or the firmware is wrong about it |
| `STUCK ... in the kernel yes` | it stopped in the kernel. ArmCpu step 5 fail 1: wrong MPIDR, fail 2: no interrupt controller frame (it is parked), step 7: it runs but its own interrupt did not come |

A kernel thread starts the cores, and nothing makes process 1 wait for it: in the first `cores3` run on the tablet both cores arrived only after the
test program had looked for them. So it now first waits up to 10 s for as many cores as the boot arguments ask for
(`waited N ms for the cores, 3 of 3 active`).

Writing a log line to the tablet's screen seems to keep a core busy for about 80 ms. In the first `cores6` run all six cores arrived, but in the one
round of children none ran on core 0. So the program now repeats the round until every core has had one, for up to 5 s, and prints how many it took
(`rounds: N`, more than 1 is fine). A child that does not start, crashes or hangs is a `FAILED` line and the run does not pass. `init-break=1` to `3`
makes that happen on purpose, for `tests/smp.sh`.

Go by the `smp:` lines and `children ran on CPUs`, not by `CPUs 8 configured, N active`: XNU counts a core as active before ArmCpu has checked it,
so a parked core is counted too.

After a stuck core the boot goes on with the cores that arrived, so `piano-reset-after` should still reset the tablet at 60 s. What can still block
without a limit: `CPU_ON` itself (XNU's processor start locks are held then), the loops in the reset code, and a cross call to a core that
stopped after it arrived. For these only the timed reset, if another core still runs its timer, or the Gunyah watchdog is left.

`tests/smp.sh 3` runs steps 1 to 4 in QEMU, three times each, and four failures: a core that is missing, one that stops before the kernel, one
without an interrupt controller frame, and a `CPU_ON` that never returns (there the boot stops too). QEMU cannot show: the real MPIDRs (its cores
are 0 to 7 in one hardware cluster, so step 2 does not test the start of a second cluster), caches and memory order, the SMC path through
Gunyah and the secure firmware, core power, or whether the watchdog and the timed reset work with a core stuck. On the tablet (2026-12-11) steps 1
to 4 passed: all eight cores arrive within 1 ms and run processes. A stuck core has not been seen or tried there.
