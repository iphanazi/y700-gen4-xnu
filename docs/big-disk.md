<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# A memory root disk of 2 to 3 GB

BaseSystem unpacks to 1,837,105,152 bytes; the disk `tools/basesystem/build.sh` makes from it has 2,818,572,288 bytes (2688 MiB). Two questions: where in memory it goes, and how it gets there from the SD card.

## In memory

The loaded kernel starts at `0x880000000` and the first hole in the tablet's memory at `0x8af700000`, 759 MiB later. Kernel, disk and the kernel's first tables (1/64 of the
memory span, 224 MiB) have to fit there, so a disk behind the kernel can have about 400 MiB. That path is unchanged and still used for small disks.

A larger disk goes to `0x8c0000000`, the start of the block that ends at the log area (`0xaff800000`). The firmware's map had that block free without a gap up to `0xbfca01fff`
(`data/probe-20261211.txt`). The loader does not count on it: it takes the lowest free place, aligned to 2 MiB, between the two addresses.

- **Not used as free memory:** the loader adds the range to `/chosen/darwinboot-memory-excluded`. The kernel takes pages of such ranges neither for its free list nor for its first
  tables. `hw.memsize_usable` is smaller by the disk, `hw.memsize` is not (from the source, `max_mem` and `max_mem_actual`).
- **The kernel finds it:** `IOFindBSDRoot` gives `ml_static_ptovirt()` of `/chosen/memory-map` `RAMDisk` to the memory disk driver. The physical aperture has an address for all memory from
  `0x880000000` on, but leaves excluded ranges unmapped, so the first read would have been a fault. `kernel/0020` maps exactly the disk's range and nothing else of the excluded memory.
  It panics when only a part of the disk is in excluded memory.
- `kernel/0021`: `mdevrw` computed the rest of the disk as a 32-bit signed number, so `/dev/rmd0` read as empty when 2 GiB or more were left. The block device, which APFS uses, was right.

The block on the tablet has 9208 MiB, so 3 GiB fit with 6 GiB to spare. What limits the size first is the kernel's memory afterwards: 16 GiB less the disk.

In the emulator the disk goes to `0xb0800000`, directly behind a hole as on the tablet. The emulator's firmware keeps something at `0x140000000`, which leaves 2296 MiB there (`MEM=6144`). A larger disk goes to
`0x140200000` and needs `MEM=8192`; about 3.5 GiB fit. `tests/boot.sh` raises `MEM` to what the disk needs by itself, so a smaller value given by another script does no harm.

## From the card

`DISK.IMG` is a file of its own beside `BOOT.BIN`. The card's only FAT partition has 511 MB, 211 MB of them free, about 400 MB once the two saved boot images are moved.

| Way | Fits? | Changes the card's partitions | Risk |
|---|---|---|---|
| LZ4 pieces on the FAT partition | **No.** See the numbers below | no | - |
| A new FAT partition behind a smaller Linux partition | yes | **yes** | ext4 can only be shrunk while it is not mounted, so from another system; an interrupted `resize2fs` can cost the Linux that every test returns to. Needs a full copy of the card first |
| A larger FAT partition in the same place | yes | **yes** | the same, and the start of the Linux partition has to be moved |
| **The file on the Linux partition, read by block number** | yes, as far as the Linux partition has 3 GB free for the package, which has to be there anyway | no | the file may move between arming and the test: every piece is checked, see below |
| GRUB reads the file and hands it on | unknown | no | GRUB has no command that loads a file for another EFI program; it would need a changed GRUB. Not tried |

How BaseSystem (26C5035r, the 1,811,580,416 bytes of it that are not empty) compresses, in pieces of 4 MiB, measured on 2026-12-11:

| | Bytes | Part |
|---|---|---|
| LZ4, fast | 1,469,162,163 | 81 % |
| LZ4 HC, level 12 (the best LZ4 can do) | 1,400,677,369 | 77 % |
| zstd, level 3, the whole `.dmg` | 1,199,802,909 | 66 % |

Most of its files are compressed already. Even zstd needs three times the room there is.

**Recommended and built: the file on the Linux partition.** Nothing is repartitioned, the disk is not copied a second time, and moving the two boot images is not necessary for it.
If the speed test shows that the firmware reads the Linux partition badly, the new FAT partition is the next choice; only where the loader gets its bytes would change.

### How it works

1. `tools/bundle.sh` leaves a disk of more than 400 MiB out of `BOOT-TARGET.BIN` and puts it beside it as `BOOT-TARGET.IMG` (a hard link if possible). `DISK_APART=1` does it with a disk of any size.
   The device tree gets `/chosen` `y700-disk`: where in memory the disk may go, its size, and the CRC-32 of every 4 MiB. The trust cache stays in `BOOT.BIN`.
2. `loader/package.sh` takes the `.IMG` along as `DISK.IMG`, unchanged, and lists its SHA-256.
3. `install.sh xnu` on the tablet checks the SHA-256, refuses a `DISK.IMG` that is not on ext4 on the same card as `/boot/efi`, asks `filefrag` for its extents and writes them to `DISK.MAP` with the partition's
   GUID. Then it reads these blocks from the partition, past the file system and the cache, and compares the SHA-256 again. It arms nothing when that is wrong.
   **Do not change, move or delete the package between this and the test.** It removes `go`, which arms an earlier test, before it checks anything of the disk, so a refusal leaves
   nothing armed. It refuses a `DISK.IMG` or `DISK.MAP` that is a symbolic link or not a regular file, and writes the map to a new file that is then renamed to `DISK.MAP`, so
   it never writes through a link (as root, a link to `/dev/mmcblk0` would otherwise get the map written onto the card).
4. The loader looks for the partition with that GUID whose device path has the same parent as the partition it was started from. Anything else, such as the internal storage or another card, is refused. The structure
   it reads blocks with (`loader/disk.h` `BIO`) does not contain the write call. Each piece must have its CRC-32, or it says which one is wrong and goes back to Linux. The firmware's 180 s watchdog starts anew with each piece,
   and the hypervisor's watchdog is armed only afterwards.

`log1.txt` then has `disk right, N MB in N ms`.

**What the loader writes:** only files under `\y700\run\` on the small FAT partition it was started from, through the firmware's file protocol (`loader/y.h` `save`): the markers
`ran` and `done`, `log1.txt`, `log2.txt`, `retained.bin`. The speed test's `log1.txt` is the same call and the same file. No blocks of any partition or disk are written, not through
Block I/O, Disk I/O or anything else; `tests/bigdisk.sh quick` fails when `WriteBlocks`, `WriteDisk`, the GUID of Disk I/O, Disk I/O 2 or Block I/O 2, or a second file write appears in `loader/`.

### What was unknown then

The tablet has answered all three since (2026-12-12): the firmware read the card at 87-90 MB/s, and a 1,664 MiB disk came from the Linux partition
in 18.6 s.

- How fast the firmware reads the card: `install.sh speed` (the package `speed`) reads 256 MB of the FAT partition, then 256 MB and 512 MB of the largest other partition, in requests of 1, 1 and 4 MiB. It only reads.
  At 20 MB/s the 2688 MiB would take 134 s, at 80 MB/s 34 s.
- Whether the firmware shows the Linux partition as a block device at all. The same run lists the partitions it sees (`card partition 2 ...`). EDK II shows all of a disk's partitions or none, so it should.
- Whether the card's Linux partition has the room: the package needs about 2.9 GB.
