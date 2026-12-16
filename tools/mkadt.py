#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Apple device tree + BOOT.BIN for a bare kernel (no drivers), from the reference's own generator.
Targets: y700 (memory from y700-memory.json) and qemu (the emulator's virt machine, for testing the loader)."""
import argparse, hashlib, json, os, re, runpy, shutil, struct, subprocess, sys, tempfile, tomllib, zlib
from pathlib import Path
p = argparse.ArgumentParser()
p.add_argument('--reference', type=Path, required=True); p.add_argument('--native', type=Path, required=True)
p.add_argument('--target', choices=('y700', 'qemu'), required=True); p.add_argument('--memory', type=Path)
p.add_argument('--kernel', type=Path, required=True); p.add_argument('--args', required=True); p.add_argument('--output', type=Path, required=True)
p.add_argument('--disk', type=Path, help='memory root disk: PREFIX of PREFIX.tc and PREFIX.hfs (tools/mkramdisk.sh) or PREFIX.img (tools/mkapfs.sh)')
p.add_argument('--disk-apart', action='store_true', help='leave the disk out of the bundle: the loader reads it from the card into high memory (loader/disk.h)')
p.add_argument('--display', action='store_true', help="add /arm-io/gop-display, the node that E's NativeGopDisplay works on; without it the tree has no display")
p.add_argument('--seed', type=Path, help='K1 desktop: the packed Data seed (DBRDISK1, tools/desktop/build.py) for the PackedRAMDisk slot; no rd=md0 disk')
p.add_argument('--trust', type=Path, help='K1 desktop: the trust cache bundle that goes with --seed (tools/desktop/trust.py)')
p.add_argument('--memory-mib', type=int, help='K1 desktop, emulator: the machine has this much memory (-m), the kernel gets it less the top 256 MiB')
p.add_argument('--virtio', default='', help='K1 desktop, emulator: comma-separated virtio-mmio transport numbers of QEMU virt (0x0a000000 + 0x200 n) to put into /arm-io')
p.add_argument('--display-identity', action='store_true', help='add sRGB display identity (/product artwork-display-gamut, ideal-screen-colorspace, oled-display=0) and /chosen kernel-ctrr-to-be-enabled=0')
p.add_argument('--desktop', action='store_true', help="K4: the tablet's desktop: a collection with Y700Ufs and K1's desktop drivers, with exactly a listed Data seed and trust cache (tools/ufs/desktop-seeds.sha256), no disk, no rd=")
p.add_argument('--ufs', type=Path, metavar='LIVE_DTB', help="K4, tablet only: /chosen/y700-ufs for Y700Ufs, from the tablet's live device tree, which must have the addresses the driver was built for")
p.add_argument('--gpu', type=Path, metavar='LIVE_DTB', help="G0, tablet only: /chosen/y700-gpu for Y700GpuProbe, from the tablet's live device tree, which must have the addresses the probe was built for")
p.add_argument('--cpuperf', type=Path, metavar='LIVE_DTB', help="C1, tablet only: /chosen/y700-cpuperf for Y700CpuPerf, from the tablet's live device tree, which must have the SCMI channel, doorbell, perf domains and CPU sensors the driver was built for")
p.add_argument('--wifi', type=Path, metavar='LIVE_DTB', help="WF, tablet only: /chosen/y700-wifi for Y700Wifi, from the tablet's live device tree, which must have the PCIe0 path, pins and supplies the driver was built for")
a = p.parse_args(); R = a.reference
if a.ufs and a.target != 'y700': sys.exit('--ufs is for the tablet only: the emulator has no UFS, and Y700Ufs touches nothing without /chosen/y700-ufs')
if a.gpu and a.target != 'y700': sys.exit('--gpu is for the tablet only: the emulator has no Adreno, and Y700GpuProbe touches nothing without /chosen/y700-gpu')
if a.cpuperf and a.target != 'y700': sys.exit('--cpuperf is for the tablet only: the emulator has no SCMI firmware, and Y700CpuPerf touches nothing without /chosen/y700-cpuperf')
if a.wifi and a.target != 'y700': sys.exit('--wifi is for the tablet only: the emulator has no WCN7861, and Y700Wifi touches nothing without /chosen/y700-wifi')
image = [f for f in (a.disk.with_suffix('.hfs'), a.disk.with_suffix('.img')) if f.exists()] if a.disk else [None]
if a.seed and (a.disk or not a.trust or (a.target != 'qemu' and not a.desktop)): sys.exit('--seed goes with --trust, without --disk, for the emulator (or with --desktop)')
if len(image) != 1: sys.exit(f'{a.disk}: there must be exactly one of .hfs and .img')
image = image[0]
# K4: every input that goes into the bundle is read once here, and the checks below look at those same bytes. A collection with the UFS driver
# Y700Ufs boots our own memory disk or none (Apple's recovery disks have programs that erase disks): the disk's image and trust cache must be,
# byte for byte, what tools/mkramdisk.py makes from out/init.elf (tools/ufs/owndisk.py); no links; inside the bundle, not apart; no seed.
kernel_bytes = a.kernel.read_bytes()
ufs = b'com.y700.driver.Y700Ufs' in kernel_bytes
if ufs:
    own = runpy.run_path(str(Path(__file__).resolve().parent / 'ufs/owndisk.py'))
    if a.disk_apart or (a.seed and not a.desktop) or (a.desktop and not a.seed):
        sys.exit(f'refused: {a.kernel} has the UFS driver Y700Ufs, which may only boot with our own memory disk inside the bundle, none, or (--desktop) the listed desktop seed')
    if a.desktop:
        # K4 desktop mode: exactly the seed of K1's packed Data volume (not a boot disk) and its trust cache, both on the reviewed list, read once here
        # and embedded as read; only with the desktop collection (NativeRamBlock and IOgPTPPlugin in it, no NativeVirtioBlock); no rd= root disk.
        if a.disk: sys.exit('refused: --desktop boots no --disk')
        # rd= and rootdev= are the same to XNU (IOKitBSDInit.cpp IOFindBSDRoot): neither may name a root disk here
        if any(x.startswith(('rd=', 'rootdev=')) for x in a.args.split()): sys.exit('refused: --desktop boots no rd=/rootdev= root disk')
        # The collection is exactly one of the listed desktop collections: tools/ufs/collection-deskufs.txt, or the same with K3's USB live log
        # (collection-deskufs-usb.txt, desk2); tests/collection.py on the very bytes read above, not on the file again.
        here = Path(__file__).resolve().parent
        # G7/G8 (desk3): or collection-deskgpu.txt, desk2's without NativeSoftGpu and with the GPU driver Y700A830 (and the --gpu property).
        lists, why = ('ufs/collection-deskufs.txt', 'ufs/collection-deskufs-usb.txt', 'ufs/collection-deskgpu.txt',
                      'ufs/collection-deskgputouch.txt'), []   # desk7t: the GPU collection plus K5f's Y700Touch
        lists += ('cpuperf/collection-deskgpu-cpuperf.txt', 'cpuperf/collection-deskgputouch-cpuperf.txt')   # C1: the GPU desktops plus Y700CpuPerf (tools/cpuperf/link-desk.sh [TOUCH=1])
        lists += ('ufs/collection-deskufs-storero.txt', 'ufs/collection-deskufs-storerw.txt', 'ufs/collection-deskgputouch-cpuperf-storero.txt',
                  'ufs/collection-deskgputouch-cpuperf-storerw.txt')   # W1: the store builds (tools/ufs/link-store.sh); arguments paired below
        lists += ('wifi/collection-deskwifi.txt', 'wifi/collection-deskwifi-nofw.txt')   # WM: desk7m's collection plus Y700WifiNet (and WF's firmware holders) (tools/wifi/link-desk.sh [FW=0])
        lists += ('ufs/collection-deskwifi-nofw-storerw.txt',)   # W2: the daily desk, WM's nofw Wi-Fi collection with Y700UfsStoreRW (tools/ufs/link-store.sh wifi rw)
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / 'kc.bin').write_bytes(kernel_bytes)
            for name in lists:
                r = subprocess.run([sys.executable, '-I', str(here.parent / 'tests/collection.py'), str(Path(tmp) / 'kc.bin'), str(here / name)],
                                   capture_output=True, text=True)
                if not r.returncode: break
                why.append(f'{name}: {(r.stdout + r.stderr).strip()[-200:]}')
        if r.returncode: sys.exit('refused: --desktop needs exactly one of the collections ' + ', '.join(f'tools/{n}' for n in lists) + ': ' + ' | '.join(why))
        # The seed and its trust cache: a listed pair, both hashed on the bytes read here and embedded below.
        pair_files = [f for f in (here / 'ufs/desktop-seeds.sha256', here / 'ufs/desktop-seeds.local.sha256') if f.exists()]     # .local: your own, not in git
        pairs = {tuple(l.split()[:2]) for f in pair_files for l in f.read_text().splitlines() if l.strip() and not l.startswith('#')}
        try:
            seed_bytes, desk_trust = own['read_once'](a.seed, 256 << 20), own['read_once'](a.trust, 16 << 20)
        except (OSError, ValueError) as e:
            sys.exit(f'refused: --desktop: {e}')
        if (hashlib.sha256(seed_bytes).hexdigest(), hashlib.sha256(desk_trust).hexdigest()) not in pairs:
            sys.exit('refused: --desktop: this seed and trust cache are not a pair on tools/ufs/desktop-seeds.sha256 (or desktop-seeds.local.sha256)')
    try:
        image_bytes, trust_bytes = (own['read_once'](image), own['read_once'](a.disk.with_suffix('.tc'))) if a.disk else (b'', b'')
        why = a.disk and own['refusal'](image_bytes, trust_bytes, own['read_once']('out/init.elf'))
    except (OSError, ValueError) as e:
        why = str(e)
    if why: sys.exit(f'refused: {a.kernel} has the UFS driver Y700Ufs, which may only boot with our own disk out/root or none; {a.disk}: {why}')
elif a.desktop:
    sys.exit('refused: --desktop is for a collection with Y700Ufs')
else:
    image_bytes = image.read_bytes() if a.disk and not a.disk_apart else b''
    trust_bytes = a.disk.with_suffix('.tc').read_bytes() if a.disk else b''
# These make reference A's kernel write its own tablet's bytes in the PMIC (SDAM): nobody has checked who uses them on the Y700.
# W1 (docs/w1-ufs-data.md sections 2, 5.3): the persistent Data store's arguments go only with a store build, and a store build only with them.
# Each of these at most once; Y700UfsStoreRO: data-persist=1 (the probe); Y700UfsStoreRW: data-persist=1 or 2, or the T1 test (y700-ufs-wtest=256,
# no data-persist, not a desktop); y700-ufs-data is exactly macos_data's; data-store-lba=22751232 with every data-persist; init/erase only with
# data-persist=2 and never together; reference A's destructive data-store-replace/sheng-data-reset never with a store build.
STORE_ARGS = ('y700-ufs-data', 'data-persist', 'data-store-lba', 'y700-ufs-store-init', 'y700-ufs-store-erase', 'y700-ufs-wtest', 'data-store-replace',
              'sheng-data-reset', 'data-store-flatten', 'y700-ufs', 'y700-ufs-publish', 'y700-store-virtio', 'y700-data-required')
words = a.args.split(); val = {}
for k in STORE_ARGS:
    hits = [x for x in words if x == k or x.startswith(k + '=')]
    if len(hits) > 1: sys.exit(f'refused: {k} given {len(hits)} times')
    if hits: val[k] = hits[0].partition('=')[2]
store_rw, store_ro = b'com.y700.driver.Y700UfsStoreRW' in kernel_bytes, b'com.y700.driver.Y700UfsStoreRO' in kernel_bytes
if store_rw or store_ro:
    persist = val.get('data-persist', '0')
    if persist not in ('0', '1', '2'): sys.exit('refused: data-persist is 0, 1 or 2')
    if 'data-store-replace' in val or 'sheng-data-reset' in val: sys.exit('refused: a store build never takes data-store-replace/sheng-data-reset (y700-ufs-store-erase=1 starts over)')
    if val.get('y700-ufs-data') != '0DAA0B20-CF3C-4661-B2D8-AD6C53337EC8,22751232,123871226': sys.exit("refused: a store build needs y700-ufs-data=macos_data's GUID,22751232,123871226")
    if persist != '0' and val.get('data-store-lba') != '22751232': sys.exit('refused: data-persist needs data-store-lba=22751232')
    if ('y700-ufs-store-init' in val or 'y700-ufs-store-erase' in val) and not (store_rw and persist == '2'): sys.exit('refused: y700-ufs-store-init/erase need the write build and data-persist=2')
    if 'y700-ufs-store-init' in val and 'y700-ufs-store-erase' in val: sys.exit('refused: y700-ufs-store-init and y700-ufs-store-erase together')
    if any(val.get(k, '1') != '1' for k in ('y700-ufs-store-init', 'y700-ufs-store-erase')): sys.exit('refused: y700-ufs-store-init/erase take =1 only')
    if 'y700-ufs-wtest' in val:
        if not store_rw or val['y700-ufs-wtest'] != '256' or persist != '0' or a.desktop: sys.exit('refused: y700-ufs-wtest=256 goes with the write build, no data-persist, no desktop')
    elif store_ro and persist != '1': sys.exit('refused: Y700UfsStoreRO goes with data-persist=1 (the probe)')
    elif store_rw and persist not in ('1', '2'): sys.exit('refused: Y700UfsStoreRW goes with data-persist=1 or 2, or y700-ufs-wtest=256')
    if 'data-store-flatten' in val: sys.exit('refused: data-store-flatten is for later (owner, 2026-12-14)')
    # W2: y700-data-required=1 (NativeUfsStoreBridge.cpp: a panic instead of the RAM-disk fallback) only where the store must be live
    if 'y700-data-required' in val and not (store_rw and persist == '2' and val['y700-data-required'] == '1'): sys.exit('refused: y700-data-required=1 goes with the write build and data-persist=2')
    # The transport for the target: the tablet's UFS read mode, or the emulator's stand-in; macos_root published on a desktop, nothing on T1.
    if a.target == 'y700':
        if val.get('y700-ufs') != '2' or 'y700-store-virtio' in val: sys.exit('refused: a store build on the tablet needs y700-ufs=2 and no y700-store-virtio')
        if val.get('y700-ufs-publish') != ('macos_root' if a.desktop else None): sys.exit('refused: y700-ufs-publish must be macos_root on a desktop and absent on T1')
    elif val.get('y700-store-virtio') != '1' or val.get('y700-ufs-publish') != 'macos_root' or 'y700-ufs' in val:
        sys.exit('refused: a store build in the emulator needs y700-store-virtio=1, y700-ufs-publish=macos_root and no y700-ufs')
    resets = [x.partition('=')[2] for x in words if x.startswith('piano-reset-after=')]   # bundle.sh's 60 only without one of the caller's (W3); the kernel and the store take the last
    if store_rw and persist == '2' and resets and not (resets[-1].isdigit() and int(resets[-1]) >= 120): sys.exit('refused: piano-reset-after under 120 s leaves no room for the quiesce')
    # Outside --desktop a store build is exactly the T1 collection (with y700-ufs-wtest above); a desktop store build was matched with the lists above.
    if not a.desktop:
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / 'kc.bin').write_bytes(kernel_bytes)
            here = Path(__file__).resolve().parent
            r = subprocess.run([sys.executable, '-I', str(here.parent / 'tests/collection.py'), str(Path(tmp) / 'kc.bin'), str(here / 'ufs/collection-ufs-storerw.txt')],
                               capture_output=True, text=True)
        if r.returncode or 'y700-ufs-wtest' not in val: sys.exit('refused: outside --desktop a store build is only T1 (tools/ufs/collection-ufs-storerw.txt, y700-ufs-wtest=256)')
elif any(k in val for k in ('y700-ufs-data', 'y700-ufs-store-init', 'y700-ufs-store-erase', 'y700-ufs-wtest', 'y700-data-required')) or val.get('data-persist', '0') != '0':
    sys.exit('refused: the persistent Data store arguments (y700-ufs-data, data-persist=1/2, init, erase, wtest) go only with a Y700UfsStore build')
PMIC = ('piano-reset-to', 'piano-boot-guard', 'piano-rtc', 'piano-sleep', 'piano-reset-cause-sdam')
if bad := [x for x in a.args.split() if x.startswith(PMIC)]: sys.exit(f'refused, these boot arguments write to the PMIC: {bad}')
mem = runpy.run_path(str(R / 'tools/erhai-memory.py')); pack = runpy.run_path(str(R / 'tools/boot-build-kc.py'))
dts = (R / 'boards/erhai/erhai.dts').read_text()
dts = dts.replace('OnePlus Pad 2 Pro', 'Legion Y700 Gen4').replace('oneplus,erhai', 'lenovo,elden')
if a.target == 'y700':
    L = mem['load'](a.memory); fb = (0xfc800000, 0x2b00000, 1904, 3040); PPI = 408     # 8.8 inches across
else:                                                     # -M virt -m 2048: one bank at 1 GiB, log area at the top, firmware above 0x7c000000
    # like the Y700: a hole inside the kernel's memory and free memory below it
    L = dict(banks=[[0x40000000, 0xC0000000]], main=[[0x50000000, 0x6f700000], [0x70000000, 0x7c000000]], excluded=[[0x6f700000, 0x70000000]], outside=[[0x44000000, 0x4c000000]]); fb = (0, 0, 800, 600); PPI = 110
    if a.disk and a.disk_apart and image.stat().st_size > 64 << 20:
        # -m 6144, with all of the Y700's holes, the disk touching the second one as it does there. The emulator's firmware keeps something at 0x140000000,
        # so the second hole is closer to the first: then 2296 MiB are free for the disk. A larger one, up to 3.6 GiB, goes behind that with -m 8192.
        top = 0x1c0000000 if image.stat().st_size <= 2296 << 20 else 0x240000000      # tests/boot.sh knows the same limit
        L |= dict(banks=[[0x40000000, top]], main=[[0x80000000, 0xaf700000], [0xb0000000, 0xb0400000], [0xb0800000, top - 0x10000000]], excluded=[[0xaf700000, 0xb0000000], [0xb0400000, 0xb0800000]])
    elif a.disk and image.stat().st_size > 64 << 20:        # -m 6144, with the Y700's distance from the kernel's base to the first hole: 759 MiB
        L |= dict(banks=[[0x40000000, 0x1c0000000]], main=[[0x80000000, 0xaf700000], [0xb0000000, 0x1b0000000]], excluded=[[0xaf700000, 0xb0000000]])
    if a.memory_mib:                                      # K1: the desktop; the Y700's first hole behind 759 MiB as above, the top 256 MiB left to the firmware
        top = 0x40000000 + (a.memory_mib << 20)
        L |= dict(banks=[[0x40000000, top]], main=[[0x80000000, 0xaf700000], [0xb0000000, top - 0x10000000]], excluded=[[0xaf700000, 0xb0000000]])
    dts = re.sub(r'reserved-memory \{.*?\n    \};', 'reserved-memory { #address-cells = <2>; #size-cells = <2>; ranges; };', dts, flags=re.S)
    for n in [int(x) for x in a.virtio.split(',') if x]:   # K1: read-only disks for NativeVirtioBlock (drivers/Desktop), polled: no interrupts
        assert 0 <= n < 32
        dts += f'/ {{ virtio_mmio@{0xa000000 + n * 0x200:x} {{ compatible = "virtio,mmio"; reg = <0x0 {0xa000000 + n * 0x200:#x} 0x0 0x200>; dma-coherent; unixnu,adt-name = "virtio-mmio{n}"; }}; }};\n'
if a.disk_apart: L = L | dict(excluded=L['excluded'] + [[0, 0]])     # an unused pair, where the loader writes the disk's place
cells = ' '.join(f'{s >> 32:#x} {s & 0xffffffff:#x} {(e - s) >> 32:#x} {(e - s) & 0xffffffff:#x}' for s, e in L['banks'])
assert dts.count('/* XNU_RAM_REG */') == 1
dts = dts.replace('memory@0', f'memory@{L["banks"][0][0]:x}').replace('/* XNU_RAM_REG */', f'reg = <{cells}>;')
# The display node, as boards/erhai/gop.toml has it. The tablet's numbers are the ones its loader logged (2026-12-11); loader/xnu.h compares them with the
# firmware's and does not start the kernel when they differ. The emulator's firmware picks the address at each boot: base 0 asks the loader to fill in all.
GOP = f'''[arm-io.gop-display.string]
compatible = "paravirtualizedgraphics,gpu"
framebuffer-format = "x8r8g8b8"
[arm-io.gop-display.u32]
native-gop-display = 1
refresh-hz = 60
framebuffer-width = {fb[2]}
framebuffer-height = {fb[3]}
framebuffer-stride = {fb[2] * 4}
panel-width-mm = {round(fb[2] / PPI * 25.4)}
panel-height-mm = {round(fb[3] / PPI * 25.4)}
[arm-io.gop-display.u64]
framebuffer-base = {fb[0]:#x}
framebuffer-size = {fb[1]:#x}
'''
with tempfile.TemporaryDirectory() as tmp:
    W = Path(tmp); dev = W / 'board'
    for d in ('tooling/adt', 'dts', 'configs'): (dev / d).mkdir(parents=True)
    gen = dev / 'tooling/adt/make-piano-adt.py'; shutil.copyfile(a.native / 'tooling/adt/make-piano-adt.py', gen)
    text = (R / 'boards/erhai/board.toml').read_text().replace('product-name = "OnePlus Pad 2 Pro"', 'product-name = "Legion Y700"')
    if a.disk: assert text.count('packed_data_ramdisk = true') == 1; text = text.replace('packed_data_ramdisk = true', 'packed_data_ramdisk = false')
    # not for the Y700: the nodes that lead erhai's drivers to PMIC bytes and the torch
    for cut in (r'(?m)^\[adt\.chosen\.erhai-torch\.u64\]\n(?:(?!\[).*\n)*', r'(?m)^sdam_(?:ppid|offset|stage_offset) = .*\n(?=(?:(?!\[).*\n)*\[boot\.menu\])'):
        text, n = re.subn(cut, '', text); assert n, cut
    (W / 'in.toml').write_text(text); pack['write_identity_with_tail'](W / 'in.toml', W / 'id.toml', None, False)
    (dev / 'board.toml').symlink_to(W / 'id.toml'); (dev / 'dts/piano.dts').write_text(dts); (dev / 'configs/k27-gop-display.toml').write_text(GOP if a.display else '')
    pack['stage_adt_sources'](W); c = W / 'UniXNU-sm8750-common/dts'; c.mkdir(parents=True)
    inc = (R / 'boot/adt/dts/sm8750.dtsi').read_text()
    if a.target == 'qemu':                                # GICv3 and PSCI of the virt machine
        for i in range(8): inc = inc.replace('reg = <0x0 %s>;' % hex((i >> 1 & i >> 2 & 1) * 0x10000 + (i % 6) * 0x100), f'reg = <0x0 {i:#x}>;')
        inc = inc.replace('interrupt-controller@16000000', 'interrupt-controller@8000000').replace('<0x0 0x16000000 0x0 0x10000>', '<0x0 0x8000000 0x0 0x10000>')
        inc = inc.replace('<0x0 0x16080000 0x0 0x200000>', '<0x0 0x80a0000 0x0 0xf60000>').replace('<0x0 0x40000>', '<0x0 0x20000>').replace('"smc"', '"hvc"').replace('<19200000>', '<62500000>')
    (c / 'sm8750.dtsi').write_text(inc)
    b = tomllib.loads(text); t = W / 'out.adt'
    subprocess.run([sys.executable, gen, t, '--identity', W / 'id.toml', '--root-volume-uuid', b['payload']['adt']['root_match_volume_uuid'],
                    '--systemos-uuid', b['adt']['chosen']['string']['owner-systemos-uuid'], '--unique-chip-id', pack['PLACEHOLDER_ECID'], '--no-bt-address', *([] if a.display else ['--no-gop-display']), *(['--data', '--trust'] if a.disk or a.seed else [])],
                   check=True, env=dict(os.environ, UNIXNU_RESEARCH=str(W), PYTHONDONTWRITEBYTECODE='1'))
    tree = t.read_bytes()
assert b'erhai-boot' not in tree and b'erhai-torch' not in tree
# the loader's own property, then the reference's memory properties
real = mem['update_adt']; g = real.__globals__; q = lambda v: struct.pack('<Q', v)
orig = struct.pack('<Q', L['main'][0][0])
tree = real(tree, L)
def add(blob, name, value):
    def visit(o, depth):
        n, k = struct.unpack_from('<II', blob, o); o += 8; props = []
        for _ in range(n):
            key, l = struct.unpack_from('<32sI', blob, o); props.append((key.rstrip(b'\0'), blob[o+36:o+36+l])); o += 36 + (l + 3 & ~3)
        if depth == 1 and dict(props).get(b'name', b'').rstrip(b'\0') == b'chosen': props.append((name, value))
        out = [struct.pack('<II', len(props), k)] + [x for kk, v in props for x in (struct.pack('<32sI', kk, len(v)), v, bytes(-len(v) % 4))]
        for _ in range(k): s, o = visit(o, depth + 1); out.append(s)
        return b''.join(out), o
    r, e = visit(0, 0); assert e == len(blob); return r
tree = add(tree, b'y700-main-base', orig)
def fdt(blob):                                             # flattened device tree -> [(path, {property: bytes})]
    _, _, ost, ostr = struct.unpack_from('>4I', blob); o, path, out = ost, [], []
    while True:
        tok, = struct.unpack_from('>I', blob, o); o += 4
        if tok == 1: e = blob.index(b'\0', o); path.append(blob[o:e].decode()); o = (e + 4) & ~3; out.append(('/'.join(path), {}))
        elif tok == 2: path.pop()
        elif tok == 3:
            l, n = struct.unpack_from('>II', blob, o); o += 8; k = blob[ostr + n:blob.index(b'\0', ostr + n)].decode(); out[-1][1][k] = blob[o:o + l]; o = (o + l + 3) & ~3
        elif tok == 9: return out
if a.ufs:                                                  # K4: drivers/Y700Ufs/Y700UfsHw.h has the same numbers; the driver compares them again
    nodes = fdt(a.ufs.read_bytes())
    def one(compat):
        hit = [(n, p) for n, p in nodes if compat.encode() + b'\0' in p.get('compatible', b'') and p.get('status', b'okay\0') == b'okay\0']
        if len(hit) != 1: sys.exit(f'--ufs: {len(hit)} enabled nodes with compatible {compat} in {a.ufs}')
        return hit[0][1]
    cells = lambda v: struct.unpack(f'>{len(v) // 4}I', v)
    reg = lambda p: (cells(p['reg'])[0] << 32 | cells(p['reg'])[1], cells(p['reg'])[2] << 32 | cells(p['reg'])[3])
    hc = one('qcom,sm8750-ufshc'); spi = cells(hc['interrupts']); sid = cells(hc['iommus'])
    byhandle = {cells(p['phandle'])[0]: p for _, p in nodes if 'phandle' in p}
    linked = lambda prop: byhandle[cells(hc[prop])[0]]                   # the node a phandle of the controller names
    got = dict(hc=reg(hc), phy=reg(linked('phys')), gcc=reg(linked('power-domains'))[0], tcsr=reg(one('qcom,sm8750-tcsr'))[0],
               smmu=reg(linked('iommus')), sid=sid[1] if len(sid) == 3 and not sid[2] else None, spi=spi[1] if spi[0] == 0 else None)
    want = dict(hc=(0x1d84000, 0x3000), phy=(0x1d80000, 0x2000), gcc=0x100000, tcsr=0xf204008, smmu=(0x15000000, 0x100000), sid=0x60, spi=265)
    if got != want: sys.exit(f'--ufs: the live device tree differs from what Y700Ufs was built for: {got} != {want}')
    tree = add(tree, b'y700-ufs', struct.pack('<8Q', want['hc'][0], want['phy'][0], want['gcc'], want['tcsr'], want['smmu'][0], want['sid'], want['spi'], 0))
    print('y700-ufs: addresses checked against', a.ufs, file=sys.stderr)
if a.gpu:                                                  # G0: paths, compatibles, cell layouts, ranges and windows: tools/gpuprobe/livecheck.py
    sys.path.insert(0, str(Path(__file__).resolve().parent / 'gpuprobe')); import livecheck
    try: tree = add(tree, b'y700-gpu', livecheck.chosen_value(a.gpu.read_bytes()))
    except livecheck.Refused as e: sys.exit(f'--gpu: the live device tree {a.gpu} is not what Y700GpuProbe was built for: {e}')
    print('y700-gpu: addresses checked against', a.gpu, file=sys.stderr)
if a.cpuperf:                                              # C1: channel, doorbell, perf domains, CPU sensors: tools/cpuperf/cpucheck.py
    sys.path.insert(0, str(Path(__file__).resolve().parent / 'cpuperf')); import cpucheck
    try: tree = add(tree, b'y700-cpuperf', cpucheck.chosen_value(a.cpuperf.read_bytes()))
    except cpucheck.Refused as e: sys.exit(f'--cpuperf: the live device tree {a.cpuperf} is not what Y700CpuPerf was built for: {e}')
    print('y700-cpuperf: channel, doorbell, perf domains and CPU sensors checked against', a.cpuperf, file=sys.stderr)
if a.wifi:                                                 # WF: the PCIe0 windows, the pins, the endpoint and its stream, the supplies: tools/wifi/wificheck.py
    sys.path.insert(0, str(Path(__file__).resolve().parent / 'wifi')); import wificheck
    try: tree = add(tree, b'y700-wifi', wificheck.chosen_value(a.wifi.read_bytes()))
    except wificheck.Refused as e: sys.exit(f'--wifi: the live device tree {a.wifi} is not what Y700Wifi was built for: {e}')
    print('y700-wifi: PCIe0 windows, pins, endpoint, stream and supplies checked against', a.wifi, file=sys.stderr)
if a.display_identity:
    def set_prop(blob, node_name, prop_name, value):
        hits = []
        def visit(o, depth):
            n, k = struct.unpack_from('<II', blob, o); o += 8; props = []
            for _ in range(n):
                key, l = struct.unpack_from('<32sI', blob, o); props.append((key.rstrip(b'\0'), blob[o+36:o+36+l])); o += 36 + (l + 3 & ~3)
            if depth == 1 and dict(props).get(b'name', b'').rstrip(b'\0') == node_name:
                hits.append(node_name)
                replaced = False
                for i, (pk, _) in enumerate(props):
                    if pk == prop_name:
                        props[i] = (prop_name, value); replaced = True; break
                if not replaced:
                    props.append((prop_name, value))
            out = [struct.pack('<II', len(props), k)] + [x for kk, v in props for x in (struct.pack('<32sI', kk, len(v)), v, bytes(-len(v) % 4))]
            for _ in range(k): s, o = visit(o, depth + 1); out.append(s)
            return b''.join(out), o
        r, e = visit(0, 0); assert e == len(blob)
        if len(hits) != 1: sys.exit(f'--display-identity: {len(hits)} nodes named {node_name.decode()} below the root, need exactly one')
        return r
    tree = set_prop(tree, b'product', b'artwork-display-gamut', b'sRGB\0')
    tree = set_prop(tree, b'product', b'ideal-screen-colorspace', b'sRGB\0')
    tree = set_prop(tree, b'product', b'oled-display', struct.pack('<I', 0))
    tree = set_prop(tree, b'chosen', b'kernel-ctrr-to-be-enabled', struct.pack('<I', 0))
if a.disk_apart:                                           # {lowest address, end, size, piece, CRC-32 of each piece}; the largest block behind the kernel's has the room
    PIECE = 4 << 20; n = image.stat().st_size; lo, hi = max(L['main'][1:], key=lambda m: m[1] - m[0]); crcs = []
    if n % 4096 or n > hi - lo: sys.exit(f'{image}: {n} bytes do not fit into {lo:#x}-{hi:#x} or are no whole pages')
    with image.open('rb') as f:
        while b := f.read(PIECE): crcs.append(zlib.crc32(b))
    tree = add(tree, b'y700-disk', struct.pack(f'<QQQI{len(crcs)}I', lo, hi, n, PIECE, *crcs))
# The boot line: the bundle's 1024-byte field, copied whole by the loader into boot_args.CommandLine (BOOT_LINE_LENGTH 1024 on arm64,
# loader/fastboot.c BUNDLE/BARGS); its last byte must stay 0 (the loader checks B.cmd[1023]). (896 before 2026-12-14: our own margin.)
# Past that, the kernel takes /chosen/piano-boot-args (k27 0066), which this tool does not write yet.
k = kernel_bytes; cmd = a.args.encode('ascii')
if len(cmd) >= 1024: sys.exit(f'refused: the boot line is {len(cmd)} bytes, at most 1023 fit')
seed, trust = (image_bytes, trust_bytes) if a.disk else (b'', b'')     # the bytes read (and, with Y700Ufs, checked) at the start
if a.seed and a.desktop: seed, trust = seed_bytes + bytes(-len(seed_bytes) % 4096), desk_trust     # K4: the bytes checked above
elif a.seed: seed, trust = a.seed.read_bytes() + bytes(-a.seed.stat().st_size % 4096), a.trust.read_bytes()    # the loader wants the seed in whole pages
a.output.write_bytes(struct.pack('<4I1024s', len(k), len(tree), len(seed), len(trust), cmd) + k + tree + seed + trust)
a.output.with_suffix('.adt').write_bytes(tree)
print(a.output, 'kernel', len(k), 'tree', len(tree), 'main', [(hex(x), hex(y)) for x, y in L['main']])
