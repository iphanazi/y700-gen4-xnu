<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Building

This guide builds the kernel, the drivers and a boot image from source. Read [README.md](../README.md) first: which tablet, what can go wrong, what is written where.

**Do not pass on what you build.** The results contain Apple's files and your tablet's firmware.

| Section | What you do | Where | Time | Tried from an empty folder? |
|---|---|---|---|---|
| 1, 2 | make a work folder, put Apple's files, your tablet's firmware and three source repositories into it, check every SHA-256 | Linux | 1 to 2 minutes of copying, once you have the files | yes, with files already on disk |
| 3 | prepare the reference project's toolchain, then your own build area | Linux | under a minute with a finished toolchain; **hours** and a network the first time | only with a finished toolchain |
| 4 | **kernel, first collection, test in the emulator, first boot image** | Linux | 5 minutes | yes |
| 5 | all drivers and the desktop's kernel collection | Linux | 1 to 2 minutes | yes, but for the GPU plug-in |
| 6 | the macOS system and data volumes | Mac | not measured | **no** |
| 7 | partitions on the tablet | tablet | by hand | **no** |
| 8 | the desktop's boot image | Linux | 10 seconds | with stand-in volumes only |
| 9 | the tests | Linux | about an hour | yes |

Sections 1 to 4 are the place to start: they end with an image that writes nothing to the tablet. [fastboot.md](fastboot.md) says how to run it and read its log.

**You need:** an x86-64 Linux computer with Docker, 16 GB of memory and 100 GB of free disk (about 30 GB are used). A Mac and more space only for section 6. Copy the
commands in order, in one Bash shell; each block says what you must see before you go on. The times are from a 24-thread desktop computer, 16 December 2026.

## 1. Machines and folders

Start Bash at the root of this committed checkout on Linux. Use Git, tar, GNU coreutils,
flock, Python 3.12+ and Docker usable by your account. Keep this shell open. Choose a new
absolute work path outside the checkout without spaces. The example uses a sibling folder. Its name is free. The scripts'
default is `~/y700-macos`, which has nothing to do with this repository's name.
`SRC` is the original checkout. `Y700_WORK` is mounted at /y, and the working source copy
at /w. An unset work variable selects the scripts' shared default, so export it again in new shells.

```bash
set -eo pipefail
export SRC=$PWD Y700_WORK="$(dirname "$PWD")/work"
mkdir -p "$Y700_WORK"
cd "$Y700_WORK"
test -z "$(ls -A)"
export TMPDIR="$Y700_WORK/tmp"
mkdir -m 700 "$TMPDIR"
python3 -c 'import sys,tomllib; assert sys.version_info >= (3,12)'
docker info >/dev/null
df -h .
```

Stop on any error. Choose another folder if occupied. No machine settings, tablet or SSH
sync are needed through section 5. For optional remote helpers see `tools/local.env.example`.
Use an Apple development Mac with command line tools and Python 3.12+ for section 6.

## 2. Inputs

Choose **one** source route. For a fresh online setup (not rehearsed), run these in the work folder,
then place the files below by hand. Keep full SDK directories with symlinks intact.
The two SDK pins cover only SDKSettings.json. The reference's `pins/kernel-build.lock.toml`
names Apple's KDK and CL tools packages and Xcode 26.5 (iPhoneOS) and 26.1 (macOS).
See `tools/fetch-inputs.py` in that reference and `pins/apple.lock.toml` for the 26C5035r
restore archive. Use decrypted DMGs with the original trust cache names.

```bash
git clone https://github.com/yzddmr6/onepluspad-2pro-macos onepluspad-2pro-macos
git clone https://github.com/lenzhang/UniXNU-xiaomipad8pro UniXNU-native
git clone https://github.com/apple-oss-distributions/xnu apple-xnu
mkdir inputs
```

For the **offline** route, set `CACHE` to an existing, trusted local snapshot outside the work folder.
If not exported already, CACHE defaults to a sibling named cache. It holds the two named clones, a Git checkout named
`y700-xnu` containing Apple's commit, grub.tar, inputs/ and the reference output in section 3.
An ordinary Apple clone can serve as y700-xnu. The Apple commit must be available, with no conflicting y700-base tag.
Copy only the named files. Pre-create the leaf folders because cp --parents can inherit read-only firmware directory modes. Preserve SDK symlinks and use writable destination directories.

```bash
export CACHE="${CACHE:-$(dirname "$Y700_WORK")/cache}"
for r in onepluspad-2pro-macos UniXNU-native; do git clone -q --no-hardlinks "$CACHE/$r" "$r"; done
git clone -q --no-hardlinks --no-checkout "$CACHE/y700-xnu" apple-xnu
cp "$CACHE/grub.tar" .
q=firmware/y700-gpu-20261213
mkdir -p "inputs/$q/sm8750/LENOVO/elden"
(cd "$CACHE/inputs"; cp --parents "$q"/gen80000_{gmu.bin,sqe.fw,aqe.fw} "$q/sm8750/LENOVO/elden/gen80000_zap.mbn" "$Y700_WORK/inputs/")
mkdir -p inputs/firmware/{y700-touch-20261213,y700-gpu-use,y700-wifi-20261213/ath12k/WCN7860/hw2.0/LENOVO/elden} inputs/apple/26C5035r
(cd "$CACHE/inputs"
 cp -R --parents \
   Kernel_Debug_Kit_26.5.2_build_25F84.dmg CLTools-052-59890.pkg \
   {iPhoneOS26.5,MacOSX26.1}.sdk y700-live.dtb \
   firmware/y700-touch-20261213/novatek_nt36536_lenovo_elden_csot.bin \
   firmware/y700-gpu-use/gen80000_{gmu.bin,sqe.fw,aqe.fw,zap.mbn} \
   firmware/y700-wifi-20261213/ath12k/WCN7860/hw2.0/LENOVO/elden/{amss.bin,m3.bin,aux_ucode.bin,board-2.bin,regdb.bin,qdss.cfg} \
   apple/26C5035r/{141-22106-021.dmg{,.trustcache},141-22{145,233}-021.dmg{,.aea.trustcache},kernelcache.release.mac17j} "$Y700_WORK/inputs/")
```

Both routes pin the source by Git object ID. The first repository is the reference port,
the second supplies UniXNU and the Apple commit is xnu-12377.121.6. A missing commit means the clone is incomplete.

```bash
git -C onepluspad-2pro-macos checkout -q --detach 403128f1fb40a38b2d72ed0c21ed60e0a734bbe5
git -C UniXNU-native checkout -q --detach 2438556c77c90c22c7b76e57eb8b40c44b35f1af
git -C apple-xnu cat-file -e 'ac9718fb1af618d5ce8678d0dc6e8a58f252216f^{commit}'
```

| Input and origin | Destination relative to work | SHA-256 |
|---|---|---|
| KDK, CL tools and SDKs from Apple | inputs/ | First four lines below |
| Touch and GPU files from the tablet's vendor partition | inputs/firmware/ | Next five lines |
| Wi-Fi set from Linux /lib/firmware on the tablet | inputs/firmware/ | Next six, including the whole board-2.bin |
| Apple trust caches, kernel cache and volumes | inputs/apple/26C5035r/ | Next seven |
| GPU comparison set from tablet Linux /lib/firmware/qcom (for section 9 only) | inputs/firmware/y700-gpu-20261213/ | Last four |
| Live Linux device tree from /sys/firmware/fdt | inputs/y700-live.dtb | Varies per boot |
| SD card GRUB archive | grub.tar | Card-specific |
| Cached output of the reference kernel and collection | out/m0-erhai-2/ | No whole-tree pin. Use a trusted local build |
| Reference toolchain and KDK products | inputs/products/kernel-tools/ and kernel-kdk/ | Per-entry manifests |
| Optional reference graphics output | out/m0-erhai-full/ | Source pins and metal.inputs.sha256 in section 5 |
| Optional Mac-generated packed seed and trust cache | private/scratch-data.img and private/desktop.tc | Compute as a pair in sections 6 and 8 |

On the tablet's Linux, save the binary output of `cat /sys/firmware/fdt` as y700-live.dtb.
For GRUB run `tar -C / -cf grub.tar boot/efi/EFI/BOOT/BOOTAA64.EFI boot/grub/{arm64-efi,early-uuid.cfg,custom.cfg}`
from a writable directory in Bash. Transfer these privately. Restore and BaseSystem experiments
outside this guide use inputs/apple-ramdisk/26C5035r and inputs/apple-basesystem/26C5035r
(no complete pins here). Verify the exact paths and hashes before building.

```bash
test -s inputs/y700-live.dtb
tar tf grub.tar | grep -Fx boot/grub/early-uuid.cfg
(cd inputs && sha256sum -c - <<'PINS'
faef4393becf65c88a2791770904909babf1826d23d2ea478bf878a6417851ab  Kernel_Debug_Kit_26.5.2_build_25F84.dmg
3812e6cce85d90f2a142440628a56ececd90d7fcb2ebfb35cc2faee3d81bd6ab  CLTools-052-59890.pkg
6d01ffc01efe09ccb1bbaf5e90a96a34b07bfe049ee77e7352303984193f83f0  iPhoneOS26.5.sdk/SDKSettings.json
5129596158c8ed65953feb9f40eac98e74c8e4fcf5acb5629a0642f3f65663ff  MacOSX26.1.sdk/SDKSettings.json
413216d0e8738078414fa681262439ab6d1c181f02974215e0394f102fcc08dc  firmware/y700-touch-20261213/novatek_nt36536_lenovo_elden_csot.bin
1ad8175e6cd01ea76c64d20b83600038c52dd29844b48d57b11b769b038863a5  firmware/y700-gpu-use/gen80000_gmu.bin
9c8f009bea112d7c06dd2ccb67e889999459e53b92f0f4859f5ea0db067ad6b5  firmware/y700-gpu-use/gen80000_sqe.fw
f04cb97e1e629b9003a26c5670b8f7e5b7bfeca95d35b2abd581fd8672efed20  firmware/y700-gpu-use/gen80000_aqe.fw
8cf4191428da972095df365f1d3b171f45bbed806d6c0f3310cfc4dee00e04ae  firmware/y700-gpu-use/gen80000_zap.mbn
848a2f049ccfcdf4831a3983b19e2956830d094cf62c0e257f5ded4ed31120c1  firmware/y700-wifi-20261213/ath12k/WCN7860/hw2.0/LENOVO/elden/amss.bin
092f97c96cec23892f32d5f0db0858ba49312c0592f35bb2e60299e30055d452  firmware/y700-wifi-20261213/ath12k/WCN7860/hw2.0/LENOVO/elden/m3.bin
7b9bbb9bb6d1df0fb39d8067d9829f5ec096f06c9af9d7d6e2e6d28b194f1206  firmware/y700-wifi-20261213/ath12k/WCN7860/hw2.0/LENOVO/elden/aux_ucode.bin
66f7728ce12fa0088bf27a3cae332a660b9f627668d620d278863c478806a62c  firmware/y700-wifi-20261213/ath12k/WCN7860/hw2.0/LENOVO/elden/board-2.bin
84b55a5691d02b78b96face90b2ba69718a2e617434ffb888a4943b9d2ada5a5  firmware/y700-wifi-20261213/ath12k/WCN7860/hw2.0/LENOVO/elden/regdb.bin
94251904525f36f69092db8abde1f5198bd32c8c5fa482448e7076e0e3bc0eab  firmware/y700-wifi-20261213/ath12k/WCN7860/hw2.0/LENOVO/elden/qdss.cfg
ec5028bf90a6341a267f37356573a007fdbb9b5a2574eb9eae019715b589523c  apple/26C5035r/141-22106-021.dmg.trustcache
613d7972025f35c9b22993032fb4643fc7d9df9253778d6cd0734af9a19dff99  apple/26C5035r/141-22145-021.dmg.aea.trustcache
6bc49e0dffade1c61401fd3e087636627f1ae7eca26df9b8890b1cb78ffb2963  apple/26C5035r/141-22233-021.dmg.aea.trustcache
66bbe2fa3edfae6fe7b479ce78a7e3935ea29ae2f155e0f4ef45cd5b03594720  apple/26C5035r/kernelcache.release.mac17j
797bb1e07e354e80e75d3be2658d8f586b343dbdc05cb93cb880e772ab0d23d1  apple/26C5035r/141-22106-021.dmg
14330ed990fe7022114b10718f4defe3049d49b6e5d52fd3ac71a487541cd1f3  apple/26C5035r/141-22145-021.dmg
40d8282eb8650da9b4d7437a981764c48d47ee4bdc5b8b362248f25ecbce0e70  apple/26C5035r/141-22233-021.dmg
1ad8175e6cd01ea76c64d20b83600038c52dd29844b48d57b11b769b038863a5  firmware/y700-gpu-20261213/gen80000_gmu.bin
30ee3301534f95799d4afaf73864f3c369baa5a5dea8481e7f0cb8cc941f396c  firmware/y700-gpu-20261213/gen80000_sqe.fw
67562ad5baae3a133c92a6e48a9d1b1a9a867fe2f85b49324e244e963f3b89c5  firmware/y700-gpu-20261213/gen80000_aqe.fw
8cf4191428da972095df365f1d3b171f45bbed806d6c0f3310cfc4dee00e04ae  firmware/y700-gpu-20261213/sm8750/LENOVO/elden/gen80000_zap.mbn
PINS
)
```

Expect 26 OK lines. Replace mismatched inputs from the pinned version, never edit a pin to match.

## 3. Prepare the reference and a private build area

Choose **one** bootstrap. Online (not rehearsed), the Docker builds need base images, Ubuntu
packages and tool downloads. The reference fetches pinned sources and populates inputs/products.
Run from the work folder. Expect REAL_EXIT=0 and a finished collection under out/m0-erhai-2.
Check logs/m0-kernel-2.log on failure.

```bash
docker build -t y700-tools:1 - < "$SRC/tests/Dockerfile"
"$SRC/tools/m0.sh"
(cd onepluspad-2pro-macos && tools/build collection --output "$Y700_WORK/out/m0-erhai-2" --inputs "$Y700_WORK/inputs")
```

Offline, use both installed images and a complete output of that exact reference build,
including driver-inputs and the nested Git directories. These are generated trees with no
single file hash. The reference checks product manifests and uses the builder commit in
pins/kernel-build.lock.toml and dependency commits in builder/configs/env.lock.json.
Reuse only toolchain and KDK products. Do not copy a Y700 kernel. Local links provide
the Git objects that a fresh kernel build would otherwise fetch again.

```bash
docker image inspect y700-tools:1 gunyahvm-macos-kit-build:1a685a24600754c0 >/dev/null
export GIT_ALLOW_PROTOCOL=file
mkdir -p out inputs/products inputs/git
cp -a "$CACHE/out/m0-erhai-2" out/
cp -a "$CACHE/inputs/products/"{kernel-tools,kernel-kdk} inputs/products/
b=$Y700_WORK/out/m0-erhai-2/builder
ln -s "$b" inputs/git/builder
ln -s "$Y700_WORK/apple-xnu" inputs/git/xnu
for p in "$b"/out/x12377/{refer-libdispatch,refer-libplatform,refer-AvailabilityVersions,un/drivers/ArmCpu,un/drivers/ArmDTPlatform} "$b"/toolchains/linux-sources/{bootstrap_cmds-linux,cctools-port-linux}; do
  test -d "$p/.git"
  ln -s "$p" inputs/git/
done
test -d out/m0-erhai-2/driver-inputs
```

If Git reports a forbidden transport, restore the missing pinned checkout locally.
Both routes now create the reference base, apply the project's patches and unpack the
committed source into a private area named me. The reference clone must be writable for
Git worktree metadata. The editable xnu tree is required by setup even for a build without edits.

```bash
"$SRC/tools/xnu-source.sh" "$Y700_WORK/apple-xnu"
install -d -m 700 agents/me
mkdir -p agents/me/repo
git -C "$SRC" archive HEAD | tar xf - -C agents/me/repo
cd agents/me/repo
tools/agent-setup.sh me
```

Look for two ready lines, first 134 patches then agents/me. Whitespace warnings alone are
expected. If a patch fails, inspect the leftover .new directory and check the pins before
starting in another empty folder. Run the Linux commands below from `$Y700_WORK/agents/me/repo`.
The archive excludes uncommitted files. Refresh it and rerun setup after changing kernel patches.

## 4. The kernel and the first test

```bash
tools/build-kernel.sh
tools/link-collection.sh
tests/run-in-container.sh bash tools/mkramdisk.sh
tests/disk.sh 1
DISK=out/root tools/fastboot-image.sh y700 disk
(cd out/fastboot/disk && sha256sum -c SHA256SUMS)
```

In order, expect REAL_EXIT=0 and ../kc/builder/out/k27/kernel.macho, a checked out/kc.bin
(19 retained extensions, 31 listed parts), out/root.hfs and out/root.tc, then **all passed**
(one core, eight cores and waiting without a disk). The last commands package and check
out/fastboot/disk/boot.img without contacting a device. Inspect ../kc.log for compiler
failures. For a failed boot check out/klog.txt immediately, verify grub.tar and retry with
`S=90 tests/disk.sh 1` on a slow host. Each case replaces the previous log.

## 5. Drivers and the desktop kernel collection

Build the display drivers first to prepare the kernel SDK. The loop includes the five
diagnostic drivers after Desktop for build coverage. They stay out of the desktop collection.
Keep Bash's exit-on-error setting. The last link also supplies the display test in section 9.

```bash
tools/build-drivers.sh
for d in Y700Services Y700Usb Y700Touch Y700A830 Y700CpuPerf Y700Wifi Y700WifiNet Y700Ufs Desktop Y700GpuProbe Y700PowerProbe Y700UsbHost Y700UsbHostH2 Y700UsbOtg; do
  drivers/"$d"/build.sh
done
FW=0 tools/wifi/link-desk.sh
NATIVE="out/drivers/NativeGopDisplay.json out/drivers/NativeSoftGpu.json" LIST=out/drivers/collection.txt tools/link-collection.sh graphics
```

Expect driver audit messages and objects, then checked collections
`out/kc-deskwifinofw.bin` (69 parts) and `out/kc-graphics.bin` (53).
If an object is missing, check out/drivers/kernel-sdk.log and the first failed driver.
Verify firmware against section 2. `FW=0` omits Wi-Fi firmware holders from the link.
It still needs the firmware to build and the desktop needs a user-space uploader.
The UFS driver here is read-only. The optional daily wrapper is **not rehearsed**.
It defaults to a storage-writing build. For volatile data only, its invocation is
`SRC_COMMIT=$(git -C "$SRC" rev-parse HEAD) DATA=ram tools/ufs/daily-build.sh`.
This assumes an unchanged archive of that commit. The wrapper cannot verify it.

### Optional GPU plug-in for the Mac volume

The reference graphics build itself was **not rehearsed**. It needs additional sources,
Rust crates and linker tooling. With a network and the reference prerequisites, its entry
point is `(cd "$Y700_WORK/onepluspad-2pro-macos" && tools/build graphics --output "$Y700_WORK/out/m0-erhai-full" --inputs "$Y700_WORK/inputs")`.
Offline, use a matching graphics output in the same cache as section 2. Copy these
products first (skip this block if already built here).

```bash
mkdir -p "$Y700_WORK/out/m0-erhai-full"
(cd "$CACHE/out/m0-erhai-full" && cp -a --parents turnip/{mesa,builder,native} gpu-source metal.inputs.sha256 metal/{plugin.o,frontend.o,reporter.o,builder/out/metal/bridge/libnative_metal_bridge.a,builder/overlay/metal/frameworks} "$Y700_WORK/out/m0-erhai-full/")
```

Use a separate disposable GPU build folder. The check reads the source commits from
the reference pins and validates the Metal input stamp. Both the kernel image and
`gunyahvm-macos-appleclang:20260608` must be installed.

```bash
gpu=(python3 tools/gpu-userland/build.py --ref "$Y700_WORK/onepluspad-2pro-macos" --inputs "$Y700_WORK/inputs" --cache "$Y700_WORK/out/m0-erhai-full" --work "$Y700_WORK/agents/me/gpu")
"${gpu[@]}" check
"${gpu[@]}" all
```

Expect “nothing to download” and agents/me/gpu/graphics/NativeAdrenoMetal-unsealed.tar.
Missing Rust and metal2vulkan are harmless only for a matching prebuilt bridge. On a stale
stamp rebuild the reference products. Keep the tar private for signing.

## 6. System and data volumes on a Mac (not rehearsed)

This is a procedure for building the files, **not a complete recipe for the demonstrated
desktop**. Start at this project's root on a Mac with the section 2 reference checkout
beside it. Use a private folder outside both repositories on a volume supporting sparse
files and hard links. SystemOS is 16 GiB logical, Data 24 GiB, plus the original DMGs,
a second copy of OS and SystemOS in root.img and temporary files. Check free space first.

```bash
set -eo pipefail
umask 077
M="$(dirname "$PWD")/private-volumes"
A="$M/apple/26C5035r"
W="$M/build"
mkdir -m 700 "$M"
mkdir -p "$A" "$W"
cp tools/desktop/recipe.example.toml "$M/base.toml"
df -h "$M"
```

Put the three decrypted DMGs and three trust caches from section 2 directly in `$A`.
Keep the recipe, volumes and any Wi-Fi profile private. Set the account and password
in base.toml. The example supplies settings only. Each extra regular file needs a
`[[file]]` table with volume (Data or SystemOS), absolute source, relative destination
path in `path`, and optional numeric uid, gid and mode (493 for executable, 420 for data).
For a symlink use link instead of source. List the individual signed bundle files,
including metadata, in the recipe. The complete list and service settings remain open.

For the GPU, put the section 5 tar in `$M` and sign it before making the recipe or trust cache.

```bash
tools/gpu-userland/sign.sh "$M/NativeAdrenoMetal-unsealed.tar" "$M/signed"
```

Expect NativeAdrenoMetal.bundle and code hashes. Use a fresh destination on a retry.
For software rendering instead, `tools/build-drivers.sh` on macOS creates
out/drivers/NativeSoftMetal.bundle. Match the plug-in to the collection.

For Wi-Fi, configure Y700_BUILD_SSH in the Mac's ignored tools/local.env first.
Set `LINUX_WORK` to the absolute path printed by `echo "$Y700_WORK"` on Linux.
Both helpers otherwise look in the build account's default y700-macos directory.
They require the section 5 graphics source checkout, including out/m0-erhai-full/gpu-source.
The UniXNU files here come from the GPU pin, separate from UniXNU-native.

```bash
read -r -p "Absolute Linux work path: " LINUX_WORK
python3 tools/wifi/userland.py --build-root "${LINUX_WORK:?}" --work "$M/wifi"
python3 tools/wifi/firmware-dir.py --build-root "$LINUX_WORK" --out "$M/fw"
python3 tools/wifi/seed.py --base "$M/base.toml" --out "$M/recipe.toml" --userland "$M/wifi/root" --firmware "$M/fw"
```

Look for checked firmware and a mode-600 recipe. Its parent must be mode 700.
The helper prints example paths from another setup. Use the paths below. If omitting
Wi-Fi, use base.toml as recipe.toml and omit the Wi-Fi directory from the trust command.

```bash
python3 tools/desktop/build.py systemos --apple "$A" --work "$W" --recipe "$M/recipe.toml"
python3 tools/desktop/assemble_root.py --lock ../onepluspad-2pro-macos/pins/apple.lock.toml "$A/141-22233-021.dmg" "$W/systemos.img" "$W/root"
python3 tools/desktop/build.py data --apple "$A" --work "$W" --recipe "$M/recipe.toml" --data-mib 24576
python3 tools/desktop/trust.py "$A" "$W/desktop.tc" "$M/signed/NativeAdrenoMetal.bundle" "$M/wifi/root"
(cd "$W" && shasum -a 256 scratch-data.img desktop.tc)
```

Expect APFS checks, root/root.img and root/root.json, data.img, packed scratch-data.img
and desktop.tc. Use a fresh output directory if root files already exist. Trust must
cover **every** added signed Mach-O. Add any other signed paths to the last Python
command and check the printed hashes. Three Apple modules alone omit your additions.
Rebuild trust after signing changes. Privately stage the packed seed and trust cache in
`$Y700_WORK/private` on Linux and compare both hashes before listing them. Keep root.img
separate. Packaging never installs it.

## 7. Partitions on the tablet (not rehearsed, skip for packaging)

The desktop reads its system from a partition `macos_root` (48 GiB) and the store build writes `macos_data`, both on the internal storage's
first unit, made by shrinking `userdata`. **This erases Android's data, and a mistake can make the tablet unbootable.** There is no script for it here:
the authors did it once, by hand, with `sgdisk`, after saving both copies of the partition table. If you cannot do it without instructions, do not do
it.

`tools/write_root.py root.img PARTITION SHA256 --disk-guid ... --part-guid ... --first-lba ... --blocks ...` on the tablet's Linux writes the system
volume. Without `--yes-write` it only checks. It refuses a partition whose name, type, identifiers or place are not what you gave.

The numbers of the authors' tablet are compiled into the drivers, as a guard: `drivers/Y700Ufs/Y700UfsDataPlace.h` and the `y700-ufs-*` boot arguments. Yours
are others, so the storage driver will refuse your tablet until you have put your own numbers there, in `tools/mkadt.py` and in the host tests.

## 8. Package a desktop image on Linux

Return to the archived repo from section 3. Choose **one** pair. For a packaging
test with no Mac or tablet, create a throwaway packed blank disk, dummy trust bytes
and a fictitious GPT value. **Never boot this image.** This verifies packaging only.
The allowlist checks the byte hashes, not whether a volume or trust cache is usable.

```bash
mkdir -m 700 "$Y700_WORK/mock"
truncate -s 1M "$Y700_WORK/mock/blank"
python3 tools/desktop/packed_ramdisk.py "$Y700_WORK/mock/blank" "$Y700_WORK/mock/scratch-data.img"
printf 'TEST ONLY' > "$Y700_WORK/mock/desktop.tc"
pair=mock
gpt=00000000-0000-0000-0000-000000000000,1
```

For real files instead (**not rehearsed**), set `pair=private` and set `gpt` to your
backed-up GPT disk label ID (36-character GUID) followed by a comma and the decimal
partition count, with no spaces. Confirm the seed and trust cache hashes against
section 6 before proceeding. Use regular files with one link, at most 256 MiB for
the packed seed and 16 MiB for trust. Do not supply data.img or set DISK.

Both paths below assume a fresh archive. This creates an ignored local allowlist.
If it exists, inspect the pairs and add only the reviewed line by hand. The two
hashes are in seed, trust order. The remaining text labels the pair.

```bash
list=tools/ufs/desktop-seeds.local.sha256
test ! -e "$list"
seed=$(sha256sum "$Y700_WORK/$pair/scratch-data.img" | cut -d' ' -f1)
trust=$(sha256sum "$Y700_WORK/$pair/desktop.tc" | cut -d' ' -f1)
printf '%s %s %s\n' "$seed" "$trust" "$pair" > "$list"
ARGS=$(tr '\n' ' ' <<EOF
sheng-smp=1 dyld_flags=8 native-gop-display-gpu-fence=1 rootauth=0 union-hide-lower=1 offline-apfs-load=1 acm_fastsim=1 panic_on_crash_disabled=1
data-persist=0 data-volatile-mib=1536 data-volatile-reserve-mib=512
k27-deny-exec=/usr/libexec/mobileactivationd,/usr/libexec/watchdogd,/usr/libexec/PerfPowerServices
y700-ufs=2 y700-ufs-wake=1 y700-ufs-publish=macos_root y700-ufs-expect-gpt=$gpt y700-delay-spin-us=20 piano-reset-after=900
y700-usb-console=1 y700-usb-input=1 native-gop-display-sample=0 native-gop-display-copy-threads=1 y700-dmt=6 ca-triple-buffer=1
y700-gpu-stage=9 y700-gpu-acd=1 y700-gpu-level=7 y700-gpu-user-vm=1
y700-touch=1 y700-touch-gestures=1 y700-touch-scroll-px=10 y700-cpu-mhz=300 y700-cpu-perf=2 y700-cpu-perf-at=90 y700-cpu-perf-ramp=1
y700-wifi=8 y700-wifi-net=2 y700-wifi-en0=0
EOF
)
ARGS=${ARGS% }
KC=out/kc-deskwifinofw.bin UFS=1 GPU=1 CPUPERF=1 WIFI=1 DISPLAY_ON=1 DISPLAY_IDENTITY=1 DESKTOP=1 SEED="/y/$pair/scratch-data.img" TRUST="/y/$pair/desktop.tc" \
  tools/fastboot-image.sh y700 desktop "$ARGS"
(cd out/fastboot/desktop && sha256sum -c SHA256SUMS)
```

Expect four live-tree checks, an Android v4 image and three OK lines.
The boot line includes arguments added by tools/bundle.sh and must fit in 1,023
ASCII bytes. Keep ARGS on a single line after expansion. On refusal check the exact
collection, local hash pair and live DTB before retrying. Do not relax the checks.
After the mock test keep the image away from hardware. Remove just the throwaway
entry created above, preserving any other entries.

```bash
if [ "$pair" = mock ]; then
  sed -i "/^$seed $trust mock$/d" "$list"
fi
```
A real build needs a separate output name or a fresh work area.

## 9. Run tests

Run from the archived repo after section 5. These tests use fake devices or QEMU.
The two tablet suites use stand-ins. The image test runs a loader in QEMU.
There is no hardware step. Run suites serially in a given copy because they
replace the same files in out/. Expect zero exit status and no failed cases.
Use the first failed case and save out/klog.txt before another emulator run. Some suites also save per-case logs.

```bash
tests/local-env-test.sh
tests/gpu-tools.sh
tests/root-image-test.sh
tests/run-in-container.sh bash tests/fb-tablet-test.sh
tests/on-tablet-test.sh
python3 tests/input-forward-test.py
tests/run-in-container.sh bash tests/pmic-reset.sh
tests/run-in-container.sh bash tests/touch.sh
for n in usb-input ncm; do
  IMAGE=gunyahvm-macos-kit-build:1a685a24600754c0 tests/run-in-container.sh env CXX=g++-13 bash "tests/$n.sh"
done
```

GPU checks need both firmware sets and the live device tree. Look for three firmware checks and no skip lines even when the script exits successfully. The Linux SQE and AQE are intentional negative examples. Both mock suites end with
`all passed` on Linux; on a Mac one case of `tests/on-tablet-test.sh` fails (`usbhost2: session done`). The last two C++ tests use the
kernel container because the tool image lacks Clang's sanitizer runtimes.
On a Mac with command line tools, run `tests/rotated-map.sh` from a complete checkout.
It needs osascript, y700-rotated.js and the checked-in touch-rotation-map.
The other four native tests can also run there as `tests/pmic-reset.sh`,
`tests/usb-input.sh`, `tests/touch.sh` and `tests/ncm.sh` (Mac variants not rehearsed).

Build the loader before testing installation. The fake card needs root **inside
the disposable container only**. Keep the repository read-only in that command.

```bash
tests/run-in-container.sh bash loader/build.sh
docker run --rm --network none -u 0 -v "$PWD:/w:ro" -w /w y700-tools:1 bash tests/install-test.sh
tests/run-in-container.sh bash tests/all.sh
```

Expect out/run.efi and the fake card checks. The last two emulator cases
deliberately hang until reset and can take several minutes each. Check the archive
layout and the root UUID in boot/grub/early-uuid.cfg if the stand-in never boots.

```bash
S=20 tests/disk.sh
tests/smp.sh
tests/stop.sh
S=20 tests/kexts.sh
S=20 tests/display.sh
S=20 tests/fastboot.sh
```

S is the capture delay in seconds on this host. Keep the 40-second SMP default for stuck cores and timeout cases. A 20-second capture missed the end of those cases. On a slower machine remove the
override to use each suite's longer default. The stop test has its own timeouts.
For missing graphics drivers, repeat the NATIVE link in section 5.

## 10. Limits of this rehearsal

The offline build starts from pinned source and cached reference products.
The online bootstrap, signing, complete private recipe, real volumes, partition
layout and hardware boot remain unverified. Firmware extraction is manual.
The SD card Linux installation and Aloha UEFI are separate projects. Historical
agent paths in comments are not prerequisites.
