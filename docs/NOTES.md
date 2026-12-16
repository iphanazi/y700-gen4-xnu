<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Notes that comments name but that are not here

Comments in the code and messages of the tools point to working notes by name. Those notes are not published: they are written for the authors, partly in
Chinese, name private machines, or describe Apple's programs in more detail than this project wants to spread. The code does not need them; the comment
around a reference says what matters. This page only says what each one was, so that a name is not a riddle. Letters such as K4, WF11 or U5 are the names
of the tasks they belong to.

| Name | What it is |
|---|---|
| `docs/wifi-plan.md` | Wi-Fi driver: the stages 1 to 8, what each writes, the shared lock words |
| `docs/wifi-macos.md` | the macOS side of Wi-Fi: menu, join, supplicant, firmware upload |
| `docs/w1-ufs-data.md`, `docs/w1-implementation.md` | the data volume on the internal storage: design, and as built |
| `docs/usb-host-plan.md`, `docs/usb-otg-plan.md` | USB host mode, and power for USB devices |
| `docs/tablet-desktop.md` | the way from the emulator's desktop to the tablet's, with the partition step |
| `docs/root-disk.md` | why the system disk is on the internal storage |
| `docs/gpu-plan.md`, `docs/gpu-g1.md`, `docs/gpu-g2.md`, `docs/gpu-userland.md` | the GPU driver: plan, firmware, every register write of the bring-up, the user-space part |
| `docs/display.md` | how the desktop's pictures reach the framebuffer |
| `docs/power-plan.md` | battery, charging and the audio/sensor processor |
| `docs/basesystem.md` | making a small macOS disk from Apple's BaseSystem |
| `docs/tay-patches.md` | which kernel patches of another port this one needs |
| `docs/status/k1.md` | K1: the desktop in the emulator |
| `docs/status/k4.md`, `docs/status/w2.md`, `docs/status/w3.md`, `docs/status/w4.md` | K4: the storage driver that only reads; W2 to W4: the data volume's images, closing it at power-off, the daily build |
| `docs/status/k5h.md` | K5h: touch on a rotated screen |
| `docs/status/g0.md`, `docs/status/g10.md` | G0: the GPU probe; G10: graphics memory that grows with the tablet's |
| `docs/status/d1.md` | D1: the six-thread display copy |
| `docs/status/f2.md` | F2: short waits under the hypervisor |
| `docs/status/p1.md` | P1: the read-only power and USB-C probe |
| `docs/status/u3.md`, `docs/status/u4.md` | U3: the USB host probe; U4: the hand-over of the USB controller, with its list of writes |
| `docs/status/rc1.md` | RC1: the image of 15 December and its checklist |
| `docs/status/wf.md`, `docs/status/wf9.md`, `docs/status/wf10.md`, `docs/status/wf11.md`, `docs/status/wf12.md`, `docs/status/wm3.md` | Wi-Fi: first stages, the empty menu, faster modes, WPA3, hidden networks and protected management frames, the first desktop run |

Names such as `docs/drivers/...`, `docs/archive/...` or `docs/MACOS-RECOVERY-BRINGUP.md` with another project's name and a commit before them are
files of that project; [NOTICE](../NOTICE) has the addresses.
