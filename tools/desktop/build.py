#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""build.py: the desktop's SystemOS and Data volumes, on a Mac, without sudo (task K1).

  build.py systemos|data|all --apple DIR --work DIR --recipe RECIPE.toml

DIR holds Apple's decrypted members of 26C5035r: 141-22233-021.dmg (OS), 141-22145-021.dmg (Cryptex1,SystemOS), 141-22106-021.dmg
(Cryptex1,AppOS). Writes WORK/systemos.img (raw APFS, sparse 16 GiB, volume 8846FE78-...) and WORK/data.img plus WORK/scratch-data.img
(the Data volume 8748FE31-..., packed DBRDISK1 for the PackedRAMDisk slot). The recipe is reference A's format (build_volumes.py's doc);
keep one with a password out of git.

What it runs is reference A's macOS path (image/build_volumes.py main, darwin branch, and image/apfs_macos.py, copied here with
"Y700:" marks); the one step of ours is owners.py, which does offline what sudo did there: owners, modes, protection flags."""
import argparse, json, os, sys, tempfile, tomllib
from pathlib import Path
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import apfs_macos                       # noqa: E402
import build_volumes as bv              # noqa: E402
import owners                           # noqa: E402
from packed_ramdisk import pack         # noqa: E402

OS, CRYPTEX, APP = '141-22233-021.dmg', '141-22145-021.dmg', '141-22106-021.dmg'
TEMPLATE = apfs_macos.SYSTEM['template']


def private_image(path, size):
    """An empty sparse image only its owner can read (0600): the Data volume holds kcpassword and the account's password hash."""
    fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    try:
        os.ftruncate(fd, size)
    finally:
        os.close(fd)


def systemos(apple, work, recipe):
    disk = work / 'systemos.img'
    disk.unlink(missing_ok=True)
    private_image(disk, 16384 << 20)
    apfs_macos.format_volume(disk, 'SystemOS', bv.UUID['SystemOS'])
    apfs_macos.stage_cryptex(disk, apple / CRYPTEX, apple / APP, work / 'cryptex.log')
    with tempfile.TemporaryDirectory(dir=work) as tmp:
        archive = Path(tmp) / 'overlay.tar'
        bv.overlay(archive, 'SystemOS', recipe, recipe.get('settings', {}), {})
        apfs_macos.stage_system(disk, apple / OS, archive, work / 'SystemOS.log')
        S = apfs_macos.SYSTEM
        rules = {'sources': [['', str(apple / CRYPTEX), ''], [apfs_macos.LAYOUT['cryptex']['app'], str(apple / APP), ''],
                             *[[r, str(apple / OS), f'{TEMPLATE}/{r}'] for r in S['copy']],
                             *[[f'{S["data_root"]}/{r}', str(apple / OS), f'{TEMPLATE}/{r}'] for r in S['data_copy']],
                             ['sbin', str(apple / OS), 'sbin'], [S['stock_mount'], str(apple / OS), S['mount']]],
                 'tars': [str(archive)],
                 'explicit': {k: [0, 0, S['wrapper_mode']] for k in S['wrappers']}}
        owners.apply(disk, rules)
    if not owners.check(disk):
        sys.exit('systemos: files left without an owner')
    apfs_macos.check_volume(disk)
    print(disk)


def data(apple, work, recipe, mib=2048):
    disk = work / 'data.img'
    disk.unlink(missing_ok=True)
    settings = recipe.get('settings', {})
    private_image(disk, mib << 20)    # reference A: 2048; sparse, NativeRamBlock keeps only written pages (K1 uses 24576: macOS wants room)
    apfs_macos.format_volume(disk, 'Data', bv.UUID['Data'])
    originals = apfs_macos.original_settings(apple / OS)
    with tempfile.TemporaryDirectory(dir=work) as tmp:
        archive = Path(tmp) / 'overlay.tar'
        bv.overlay(archive, 'Data', recipe, settings, originals)
        apfs_macos.stage_data(disk, apple / OS, archive, settings, work / 'Data.log')
        rules = {'sources': [[r, str(apple / OS), f'{TEMPLATE}/{r}'] for r in apfs_macos.DATA_TEMPLATE_PATHS], 'tars': [str(archive)], 'trees': []}
        user = settings.get('user')
        if user:
            home = f'Users/{user}'
            for part in ('Non_localized', *bv.seed.user_templates(settings), 'English.lproj'):
                rules['sources'].insert(0, [home, str(apple / OS), f'{TEMPLATE}/Library/User Template/{part}'])
            rules['trees'].append([home, 501, 20])
            rules['explicit'] = {home: [501, 20, 0o750]}     # reference A: chown -R 501:20 and chmod 750 of the home
        owners.apply(disk, rules)
    if not owners.check(disk):
        sys.exit('data: files left without an owner')
    apfs_macos.check_volume(disk)
    packed = work / 'scratch-data.img'; packed.unlink(missing_ok=True)
    print(pack(disk, packed))
    os.chmod(packed, 0o600)     # the packed seed holds the same secrets as data.img
    print(disk, packed)


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('what', choices=('systemos', 'data', 'all'))
    p.add_argument('--apple', type=Path, required=True)
    p.add_argument('--work', type=Path, required=True)
    p.add_argument('--recipe', type=Path, required=True)
    p.add_argument('--data-mib', type=int, default=2048, help='size of the Data volume (sparse)')
    a = p.parse_args()
    # The volumes' own files get their modes from the sources (owners.py), but the directories the build makes itself (private, System, usr,
    # the NativeSoftMetal.bundle folders, ...) get the process umask: with 077 they were 0700 and WindowServer (uid 88) exited at once, again
    # and again (run mshot, 2026-12-13). So a fixed 022 here, whatever the caller's; the images themselves are made 0600 (private_image, below).
    os.umask(0o022)
    recipe = tomllib.loads(a.recipe.read_text()); recipe['base'] = a.recipe.parent
    a.work.mkdir(parents=True, exist_ok=True)
    if a.what in ('systemos', 'all'):
        systemos(a.apple, a.work.resolve(), recipe)
    if a.what in ('data', 'all'):
        data(a.apple, a.work.resolve(), recipe, a.data_mib)
