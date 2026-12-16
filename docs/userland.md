<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Apple's user space from the restore RAM disk

Apple's restore RAM disk (macOS 27.3, 26C5035r) is a plain APFS volume of 368 MiB with `launchd`, `bash` and the usual commands, and no graphics. It is the
smallest disk on which Apple's own programs can be tried. `tests/restore.sh` boots it in the emulator.

## What was in the way

**Ignition.** Apple's `dyld` first runs Ignition for process 1, which looks for a boot manifest that a memory disk does not have, and stops: the last line
is `libignition: 1:   halt after stage  : n/a`. `dyld` skips it when bit 8 is set in the dyld flags of the commpage, the page that the kernel shares with
every program. The kernel has a boot argument `dyld_flags=`, but writes it to the commpage only when somebody sets the sysctl, so process 1 never saw it.
`kernel/0010` writes it before process 1 starts, only for a memory root disk and only when the argument is there. Use `dyld_flags=8`. The patch is inside a
part of the kernel that exists only in development builds, the only kind we build.

**The restore program.** `launchd` starts `/usr/local/bin/restored_external` at boot. It erases and restores disks. In the first boot past Ignition it did
start in the emulator, which has no disk except the memory disk. `tools/apple-image.py bash` therefore puts our job in the place of its job and deletes the
program from the copy. The second line of defence stays: no storage driver in a kernel that boots an Apple disk.

**kernelmanagerd.** It needs a temporary folder, the disk is read-only, so it exits with `Failed to initialize temporary directory: 5 Input/output error`.
Its job has `PanicOnConsecutiveCrash`, so `launchd` is asked to panic when it happens again and again (we have not waited for that). The copy has no such
job. BaseSystem will need a writable temporary folder (tmpfs) before it starts.

## What works

With one core and with eight, `launchd` starts `/bin/bash` as root, and `bash` starts `ls`, `mount` and `sysctl`. The root is `/dev/md0`, read-only.

Programs start slowly in the emulator: about 4 to 10 s each, because this disk has no shared cache of libraries and `dyld` loads every library from its file.

## Useful boot arguments

| Argument | Effect |
|---|---|
| `dyld_flags=8` | skip Ignition |
| `stderr-log=1` | every line a program writes to its output or error output goes to the kernel log, with its pid and name. Long logs; what goes to `/dev/console` is in the log without it |
| `exec-log=1` | the end of every process in the kernel log |
| `piano-reset-after=300` | on the tablet: 60 s are too short for user space |
