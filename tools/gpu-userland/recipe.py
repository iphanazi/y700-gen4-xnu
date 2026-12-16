#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""recipe.py BUNDLE --volume SystemOS|Data: print the [[file]] entries that put a signed NativeAdrenoMetal.bundle into a volume of
tools/desktop/build.py (the recipe format of reference A's image/build_volumes.py; append them to the private recipe copy).

  SystemOS: System/Library/Extensions/NativeAdrenoMetal.bundle (where reference A installs it, onepluspad-2pro-macos@403128f:
            tools/build-support/desktop.py:193-195; A also puts the GPU firmware into SystemOS, :189-190 and :105-115). Delivery (b).
  Data:     Library/GPUBundles/NativeAdrenoMetal.bundle (where NativeSoftMetal is today, tools/desktop/recipe.example.toml:13). Delivery (a).

Sources are absolute paths, so the entries work from any recipe folder. Modes are the files' own; owner root:wheel."""
import argparse
import json
from pathlib import Path

PLACES = {'SystemOS': 'System/Library/Extensions', 'Data': 'Library/GPUBundles'}


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('bundle', type=Path)
    p.add_argument('--volume', choices=sorted(PLACES), required=True)
    a = p.parse_args()
    bundle = a.bundle.resolve()
    if bundle.name != 'NativeAdrenoMetal.bundle' or not (bundle / 'Contents/_CodeSignature/CodeResources').is_file():
        raise SystemExit(f'{bundle}: not a signed NativeAdrenoMetal.bundle (run sign.sh first)')
    for src in sorted(x for x in bundle.rglob('*') if x.is_file() or x.is_symlink()):
        if src.is_symlink():
            raise SystemExit(f'unexpected symbolic link: {src}')
        target = f'{PLACES[a.volume]}/{bundle.name}/{src.relative_to(bundle).as_posix()}'
        print('\n[[file]]')
        for key, value in (('source', str(src)), ('path', target), ('volume', a.volume),
                           ('mode', src.stat().st_mode & 0o777), ('uid', 0), ('gid', 0)):
            print(f'{key} = {json.dumps(value)}')


if __name__ == '__main__':
    main()
