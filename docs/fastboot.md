<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Starting the kernel with `fastboot boot`

A second way onto the tablet once its bootloader is unlocked: Lenovo's own bootloader (ABL) starts our kernel from RAM, sent over USB. Nothing is
written to the tablet. The first way (Aloha UEFI in `boot_a`, GRUB, `run.efi`) stays as it is and still collects the log afterwards.

## What ABL does with the image

How the three upstream projects do it, and what this tablet's ABL is known to accept:

| | Reference A (OnePlus Pad 2 Pro, SM8750) | tb322fc / TAY (this tablet) | ours |
|---|---|---|---|
| boot image header | v2, with ABL's device tree inside | v4 (mkbootimg v3 relabelled), no ramdisk | v4, no ramdisk, empty command line |
| kernel | arm64 Image: a shim + board UEFI + bundle | gzip, then raw: BootShim + UEFI FD + FAT payload | raw arm64 Image: our loader + BOOT.BIN |
| who loads XNU | DarwinBoot inside the board UEFI | DarwinBoot inside the board UEFI | `loader/fastboot.c` directly, no UEFI |
| AVB | none for `fastboot boot` | none for `fastboot boot` | none (no footer, so no rollback index) |

- **Header v4.** The tablet's own boot images are v4. ABL pairs a v4 boot image with `vendor_boot` and the `dtb`/`dtbo` partitions from the tablet, so the
  device tree is ABL's own, not one we ship. The ramdisk is ignored (tb322fc `hardware.toml`: `ramdisk_ignored_by_abl = true`).
- **Raw kernel, not gzip.** TAY reports that this tablet's ABL started a raw 94 MiB kernel from a v4 image, and that a gzip one that expanded to
  228 MiB went back to fastboot. Ours is raw and about 28 MiB.
- **The kernel is entered like Linux:** Linux arm64 Image header (`ARM\x64` at 56, text offset 0, image size, flags 0xa = 4 KiB pages, anywhere),
  MMU and data cache off, EL1 (Gunyah stays at EL2), `x0` = the device tree. ABL picks the load address; nothing here relies on it.
- **What ABL puts into its device tree** (Qualcomm ABL in general; not yet seen on this tablet): `/chosen/bootargs` (its own `androidboot.*`
  arguments plus `vendor_boot`'s), `linux,initrd-start/end` for the vendor ramdisk, `kaslr-seed`, `/memory` from the DDR table, `dtbo` overlays.
  The loader logs the RAM ranges, the number of reserved regions and the start of `bootargs`. XNU never sees this tree: it gets `tools/mkadt.py`'s.

## How our pieces map onto it

```
today:     ABL -> boot_a (Aloha UEFI) -> GRUB on the card -> run.efi -> reads BOOT.BIN (+ DISK.IMG) from the card -> XNU
fastboot:  ABL <- USB: boot.img = [v4 header][arm64 Image: loader/fastboot.c | header page | BOOT.BIN without zero pages] -> XNU
```

Unchanged: `out/kc.bin`, the `tools/mkadt.py` tree, the memory disk (`out/root`), the boot arguments, `BOOT.BIN` itself (`tools/bundle.sh` makes it as
always; it is embedded byte for byte, which `tools/fastboot-image.py check --bundle` proves), the log area and the kernel's 16 copies.

`loader/fastboot.c` is `loader/xnu.h` without UEFI. What UEFI gave `run.efi` comes from elsewhere:

| `run.efi` (UEFI) | `loader/fastboot.c` |
|---|---|
| reads `BOOT.BIN` from the card | `BOOT.BIN` is behind the loader; its 74% zero pages are left out (a bitmap says which) and restored while placing it; CRC-32 checked first |
| UEFI memory map: is the kernel's span free? (`/memory` nodes count only with status okay; a `/reserved-memory` child is ignored only with status "disabled", any other status reserves; a `reg` that is not whole (address, size) pairs, or #size-cells 0, fails the tree) | ABL's tree: the span less its holes, and the log area, must be `/memory` and meet no `/reserved-memory` or `/memreserve/` region; the kernel's window must meet no hole; otherwise refuse |
| `AllocatePages` keeps firmware off the window | ABL is gone; if ABL put the image where the kernel or the log goes, the loader copies itself above the kernel's window and starts again |
| GOP gives the screen | the screen is fixed: 1904x3040, row 7616, at `0xfc800000`, 0x2b00000 bytes (what `run.efi` logged; the size goes on to a display node as GOP's did, and a display node may not claim more than was checked). All of it must lie in one `/reserved-memory` child that is positively the splash buffer (named `splash-region`/`splash_region`/`cont-splash-region`/`cont_splash_region`, or labelled `cont_splash_region`; this tablet's Linux tree and tb322fc's use `splash-region@fc800000`) with no other reservation in it, or be plain RAM nobody reserved; `/memreserve/` never counts. It must also miss the loader, ABL's tree, the log area and the kernel's span, and relocation avoids it. Nothing is drawn before all that passed. XNU needs a screen: without one its boot progress bar asserts |
| `darwinboot-memory-outside`: free runs from the UEFI map | left empty for now: the kernel gets only its span (about 13 GiB). Later: ABL's `/memory` less `/reserved-memory` |
| `DISK.IMG` read from the card by block (`disk.h`) | not possible: no storage. A disk goes into `BOOT.BIN` (`DISK_APART=0`); large ones need another way |
| return to UEFI on failure, Linux next | refuse: reason into the log page (only once ABL's tree shows the log area as free RAM), red band on the screen (only once the screen passed every check), PSCI reset after 5 s |

Same as `run.efi`: Gunyah's watchdog armed at bark 30 s / bite 32 s (first thing the loader does; the kernel takes it over at EARLY_BOOT), the 8 MiB log
area at `0xaff800000` zeroed with odd copies inverted, magic `Y700XNU1` in the loader page, the green bar from `enter()`, and the entry itself.

## The log, and the timed reset

`piano-reset-after=60` (a default of `tools/bundle.sh`) resets the tablet 60 s after the kernel starts. The reset is the ordinary one: ABL (with the
unlocked-bootloader warning), then `boot_a` (Aloha), GRUB, and `run.efi` if the card is armed. Armed with `ran` already present, `run.efi` takes that
boot as its second one: it writes `done`, saves the 8 MiB log area as `retained.bin` and goes on to Linux, exactly as after a test it started itself.
So retention and collection need no change. Read it with `tools/logdec.py retained.bin` (the kernel) and `tools/fastboot-image.py log retained.bin`
(the loader: its text sits in the loader page at `0x7ff100`, magic `Y7FBLOG1`; page magic `Y700FBNO` means it refused or crashed).

Later the USB cable that carries `fastboot boot` can carry the log too (reference A and tb322fc run a polled DWC3 CDC-ACM console in the kernel; our
pexpert has `XNU_NATIVE_DWC3_CONSOLE`). Then the reset and the second boot are only needed to come back to Linux.

## Building and checking

```bash
# on the build host
tests/run-in-container.sh bash tools/mkramdisk.sh
DISK=out/root tools/fastboot-image.sh y700 disk        # -> out/fastboot/disk/{boot.img,Image,BOOT.BIN,SHA256SUMS}
tests/fastboot.sh                                      # the emulator: -kernel/-dtb, as ABL starts it
```

`tools/fastboot-image.sh` takes what `tools/bundle.sh` takes (`KC=`, `DISK=`, `DISPLAY_ON=`, boot arguments) and runs it unchanged; `RAW=1` keeps the
zero pages. `tools/fastboot-image.py check boot.img` parses the header and the Image, checks the payload's CRC and rebuilds `BOOT.BIN` from it. The boot image is
byte for byte what AOSP `mkbootimg` (v3, the copy in TAY's tree) followed by tb322fc's `relabel_v4` makes from the same Image.

`tests/fastboot.sh` boots the kernel taken back out of `boot.img` with `qemu -kernel ... -dtb ...` (no firmware) and needs `tests/disk.sh`'s results:
one core to `ALL STEPS DONE`; eight cores with the screen reserved as a splash region; `BOOT.BIN` whole; the image placed inside the kernel's window
(it moves itself); a disabled reservation in the kernel's memory (ignored). It must refuse, and draw nothing: a reserved region in the kernel's
memory, also one with status "reserved"; the screen inside an unrelated reservation, inside the splash region together with another reservation, or in `/memreserve/`; the screen
over the loader; a truncated `reg`; `#size-cells = <0>`; a damaged payload header (it has a CRC of its own) and one with a wrong size but a valid CRC.
A display node (`DISPLAY_ON=1`) gets the checked screen. A tree it cannot read stops it before the log area is known to be free, so it writes nothing there: those cases read its text from its own image.
QEMU replaces every `memory@` node of a tree it is given, so `/memory` variants cannot be tried this way; they share the status and `reg` checks.

## By hand, the smallest payload

The `disk` test: our static launchd on the memory root disk, no Apple programs, no storage drivers, plain `out/kc.bin`, `piano-reset-after=60`. Only
`fastboot boot`: nothing is flashed or erased. This passed on the tablet on 2026-12-12. `user@tablet` and `user@build-host` are your own.

```bash
# 1. build host: the image, and the package that collects the log
tests/run-in-container.sh bash tools/mkramdisk.sh && tests/run-in-container.sh bash loader/build.sh
DISK=out/root tools/fastboot-image.sh y700 disk && loader/package.sh fb-collect out/fastboot/disk/BOOT.BIN
# 2. tablet in Linux: arm the card to collect the log on the boot after the test (run.efi treats it as its second boot because `ran` exists)
tools/to-tablet.sh fb-collect DIR-OF-THE-PACKAGE
ssh -t user@tablet 'cd ~/y700-run/fb-collect && sudo bash install.sh xnu && sudo touch /boot/efi/y700/run/ran && sync && ls /boot/efi/y700/run'
# 3. into ABL's fastboot: sudo systemctl reboot bootloader, or from power-off the key combination used for unlocking
fastboot devices && fastboot getvar unlocked && fastboot getvar max-download-size     # unlocked: yes; at least 0x1c05000
fastboot boot out/fastboot/disk/boot.img
```

What should happen: ABL's unlocked warning, then a green bar across the top of the screen (`enter()`), then the kernel's `-v` text. About 60 s
later the tablet resets by itself, goes through ABL, Aloha and GRUB, `run.efi` saves `retained.bin`, and Linux comes up (a few minutes in all).
Then fetch `/boot/efi/y700/run/{retained.bin,log2.txt}` into `out/tablet/fb-disk-1/` and run `tools/on-tablet.sh judge disk out/tablet/fb-disk-1`
and `python3 tools/fastboot-image.py log out/tablet/fb-disk-1/retained.bin`. (`out/kc.bin` of 2026-12-12 still writes the older 1 MiB log layout:
if `tools/logdec.py` finds nothing, decode `head -c 1048576 retained.bin`, as `tests/fastboot-boot.sh` does.)

Other outcomes: ABL refuses the image (it stays in fastboot): `fastboot reboot`, and the next boot only collects an empty log. A red band at the
top: the loader refused; it resets after 5 s and the reason is in the loader text. No green bar and nothing else: the watchdog resets the tablet
after 32 s; failing that, hold the power button. Every path ends in the normal boot, which is unchanged.

## One command: `tools/fb-tablet.sh`

Once the tablet's Linux holds the collecting package (`tools/to-tablet.sh fb-collect DIR`, a `loader/package.sh` package), a whole test is one
command on the Mac, with somebody beside the tablet:

```bash
tools/fb-tablet.sh disk PATH/out/fastboot/disk/boot.img     # NAME is a rule of tools/on-tablet.sh judge; IMAGE is on the build host
```

1. It checks first, changing nothing: it copies the image into a private folder on the build host (it boots that copy; its sha256 goes into the
   results), the build host has `fastboot` and no device is in fastboot yet, the tablet's `~/y700-run/fb-collect` matches its `SHA256SUMS` and its
   `install.sh` is this repository's `loader/install.sh` with your card's UUID (`loader/package.sh` does not list it). It asks once, on the terminal, whether somebody is beside the tablet.
2. Tablet (you type the `sudo` password once), with hang-ups ignored: `install.sh xnu` (it removes the old results and `ran` and arms last), `ran` made at
   once (so the next boot collects), `retained.bin log1.txt log2.txt done` removed, a marker line, `systemctl reboot --reboot-argument=bootloader`.
   Without the marker it stops.
3. Build host: waits (`FBWAIT`, 180 s) until `fastboot devices` lists exactly one device and it is the tablet (`FBSERIAL`; without it you confirm
   the serial seen), which must answer `unlocked: yes`; then `fastboot -s SERIAL boot`. Any failure of `fastboot devices`, or a line that is not
   `SERIAL<tab>fastboot`, stops it before anything is sent. If ABL does not answer `Booting OKAY`, or says it is locked, `fastboot reboot` sends the
   tablet through the normal boot (which collects an empty log), but only while the tablet is still in fastboot: if it has left (the answer was lost
   when ABL started the image), it is waited for as if the image started. Every fastboot command has a time limit. Only `devices`, `getvar unlocked`,
   `boot` and `reboot` are ever sent.
4. Build host, in the background from just before `fastboot boot`: `tools/usbcap.sh` (sent over ssh) copies the USB console
   (`y700-usb-console=1`); it takes only a `/dev/ttyACM*` whose USB device is 1209:7004, and only if there is exactly one.
5. Tablet: waits (`LIMIT`, 600 s) for a new boot ID and `/boot/efi/y700/run/done`, copies `log2.txt`, `retained.bin` into `out/tablet/fb-NAME-TIME/`
   with `arm.txt`, `fastboot.txt`, `usb.txt`, `image.txt`, and runs `tools/on-tablet.sh judge NAME` .
   If the 8 MiB area holds no kernel log, its first 1 MiB is judged again in `fb-NAME-TIME-judge1m/` (kernels built before kernel/0001 took 8 MiB).
   On every way out after the capture started, also a failed one, the USB console is copied before the build host's folder is removed.

`bars`, `frame` and `speed` are refused before anything happens: their rules need the loader's first-boot log (`log1.txt`), which a fastboot run
does not write. Use `tools/on-tablet.sh` for them.

The ssh targets come from `tools/local.env` (copy `tools/local.env.example`); `BUILD=` and `TABLET=` change them once, `OUT=` the results folder.
`tests/fb-tablet-test.sh` rehearses it with a tablet and a build host that are folders and a `fastboot` stand-in that only answers to the tablet's
serial (26 cases: the whole run, the old log layout, a panic; no yes, an empty answer, no answer; no image, a strange image name, a damaged package,
another `install.sh`; another device, two devices, a strange `fastboot devices` line, fastboot failing, no `FBSERIAL` confirmed or refused; no
fastboot, locked, refused, the answer to `boot` lost (also with `fastboot devices` failing then), never back (the USB console still kept), already in fastboot, a strange `LIMIT`, times with a leading zero, `frame` refused); it contacts nobody and writes only in a temporary folder.

## What the tablet has shown since

ABL starts our raw v4 images up to 192 MiB (a 256 MiB one hung, and `tools/fastboot-image.sh` refuses more than 192). Its tree lists the kernel's span
as RAM, the panel keeps showing the framebuffer at `0xfc800000`, Gunyah's watchdog takes the same calls, and the log area survives the reset well
enough for the sixteen copies to be read without an uncertain bit in most runs. A long run can lose the middle of its log; then the USB console has it.
