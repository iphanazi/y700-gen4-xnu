#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""build.py: NativeAdrenoMetal.bundle (Turnip + the NativeMetal plug-in) on the build host, offline (task M1, docs/gpu-userland.md).

  build.py [--ref A] [--cache M0] [--inputs I] [--work W] [--jobs N] check|sources|turnip|metal|link|all

A port of reference A's graphics steps (onepluspad-2pro-macos@403128f:tools/build turnip_sources, graphics_compile, turnip, metal,
graphics; tools/build-support/turnip.py, graphics.py, darling.py), with three differences:
  - it never downloads: every input comes from a local copy (git fetches are file:// only, GIT_ALLOW_PROTOCOL=file), and `check`
    lists what is missing instead of fetching it;
  - the panel is this tablet's (1904x3040), not erhai's;
  - the bundle comes out without its seal (its two Mach-O files carry only the linker's ad hoc signature, no CodeResources);
    tools/gpu-userland/sign.sh signs it ad hoc on the Mac (reference A uses rcodesign, not on the host).
Reference A's own files are used read-only: its pins, its Turnip patch series, its darwin-ld and darling.py (the Darling ld-classic link
service) and its tools/build (only to recompute its graphics input keys). Nothing is written outside WORK.

Defaults: A = ~/y700-macos/onepluspad-2pro-macos, M0 = ~/y700-macos/out/m0-erhai-full (the coordinator's 2026-12-11 run of reference A's
`tools/build graphics`, which left the patched Mesa, the builder, the GPU driver source and a built Rust bridge), I = ~/y700-macos/inputs,
W = ~/y700-macos/agents/m1/gpu."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import sys
import tomllib

HOME = Path.home()
REPO = Path(__file__).resolve().parents[2]
PANEL = '1904x3040'          # tools/mkadt.py:76 (fb = 0xfc800000, 0x2b00000, 1904, 3040); docs/display.md:23
OFFLINE = dict(os.environ, GIT_ALLOW_PROTOCOL='file', GIT_TERMINAL_PROMPT='0')


def run(*args, **kwargs):
    print('+', ' '.join(str(a) for a in args), flush=True)
    subprocess.run([str(a) for a in args], check=True, env=kwargs.pop('env', OFFLINE), **kwargs)


def digest(path):
    with open(path, 'rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


class Build:
    def __init__(self, a):
        self.ref, self.cache, self.inputs, self.work, self.jobs = a.ref, a.cache, a.inputs, a.work, str(a.jobs)
        pins = self.ref / 'pins'
        self.pin = tomllib.loads((pins / 'kernel-build.lock.toml').read_text())
        native = tomllib.loads((pins / 'image-tools.lock.toml').read_text())['native-desktop-recipe']
        gpu = tomllib.loads((pins / 'gpu.lock.toml').read_text())['source']
        env = json.loads((self.cache / 'turnip/builder/configs/env.lock.json').read_text()) \
            if (self.cache / 'turnip/builder/configs/env.lock.json').is_file() else {'git': {}, 'host': {}}
        m2v = env['git'].get('metal2vulkan', {})
        self.rust = env['host'].get('rust', {}).get('toolchain', '?')
        # name: (url, commit, local copy, destination in WORK, needed for)
        self.git = {
            'mesa': (self.pin['mesa']['url'], self.pin['mesa']['commit'], self.cache / 'turnip/mesa', 'turnip/mesa', 'Turnip'),
            'builder': (self.pin['builder']['url'], self.pin['builder']['commit'], self.cache / 'turnip/builder', 'turnip/builder',
                        'Darling link service, post-link fix-up'),
            'native': (native['git'], native['commit'], self.cache / 'turnip/native', 'turnip/native', 'ABI compat header'),
            'gpu': (gpu['url'], gpu['commit'], self.cache / 'gpu-source', None, 'NativeAdrenoABI.h v2 for Turnip'),
            'metal2vulkan': (m2v.get('url', '?'), m2v.get('commit', '?'), self.cache / 'metal/builder' / m2v.get('path', '?'), None,
                             'only to rebuild the Rust bridge'),
        }

    # ---- check -------------------------------------------------------------------------------------------------------------------
    def has_commit(self, repo, commit):
        return (repo / '.git').exists() and subprocess.run(['git', '-C', repo, 'cat-file', '-e', commit + '^{commit}'],
                                                           capture_output=True).returncode == 0

    def image(self, tag):
        return subprocess.run(['docker', 'image', 'inspect', tag], capture_output=True).returncode == 0

    def metal_key(self):
        """Reference A's own key for the Metal products (tools/build graphics_versions), read-only."""
        saved = sys.dont_write_bytecode
        sys.dont_write_bytecode = True
        try:
            return runpy.run_path(str(self.ref / 'tools/build'))['graphics_versions']()['metal']
        finally:
            sys.dont_write_bytecode = saved

    def metal_items(self):
        m = self.cache / 'metal'
        return [m / 'plugin.o', m / 'frontend.o', m / 'reporter.o', m / 'builder/out/metal/bridge/libnative_metal_bridge.a',
                m / 'builder/overlay/metal/frameworks']

    def check(self, quiet=False):
        rows, missing = [], []
        for name, (url, commit, local, _, why) in self.git.items():
            ok = self.has_commit(local, commit)
            rows.append((name, commit[:12], ok, local, why))
            if not ok and name != 'metal2vulkan':
                missing.append(f'git {name} {url} @ {commit} ({why})')
        sdk = self.inputs / self.pin['mac_sdk']['directory'] / 'SDKSettings.json'
        ok = sdk.is_file() and digest(sdk) == self.pin['mac_sdk']['settings_sha256']
        rows.append(('MacOSX26.1.sdk', self.pin['mac_sdk']['settings_sha256'][:12], ok, sdk.parent, 'compile and link'))
        ok or missing.append(f'{self.pin["mac_sdk"]["directory"]} from Xcode 26.1 ({self.pin["mac_sdk"]["url"]})')
        clt = self.inputs / self.pin['cltools']['filename']
        ok = clt.is_file() and digest(clt) == self.pin['cltools']['sha256']
        rows.append(('CLTools pkg', self.pin['cltools']['sha256'][:12], ok, clt, 'ld-classic for the link service'))
        ok or missing.append(f'{self.pin["cltools"]["filename"]} {self.pin["cltools"]["url"]}')
        for key, why in (('container', 'compilers, meson, ninja, mako, bison, flex'), ('darling', 'runs ld-classic')):
            tag = self.pin[key]['image']
            ok = self.image(tag)
            rows.append((key + ' image', tag.split(':')[1][:12], ok, tag, why))
            ok or missing.append(f'docker image {tag} (reference A builds it: tools/build-support/Dockerfile, darling.py)')
        items = self.metal_items()
        stamp = self.cache / 'metal.inputs.sha256'
        key = self.metal_key()
        ok = all(p.exists() for p in items) and stamp.is_file() and stamp.read_text().strip() == key
        rows.append(('Rust bridge + objects', key[:12], ok, items[3], "built by M0 from reference A's inputs"))
        rust = self.cache / f'metal/rustup/toolchains/{self.rust}-x86_64-unknown-linux-gnu'
        rows.append(('Rust ' + self.rust, '', rust.is_dir(), rust, 'only to rebuild the bridge'))
        if not ok:
            missing.append('the Rust bridge is stale or absent: rebuild needs Rust ' + self.rust + ' + rust-src and the crates of '
                           'builder configs/metal-bridge.Cargo.lock (present only if ' + str(rust) + ' exists)')
        if not quiet:
            for name, pin, ok, where, why in rows:
                print(f'{"ok " if ok else "NO "} {name:24} {pin:12} {why:42} {where}')
            print('missing (download list):' if missing else 'nothing to download')
            for m in missing:
                print('  ' + m)
        return not missing

    # ---- sources -----------------------------------------------------------------------------------------------------------------
    def fetch(self, name):
        url, commit, local, dest, _ = self.git[name]
        dest = self.work / dest
        if (dest / '.git').exists() and self.has_commit(dest, commit):
            run('git', '-C', dest, 'reset', '-q', '--hard', commit)
            run('git', '-C', dest, 'clean', '-q', '-fdx')
            return dest
        partial = dest.with_name(dest.name + '.partial')
        shutil.rmtree(partial, ignore_errors=True)
        run('git', 'init', '-q', partial)
        run('git', '-C', partial, 'remote', 'add', 'origin', url)
        run('git', '-C', partial, 'fetch', '-q', '--depth=1', f'file://{local}', commit)
        run('git', '-C', partial, 'checkout', '-q', '--detach', commit)
        shutil.rmtree(dest, ignore_errors=True)
        partial.rename(dest)
        return dest

    def sources(self):
        if not self.check(quiet=True):
            sys.exit('inputs missing: run check')
        (self.work / 'turnip').mkdir(parents=True, exist_ok=True)
        mesa = self.fetch('mesa')
        self.fetch('builder')
        native = self.fetch('native')
        # Reference A tools/build:1469-1472: one series against the pinned Mesa, in file-name order.
        patches = sorted((self.ref / 'userland/turnip/patches').glob('*.patch'))
        for patch in patches:
            run('patch', '--batch', '--forward', '-s', '-p1', '-d', mesa, '-i', patch)
        # :1473-1477: the build id keys Turnip's pipeline cache.
        build_id = hashlib.sha256(self.pin['mesa']['commit'].encode())
        for patch in patches:
            build_id.update(patch.read_bytes())
        (self.work / 'turnip/build-id').write_text(build_id.hexdigest()[:40] + '\n')
        # :1478-1490: the ABI header of the kernel driver (gpu.lock.toml) plus the compat header when it lacks the newer params.
        abi = self.work / 'turnip/abi'
        shutil.rmtree(abi, ignore_errors=True)
        abi.mkdir()
        _, commit, gpu, _, _ = self.git['gpu']
        versioned = abi / 'NativeAdrenoABI.v2.h'
        versioned.write_bytes(subprocess.check_output(
            ['git', '-C', gpu, 'show', commit + ':package/PianoA830/adreno830/NativeAdrenoABI.h']))
        shutil.copyfile(native / 'tooling/metal/turnip-a830/NativeAdrenoABICompat.h', abi / 'NativeAdrenoABICompat.h')
        includes = '#include "NativeAdrenoABI.v2.h"\n'
        if 'NativeAdrenoParamsOwnedCoherent' not in versioned.read_text():
            includes += '#include "NativeAdrenoABICompat.h"\n'
        (abi / 'NativeAdrenoABI.h').write_text(includes)
        # The SDK where the compilers and the Darling linker both see it (under /build), hard-linked when on the same disk.
        sdk = self.work / 'driver-inputs' / self.pin['mac_sdk']['directory']
        settings = sdk / 'SDKSettings.json'
        stamp = sdk.parent / '.sdk-complete'
        if not (settings.is_file() and stamp.is_file() and digest(settings) == self.pin['mac_sdk']['settings_sha256']):
            shutil.rmtree(sdk, ignore_errors=True)
            stamp.unlink(missing_ok=True)
            sdk.parent.mkdir(parents=True, exist_ok=True)
            self.copy(self.inputs / self.pin['mac_sdk']['directory'], sdk)
            stamp.write_text(self.pin['mac_sdk']['settings_sha256'] + '\n')
        print(f'{len(patches)} patches applied, build id {build_id.hexdigest()[:40]}')

    def copy(self, src, dst):
        same = os.stat(src).st_dev == os.stat(self.work).st_dev
        if Path(src).is_dir():
            shutil.copytree(src, dst, symlinks=True, copy_function=os.link if same else shutil.copy2)
        else:
            (os.link if same else shutil.copy2)(src, dst)

    # ---- compile in the container with the Darling link service ------------------------------------------------------------------
    def stage_file(self, pin, inputs, destination):
        """For darling.py: like reference A's stage_file, but never downloads."""
        if destination.is_file() and digest(destination) == pin['sha256']:
            return
        source = self.inputs / pin['filename']
        if not source.is_file():
            sys.exit(f'{pin["filename"]} is missing from {self.inputs} (no downloads: put it there first)')
        destination.unlink(missing_ok=True)
        self.copy(source, destination)
        if digest(destination) != pin['sha256']:
            sys.exit(f'wrong digest: {destination}')

    def compile(self, script):
        # Reference A tools/build:1494-1524 graphics_compile, Linux branch, plus /y700 and Y700_PANEL.
        darling = runpy.run_path(str(self.ref / 'tools/build-support/darling.py'))
        (self.work / 'graphics-tmp').mkdir(exist_ok=True)
        sdk = Path('/build/driver-inputs') / self.pin['mac_sdk']['directory']
        docker = ['docker', 'run', '--rm', '--network', 'none', '--platform', 'linux/amd64',
                  '--memory', '14g', '--memory-swap', '20g', '--cpus', self.jobs, '--user', f'{os.getuid()}:{os.getgid()}',
                  '-v', f'{self.work}:/build', '-v', f'{self.ref}:/project:ro', '-v', f'{REPO}:/y700:ro',
                  '-w', '/build/turnip', '-e', 'HOME=/build', '-e', 'TMPDIR=/build/graphics-tmp', '-e', f'MACOS_SDK={sdk}',
                  '-e', 'PYTHONDONTWRITEBYTECODE=1', '-e', 'PYTHONHASHSEED=1', '-e', 'ZERO_AR_DATE=1', '-e', f'JOBS={self.jobs}',
                  '-e', f'Y700_PANEL={PANEL}']
        with darling['linker'](self.work, self.inputs, self.stage_file) as service:
            run(*docker, '-v', f'{service}:/link-service', self.pin['container']['image'], 'python3', f'/y700/tools/gpu-userland/{script}',
                env=os.environ)

    def turnip(self):
        self.sources()          # always: a clean tree at the pins with the current patch series (3 s); meson reuses its folder
        (self.work / 'turnip/libvulkan_freedreno.dylib').unlink(missing_ok=True)
        self.compile('turnip.py')

    def metal(self):
        """The plug-in objects and the Rust bridge: taken from M0's run when its stamp equals reference A's current key (the sources
        are reference A's, unchanged by us). Rebuilding them is reference A's `metal` step (tools/build:1415-1456) and is not
        ported yet: nothing in them is board specific."""
        stamp = self.cache / 'metal.inputs.sha256'
        if not stamp.is_file() or stamp.read_text().strip() != self.metal_key():
            sys.exit('M0\'s Metal products do not match reference A\'s inputs: rebuild with reference A\'s metal step')
        m = self.work / 'metal'
        shutil.rmtree(m, ignore_errors=True)
        for src in self.metal_items():
            dst = m / src.relative_to(self.cache / 'metal')
            dst.parent.mkdir(parents=True, exist_ok=True)
            self.copy(src, dst)
        (m / 'inputs.sha256').write_text(stamp.read_text())

    def link(self):
        turnip, build_id = self.work / 'turnip/libvulkan_freedreno.dylib', self.work / 'turnip/build-id'
        if not turnip.is_file() or not build_id.is_file() or turnip.stat().st_mtime < build_id.stat().st_mtime:
            sys.exit('Turnip is missing or older than its sources: run turnip first')
        stamp = self.work / 'metal/inputs.sha256'
        if not stamp.is_file() or stamp.read_text().strip() != self.metal_key():
            self.metal()
        self.compile('link.py')
        out = self.work / 'graphics'
        run('tar', '-C', out, '-cf', out / 'NativeAdrenoMetal-unsealed.tar', 'NativeAdrenoMetal.bundle')
        print(out / 'NativeAdrenoMetal-unsealed.tar')


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--ref', type=Path, default=HOME / 'y700-macos/onepluspad-2pro-macos')
    p.add_argument('--cache', type=Path, default=HOME / 'y700-macos/out/m0-erhai-full')
    p.add_argument('--inputs', type=Path, default=HOME / 'y700-macos/inputs')
    p.add_argument('--work', type=Path, default=HOME / 'y700-macos/agents/m1/gpu')
    p.add_argument('--jobs', type=int, default=8)
    p.add_argument('step', choices=['check', 'sources', 'turnip', 'metal', 'link', 'all'])
    a = p.parse_args()
    a.work.mkdir(parents=True, exist_ok=True)
    a.ref, a.cache, a.inputs, a.work = (x.resolve() for x in (a.ref, a.cache, a.inputs, a.work))
    for other in (a.ref, a.cache, a.inputs):
        if a.work == other or a.work.is_relative_to(other) or other.is_relative_to(a.work):
            sys.exit(f'--work {a.work} must be apart from {other}: build.py resets and deletes inside --work')
    b = Build(a)
    if a.step == 'check':
        sys.exit(0 if b.check() else 1)
    for step in (['sources', 'turnip', 'metal', 'link'] if a.step == 'all' else [a.step]):
        getattr(b, step)()


if __name__ == '__main__':
    main()
