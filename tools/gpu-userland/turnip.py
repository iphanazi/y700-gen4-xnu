#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Ported from yzddmr6/onepluspad-2pro-macos@403128f:tools/build-support/turnip.py. Runs inside the kit-build container
# (gunyahvm-macos-kit-build:1a685a24600754c0) with /build = the work folder, /project = reference A's checkout (read only, so that
# its darwin-ld and the Darling link service see the same paths as in reference A), /y700 = this repository (read only).
# Y700 changes, marked "Y700:": the panel comes from the environment (Y700_PANEL=WxH, this tablet's 1904x3040 from tools/mkadt.py:76)
# instead of boards/erhai/board.toml, and the result is not post-processed outside the build folder.
"""Build Mesa's arm64e Darwin Turnip driver against the native SM8750 IOKit ABI."""
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys

ROOT = Path('/build/turnip')
SDK = Path(os.environ['MACOS_SDK'])
LLVM = Path('/usr/lib/llvm-21/bin')
LINKER = '/project/tools/build-support/darwin-ld'
BUILD = ROOT / 'compile'
flags = ['-target', 'arm64e-apple-macos14.0', '-isysroot', str(SDK), '-fstack-protector-strong']
# The BO cache budgets count full-screen surfaces of this board's panel (reference A userland/turnip/patches/0039).
width, height = (int(v) for v in os.environ['Y700_PANEL'].split('x'))          # Y700: not boards/erhai/board.toml
flags.append(f'-DTU_DARWIN_SURFACE_BYTES={width * height * 4}ull')
cross = ROOT / 'darwin.cross'
cross_text = ("[binaries]\n" +
              ''.join(f"{key} = ['/usr/bin/ccache', '{LLVM / tool}']\n" for key, tool in
                      [('c', 'clang'), ('cpp', 'clang++'), ('objc', 'clang')]) +
              f"ar = '{LLVM / 'llvm-ar'}'\n" +
              "pkg-config = '/usr/bin/false'\n[host_machine]\nsystem='darwin'\ncpu_family='aarch64'\n"
              "cpu='arm64'\nendian='little'\n[properties]\nneeds_exe_wrapper=true\n[built-in options]\n" +
              ''.join(f'{key}_args = {flags!r}\n{key}_link_args = {flags + ["--ld-path=" + LINKER]!r}\n'
                      for key in ('c', 'cpp', 'objc')))
cross.write_text(cross_text)
options = ('gallium-drivers= vulkan-drivers=freedreno freedreno-kmds=darwin platforms=macos glx=disabled '
           'egl=disabled gbm=disabled opengl=false gles1=disabled gles2=disabled llvm=disabled shared-glapi=disabled '
           'xmlconfig=disabled shader-cache=disabled tools= build-tests=false video-codecs= vulkan-layers= '
           'libunwind=disabled lmsensors=disabled valgrind=disabled expat=disabled zstd=disabled '
           'buildtype=release b_ndebug=true tu-builtin-pack-header=').split()
build_id = (ROOT / 'build-id').read_text().strip()
setup_key = hashlib.sha256((cross_text + '\0' + ' '.join(options)).encode()).hexdigest()
setup_stamp = BUILD / '.setup.sha256'
if not (BUILD / 'build.ninja').exists() or not setup_stamp.is_file() or setup_stamp.read_text() != setup_key:
    shutil.rmtree(BUILD, ignore_errors=True)
    subprocess.run(['meson', 'setup', '--wrap-mode=nodownload', BUILD, ROOT / 'mesa', '--cross-file', cross,
                    *['-D' + o for o in options], '-Dtu-darwin-abi-dir=' + str(ROOT / 'abi'),
                    '-Dtu-builtin-source-id=' + '0' * 64, '-Dtu-build-id=' + build_id],
                   check=True)
    setup_stamp.write_text(setup_key)
else:
    subprocess.run(['meson', 'configure', BUILD, '-Dtu-build-id=' + build_id], check=True)
product = Path('src/freedreno/vulkan/libvulkan_freedreno.dylib')
subprocess.run(['ninja', '-C', BUILD, '-j' + os.environ.get('JOBS', '8'), product], check=True)
result = ROOT / product.name
shutil.copyfile(BUILD / product, result)
subprocess.run([sys.executable, ROOT / 'builder/scripts/macho-weak-self-binds-dyldinfo.py', result], check=True)
print(result)
