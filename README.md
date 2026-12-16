<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# y700-gen4-xnu

macOS on the Lenovo Legion Y700 (4th generation): drivers, kernel patches and build tools.

This is the source of an experiment: Apple's macOS 27.3, started natively on an Android tablet with a Snapdragon 8 Elite. It holds the drivers,
the patches to Apple's open-source XNU kernel, the loader and the tools that put a bootable image together from files **you** supply.

It is for people who can read kernel logs and who own this tablet as a test device. It is not an installer, and there is nothing here to download
and flash.

**Supported device: one.** The Lenovo Legion Y700 Gen 4, model **TB322FC** (board name "elden", Qualcomm SM8750, 16 GB of memory, 1904x3040 panel).
Addresses, memory map, firmware hashes and partition numbers are this model's. Do not run any of it on another device.

## Read this first

- **Not recommended for daily use.** This is a development version for tests. It can hang or restart at any time, it can lose what you saved, and it has no
  sound, Bluetooth, battery level or sleep. Do not make this tablet your only device. The word "daily" in some file and image names is only our name for the
  longest test build.
- **You need an unlocked bootloader.** Every image is started with `fastboot boot`, which Lenovo's bootloader only does when it is unlocked. Unlocking
  erases the tablet, may end your warranty and can go wrong. This project has no unlocking method for you.
- **You can lose all data on the tablet, and you can break it.** There is **no warranty** (see [LICENSE](LICENSE)) and **no promise of recovery**.
  Save the partition table and every partition you care about, on another machine, before you start.
- **What gets written to storage, and where:**

  | Step | Writes |
  |---|---|
  | `fastboot boot` of a test image with a memory disk | nothing on the tablet. The kernel runs from memory |
  | `loader/install.sh` (arms a test or the collecting of its log) | the SD card only: `\y700\run\` on its FAT partition, `/boot/grub/custom.cfg`, `/var/lib/y700-run/` |
  | preparing the desktop | the **internal storage**: you shrink `userdata` and add two partitions by hand, which erases Android's data; `tools/write_root.py` then writes `macos_root` |
  | the desktop with its data in memory (`data-persist=0`) | nothing; what you save is gone after the reset. The internal storage is read |
  | the desktop with the store build (`data-persist=2`, `Y700UfsStoreRW`) | the partition `macos_data` on the internal storage |

  The drivers of the desktop also switch clocks and supply voltages (GPU, Wi-Fi, CPU speed), within limits taken from the tablet's own device tree and
  firmware. The boot arguments `y700-usbotg` and `y700-usb-pmic-reset` write to the power management chip itself. They are off by default. **Leave them off.**

- **Your data is less safe than on a Mac.** There is no Secure Enclave. A software stand-in (`drivers/Y700Services/Y700KeyStore.cpp`) derives the keys from the
  chip's identifier, which is no real protection, and the volumes are not encrypted. Do not sign in with accounts that matter to you.
- **No images, now or later.** A bootable image contains Apple's files. They are Apple's, so this project does not ship compiled kernels, kernel
  collections, system volumes or boot images, and you must not pass yours on. The same goes for Lenovo's and Qualcomm's firmware.
- **Apple's licence** for macOS, as we understand it, allows installing it on Apple hardware only. Whether you may do this where you live is for you to
  find out.
- **Not affiliated** with Apple, Lenovo or Qualcomm. Their names are used only to say what runs on what.

## What works

As of 16 December 2026, seen on one tablet. More detail, with dates: [docs/STATUS.md](docs/STATUS.md).

| | State |
|---|---|
| XNU with all eight cores, reset and log collection | works |
| macOS desktop, its system volume read from the internal storage | works |
| Graphics: Metal on the Adreno 830 through Turnip, the desktop drawn by the GPU, 60 frames a second at best | works; young, can hang |
| Touch screen as a pointer, two-finger scrolling, rotation | works |
| Raised CPU speed with a temperature limit | works, at fixed levels; no governor |
| Live kernel log and keyboard/mouse from a computer over USB | works |
| Wi-Fi, 2.4 GHz, WPA2 and WPA3 | works (web pages for minutes); rejoining right after leaving failed: a fix is here, not yet run |
| Data kept across boots on the internal storage | partly: ran on the tablet, little tested. Do not trust it with anything |
| Wi-Fi, 5 GHz | **not proven**: it joins, but almost no data arrived; two defects are fixed here, not yet run |
| Hidden Wi-Fi networks | **not proven**: "not found" from the menu; a fix is here, not yet run |
| USB devices on the tablet (host mode) | **not working**: the controller was switched to host mode in a test, no device was used |
| USB power for devices | **not proven**: never run, and known to be partly wrong. Do not use it |
| Battery level, charging status | in work, not in this repository yet |
| Bluetooth | in work, not in this repository yet |
| Sound, camera, sleep, video decoding, sensors, fingerprint | **not working** |

## What you must supply

None of this is here, and nothing here downloads it for you. Names, sizes and SHA-256 values are in [docs/BUILD.md](docs/BUILD.md).

- **From Apple:** parts of the macOS 27.3 (26C5035r) restore image, the Kernel Debug Kit, the command line tools package and two SDKs.
- **From your own tablet:** the live device tree, the touch, Wi-Fi and GPU firmware, and the GRUB files of its SD card.
- **A Linux on the tablet's SD card** (here: Armbian), started by the Aloha UEFI in `boot_a` and GRUB. It arms tests, collects logs and writes partitions.
- **Other projects' sources:** [onepluspad-2pro-macos](https://github.com/yzddmr6/onepluspad-2pro-macos) at `403128f`,
  [UniXNU-xiaomipad8pro](https://github.com/lenzhang/UniXNU-xiaomipad8pro) at `2438556`. A large part of the drivers is built from the first one,
  with the patches in this repository.
- **Machines:** an x86-64 Linux computer with Docker and about 100 GB of free space, and a Mac for the volumes and for code signing.

## How it fits together

```
fastboot boot boot.img
  loader/fastboot.c          checks memory, places the kernel, the Apple device tree and the data seed
    XNU + kernel/*.patch     Apple's kernel, linked with Apple's own extensions and these drivers into one collection
      drivers/*              storage, display, GPU, touch, USB, Wi-Fi, CPU speed, stand-ins for missing hardware
        macOS 27.3           system volume from macos_root, read only; data from memory or macos_data
```

| Folder | What is in it |
|---|---|
| `kernel/` | patches to XNU (Apple Public Source License 2.0), one to the reference's build script, and what each is for |
| `drivers/` | one folder a driver; `ORIGIN.toml` says where each part comes from, `compile.py` builds and checks it |
| `loader/` | the loaders: from the SD card through UEFI, and for `fastboot boot` |
| `ramdisk/` | a small test program that runs as the first process |
| `tools/` | linking, device tree, images, system and data volumes, running and judging a test. Start with [docs/BUILD.md](docs/BUILD.md) |
| `tests/` | host tests and emulator tests |
| `data/` | facts of this tablet: memory map, firmware hashes, Wi-Fi board data |
| `docs/` | [BUILD](docs/BUILD.md), [STATUS](docs/STATUS.md), [fastboot](docs/fastboot.md), [kernel tests](docs/kernel-tests.md), [large memory disks](docs/big-disk.md), [Apple's user space](docs/userland.md), [CPU speed](docs/cpu-dvfs.md), [notes that comments name](docs/NOTES.md) |

## Building

[docs/BUILD.md](docs/BUILD.md) goes step by step from an empty folder: every input with its SHA-256, every command, and what you must see after it. With the inputs
and the reference project's toolchain in place, the kernel, all drivers and the first boot image take about ten minutes. Getting those inputs is the long part.

Start with sections 1 to 4. They end with a small test image that runs from memory and writes nothing to the tablet. The desktop needs more: two
volumes made on a Mac and two partitions on the tablet. Nobody but the authors has done that part yet, and the guide says so where it applies.

## Credits

This stands on other people's work, above all yzddMr6's onepluspad-2pro-macos, Leo Zhang's UniXNU-xiaomipad8pro and macOS-DroidVM, 5aaee9's
tb322fc-unixnu-macos and the UniXNU community: [CREDITS.md](CREDITS.md). Every source, with commits, dates and licences: [NOTICE](NOTICE).

## Licence

The project's own code is under the [BSD-2-Clause-Patent](LICENSE) licence, Copyright (c) 2026, the y700-gen4-xnu contributors. Parts of it are not ours and
keep their holders' notices, in the `LICENSE` files beside them. The patches in `kernel/` change Apple's XNU and are under the Apple Public
Source License 2.0, all but `0002`, which changes a build script and is BSD-2-Clause-Patent; one tool (`tools/desktop/packed_ramdisk.py`) is GPL-2.0-or-later; a few files are MIT. Each file says which in a line
`SPDX-License-Identifier`, in a `.license` file beside it, or in [REUSE.toml](REUSE.toml). The texts are in [LICENSES/](LICENSES).
