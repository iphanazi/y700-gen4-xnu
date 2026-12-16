#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Ported from yzddmr6/onepluspad-2pro-macos@403128f:tools/build-support/graphics.py (the bundle half) and userland/metal/prepare-bundle.py
# (the assembly half). Runs inside the kit-build container like turnip.py (same mounts).
# Y700 changes, marked "Y700:": no signing here (reference A signs with rcodesign 0.29.0, which is not on the build host; we sign ad hoc
# on the Mac with codesign, tools/gpu-userland/sign.sh, as tools/build-drivers.sh does for NativeSoftMetal); no firmware loader (G1 embeds
# the firmware in the kernel collection, docs/gpu-g1.md section 1.4); the probe is not built here.
"""Link the native Metal plug-in and assemble NativeAdrenoMetal.bundle in /build/graphics, without its seal (the two Mach-O files carry
only the linker's ad hoc signature; sign.sh replaces it)."""
import hashlib
import json
import os
from pathlib import Path
import plistlib
import shutil
import subprocess

BASE = Path('/build')
METAL = BASE / 'metal'
GFX = BASE / 'graphics'
SDK = Path(os.environ['MACOS_SDK'])
TOOLS = Path('/project/tools/build-support')


def run(*args):
    subprocess.run([str(a) for a in args], check=True)


def link(target, objects, flags):
    run(TOOLS / 'darwin-ld', '-arch', 'arm64e', '-platform_version', 'macos', '14.0', '26.1',
        '-syslibroot', SDK, *flags, '-o', target, *objects)


def main():
    GFX.mkdir(exist_ok=True)
    plugin = GFX / 'NativeAdrenoMetal'
    objects = [METAL / n for n in ('plugin.o', 'frontend.o', 'reporter.o')]
    objects += [METAL / 'builder/out/metal/bridge/libnative_metal_bridge.a']
    flags = ['-F' + str(METAL / 'builder/overlay/metal/frameworks'), '-bundle', '-dead_strip', '-S']
    frameworks = ['Foundation', 'Metal', 'IOSurface', 'IOKit', 'CoreFoundation', 'IOGPU']
    # Libraries follow the static archive, as in the native bundle recipe.
    link(plugin, [*objects, *(v for f in frameworks for v in ('-framework', f)),
                  '-lobjc', '-lc++', '-lSystem', '-liconv'], flags)

    # prepare-bundle.py's assembly, without its signing step (Y700).
    bundle = GFX / 'NativeAdrenoMetal.bundle'
    shutil.rmtree(bundle, ignore_errors=True)
    contents = bundle / 'Contents'
    (contents / 'MacOS').mkdir(parents=True)
    # Matches the bundle metadata of the pinned macOS-DroidVM build-metal-plugin.sh (reference A graphics.py:34-37).
    info = dict(CFBundleIdentifier='org.droidvm.NativeAdrenoMetal', CFBundleExecutable='NativeAdrenoMetal',
                CFBundlePackageType='BNDL', CFBundleVersion='1', CFBundleShortVersionString='1',
                NSPrincipalClass='NativeAdrenoMetalDevice', CFBundleSupportedPlatforms=['MacOSX'],
                LSMinimumSystemVersion='14.0')
    (contents / 'Info.plist').write_bytes(plistlib.dumps(info))
    build = hashlib.sha256()
    for src, name in [(plugin, 'NativeAdrenoMetal'), (BASE / 'turnip/libvulkan_freedreno.dylib', 'libvulkan_freedreno.dylib')]:
        dest = contents / 'MacOS' / name
        shutil.copy2(src, dest)
        dest.chmod(0o755)
        build.update(dest.read_bytes())
    # The shader-cache client compares this resource across builds (prepare-bundle.py:28-32): the linked files, before sign.sh,
    # as in reference A (it hashes before rcodesign).
    (contents / 'Resources').mkdir()
    (contents / 'Resources/gpu-build.json').write_text(json.dumps({'metal_source_sha256': build.hexdigest()}) + '\n')
    for path in sorted(bundle.rglob('*')):
        if path.is_file():
            print(f'{path.stat().st_size:>12} {path.relative_to(GFX)}')


if __name__ == '__main__':
    main()
