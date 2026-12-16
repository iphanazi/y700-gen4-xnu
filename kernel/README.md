<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Patches to Apple's XNU

These patches modify Original Code of Apple's XNU, version `xnu-12377.121.6`, which is under the **Apple Public Source License 2.0** (`../LICENSES/APSL-2.0.txt`).
So are the patches. Beside each lies a `.license` file with our notice, the files it changes and the date of the change. `0002` is the exception: it
changes a build script of the reference, not XNU.

Base: yzddmr6/onepluspad-2pro-macos 403128f (XNU 12377.121.6 plus its 134 patches). `tools/setup-port.sh` makes the worktree with all of them but 0002.
To change the kernel: commit in the `xnu/` of `tools/agent-setup.sh`, `git format-patch`, copy the patch here, run `agent-setup.sh` again.

- `0001-console-keep-16-voted-copies-of-the-log.patch`: XNU. The log survives a reset in 16 copies (`log-copies=`).
- `0003-arm64-leave-RPMh-alone-unless-sleep-is-asked-for.patch`: XNU. `piano_sleep_init` mapped and read the RPMh, GCC and DISPCC registers
  before it looked at `piano-sleep`. It only read them, but a first boot on another board has no reason to.
- `0002-build-standalone-layout.patch`: the reference's build script, for a kernel without a collection. Its kernel is linked into the gaps of a
  macOS kernel collection and asserts in `arm_vm_init` when booted alone. Not used since `tools/mkcollection.py` links a collection.
- `0004-exec-start-a-memory-root-disk-without-the-SystemOS-and-D.patch`: XNU. With `rd=md0` process 1 starts without the reference's SystemOS
  and Data mounts, which panic when their volumes are missing. Other boots are unchanged.
- `0005-arm64-stop-the-kernel-on-purpose-to-test-the-reset.patch`: XNU. `reset-test=hang` stops every core 20 s into the boot and counts the
  seconds until the reset; after 90 s it resets by itself. `reset-test=panic` panics. Without the argument nothing changes.
- `0006-arm64-start-the-secondary-CPUs-one-at-a-time-with-a-.patch`: XNU. `smp-mask=MASK` names the cores that may start. Each secondary core is
  started alone and waited for, with a log line before and after; after one that does not arrive no other is started.
- `0050-vm-take-CPUs-that-could-do-52-bit-addresses.patch`: XNU. The DEVELOPMENT kernel panicked in `vm_sanitize_addr_size()` on CPUs that report 52-bit
  virtual addresses, such as QEMU's `-cpu max`. The kernel itself uses 39 bits; that is now checked at compile time.
- `0052-arm64-y700-wfe-0-and-y700-delay-spin-us-N-for-short-.patch`: XNU. `y700-wfe=0`: the busy waits (`machine_delay_until`, the lock
  waits of `wait_for_event()`, the pmap disconnect wait, ulock's spin, the debugger and stackshot waits, the serial poll) spin instead of waiting
  in WFE, for a hypervisor that blocks a vCPU in WFE until the next interrupt. `y700-delay-spin-us=N`: before ArmCpu registers a CPU (idle
  latency 0) delays shorter than N us spin instead of blocking on a timer (a `delay(10)` then took 290 ms in the emulator). `y700-delay-test=1`
  logs `y700-delay-test:` lines: one WFE, `delay(10)`, `delay(50)`, an early `delay(10)`, a WFE woken by another CPU's store. Without these
  arguments nothing changes.
- `0051-stderr-log-2-the-same-without-launchd-s-own-lines.patch`: XNU. `stderr-log=2` shows what processes write to stdout and stderr like
  `stderr-log=1`, but not launchd's, which are in the log already: with `=1` they fill the log area twice.
- `0070-arm64-the-native-drivers-shared-lock-words-defined-o.patch`: XNU. The lock words our native drivers share (GCC votes, AOSS
  mailbox, apps SMMU, the WCN PMU rails, SPMI), defined once in `piano_pm.c`, so that Y700A830, Y700Wifi, Y700Touch and Y700Usb import one
  copy each. The kernel itself takes none of them.
