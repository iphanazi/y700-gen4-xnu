<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Status of y700-gen4-xnu, 16 December 2026

One tablet, a TB322FC with 16 GB of memory, started with `fastboot boot`. "Ran" means on that tablet, with the date of the run the line rests on.
What only passed host tests or the emulator is called that. Nobody else has reproduced any of it yet.

The Wi-Fi driver here is newer than the one of the runs below: three fixes were written after 15 December and passed host tests. **They have not run on
the tablet.** The table says which.

## Works

| Part | What was seen |
|---|---|
| Kernel (XNU 12377.121.6, 4 KiB pages) | boots to user space on one to eight cores, resets itself after a set time and after a panic, and the hypervisor's watchdog resets it after a hang (one core; 11 December) |
| `fastboot boot` | since 12 December, images up to 192 MiB. Nothing is flashed |
| macOS 27.3 desktop | 13 December: the system volume is read from `macos_root` on the internal storage at 650-710 MB/s, login, Dock, apps |
| Display | the firmware's framebuffer, 1904x3040. 15 December: copying a whole picture takes 7 ms (half of them) to 10 ms (95 %) with six threads, 60 frames a second at best |
| GPU | Adreno 830, Metal through Turnip. 15 December: up to 2,330 MiB of graphics memory in use in a 15-minute run, nothing refused, no hang. Fixed clock levels, lowered when hot |
| Touch | pointer, tap, two-finger scrolling, also with a rotated screen |
| CPU speed | 13 December: both clusters raised to fixed levels (at most 3,000 and 3,500 MHz), lowered from 85 C on |
| USB, device side | live kernel log on a computer, keyboard and mouse forwarded from it, a network over the cable |
| Wi-Fi, 2.4 GHz | WPA2 and WPA3 (SAE) with the normal Wi-Fi menu; HT20, 144 Mbit/s link rate; web pages for minutes (15 December) |
| Screen lock and wake | 15 December. The display only; the tablet itself does not sleep |

## Partly

| Part | State |
|---|---|
| Data kept on the internal storage (`macos_data`) | on 15 December the store was created, resumed by the next boot and written by desktop sessions. In the first of them APFS reported write errors at power-off, because the store closed before the file system did; that is changed, but no complete log of a later run confirms it. Power loss was only tried in a host test |
| Wi-Fi, rejoining | a join right after leaving a WPA3 network was refused by the access point (status 30). Here the driver leaves with a protected frame, and waits for the access point up to three times, 3.5 seconds in all; not run |

## Not proven

| Part | State |
|---|---|
| Wi-Fi, 5 GHz | joined at HE80, 1,201 Mbit/s link rate, but hardly any data addressed to the tablet arrived in 10 seconds. Two defects of the receive path are fixed here (frames sent together were dropped, protected block-ack requests not answered); that they were the cause is not known. Not run |
| Hidden networks | the Wi-Fi menu said "not found". Here the driver sends probes with the network's name, except on radar channels; not run |
| USB host mode | a test on 15 December switched the controller to host mode and back (34 register writes, nothing refused); it saw no device, and no USB device has been used under macOS |
| USB power for devices (OTG) | the code rests partly on register meanings inferred from related chips. A comparison with the tablet's Linux on 16 December showed that some are wrong. Never run. **Do not run it** |
| Battery and charging status | a read-only probe ran on 15 December; macOS does not know the battery. A driver is in work, not in this repository yet |
| Bluetooth | in work, not in this repository yet |

## Not working

Sound, microphones, cameras, system sleep, hardware video decoding and encoding, sensors (so no automatic rotation from the accelerometer), fingerprint
reader, vibration, SD card under macOS, Touch ID, iCloud services that need Apple's security hardware.

## Known problems

- With `data-persist=0` the data volume lives in 1.5 GiB of memory. When it was full, APFS reported damage on it.
- The internal storage's partition numbers and identifiers are compiled in and checked (`drivers/Y700Ufs/Y700UfsDataPlace.h`). With other numbers the
  store build refuses to write. That is on purpose. Change them only when you understand `tools/mkadt.py` and that file.
- Images reset themselves after a set time (`piano-reset-after=`).
- A log of a long run can lose its middle part. The USB log is the better one.
- One judge test fails and is known: `tests/on-tablet-test.sh`, `usbhost2: session done`.
