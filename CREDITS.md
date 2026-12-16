<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Credits

This port stands on the work of others. Thank you. [NOTICE](NOTICE) has the same sources with commits, dates, licences and our files;
the `LICENSE` file in each driver folder keeps its holders' notices.

## The four ports this one learned from

- **yzddMr6 and contributors: [onepluspad-2pro-macos](https://github.com/yzddmr6/onepluspad-2pro-macos)** ("reference A"), macOS on the OnePlus Pad 2 Pro,
  the same chip. The base of this port: the kernel patches it collects, its build, the USB, storage, Wi-Fi, display and GPU drivers, the way the
  system and data volumes are made.
- **Leo Zhang (lenzhang): [UniXNU-xiaomipad8pro](https://github.com/lenzhang/UniXNU-xiaomipad8pro)** ("UniXNU-native"), macOS on the Xiaomi Pad 8 Pro.
  Most of those drivers come from here: touch, Wi-Fi, USB, the GPU's board part, CPU clocks, the software Metal device. Used at
  commits before the project's move to GPL-2.0-or-later.
- **5aaee9 (Indexyz): [tb322fc-unixnu-macos](https://github.com/5aaee9/tb322fc-unixnu-macos)**, macOS on this very tablet. About half of the GPU's board
  file, the touch controller's firmware upload, two storage helpers, the Wi-Fi board hooks, and how its bootloader wants an image.
- **TAY0123: [UNIXNU_elden](https://github.com/TAY0123/UNIXNU_elden)** and **zenkernelsam: [UniXNU_elden](https://github.com/zenkernelsam/UniXNU_elden)**, also on
  this tablet. From TAY0123 the edge latch of the touch interrupt, the idea of the USB kernel log and facts about USB, touch and the bootloader. From
  zenkernelsam facts about USB-C, power, the audio processor and Wi-Fi (how this firmware wants its first frames); no code of it is here.

## Further upstream

- **[macOS-DroidVM](https://github.com/Droid-VM/macOS-DroidVM)** and its contributors (lateautumn233, gshost1 and others): most of the kernel patches, the
  virtual disk, and the ancestors of the display, Metal, network and input drivers.
- **[UniXNU](https://github.com/UniXNU)** and its contributors: SoftwareAES (ArmVirtPlatform), AppleKeyStoreState (NativeKeyStoreEvents), NativeGeniSpi, DarwinBoot,
  the SM8550 and SM8750 drivers UniXNU-sheng, UniXNU-Pagani and UniXNU-Odin3, and the packed memory disk format.
- **[Adreno830](https://github.com/Shad0w23333/Adreno830)** (NativeAdreno, Shad0w23333) with AdrenoPM4 and ArmSmmu4K: the GPU driver itself.
- **blu-sharky**: NativeUfs, the storage driver everybody's is derived from.
- **Project-SunUEFI**: USB and touch on the Snapdragon 8 Elite before any operating system runs.
- **Mesa's Turnip and Freedreno developers**, and **metal2vulkan** and **NativeMetal**: the user-space half of the graphics. Not in this repository; the tools build it
  from the references.
- **lenzhang/veil**, **hackios-xnu-kernel** and others whose patches or findings reached us through these projects.

## And

- **Apple: [XNU](https://github.com/apple-oss-distributions/xnu)**, under the Apple Public Source License 2.0.
- The **Linux kernel** community, whose drivers were read for facts about registers, and **Armbian**, whose system on the SD card brings this
  tablet back after every test.
- **DuoWoA / Aloha** UEFI, which starts it.

Parts of this project were written with AI assistants (Anthropic's Claude; OpenAI's Codex as a reviewer), directed and tested by a person.
