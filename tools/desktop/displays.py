#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""displays.py CAPTURE_DIR [--user y700]: task S1 (desk-7s3), the owner's display setting (rotation 270, 952x1520 HiDPI on the 1904x3040
panel) preset in the Data seed, from files captured on a running tablet after setting it by hand.

WindowServer (SkyLight/CoreDisplay) on 27.3 keeps the display arrangement and mode in two preference files:
- /Library/Preferences/com.apple.windowserver.displays.plist ("DisplayAnyUserSets": the login window and any account without its own set),
  root:wheel 0644;
- ~/Library/Preferences/ByHost/com.apple.windowserver.displays.<HOST-UUID>.plist (the account's own "DisplaySets"), the account's, 0600.
  HOST-UUID is IOPlatformUUID, which XNU derives from /chosen/unique-chip-id (reference A tools/installer/identity.py:9), so it is fixed for one
  tablet: a file captured on the tablet applies to that tablet only (the emulator has another UUID and another display).
A display's entry is keyed by the display UUID CoreDisplay makes from the panel identity NativeGopDisplay publishes (ManufacturerID "OPL",
ProductID, SerialNumber = width << 16 | height: reference A drivers/soc/display/NativeGopDisplay/NativeGopDisplay.cpp:4139-4151), so it is the
same on every boot of the same panel.

CAPTURE_DIR holds the captured files (any of): com.apple.windowserver.displays.plist and com.apple.windowserver.displays.<UUID>.plist (directly
or under ByHost/). Prints what they set (display UUIDs, rotation, mode) and the recipe's [[file]] entries to append to the desk-7s2 recipe."""
import argparse, plistlib, re, sys
from pathlib import Path

SYSTEM = 'com.apple.windowserver.displays.plist'
BYHOST = re.compile(r'com\.apple\.windowserver\.displays\.([0-9A-F]{8}(?:-[0-9A-F]{4}){3}-[0-9A-F]{12})\.plist')


def summary(data, depth=0, path=''):
    """The lines of interest: UUIDs, rotation and mode keys, wherever the format keeps them."""
    keys = ('UUID', 'Rotation', 'Wide', 'High', 'Scale', 'Depth', 'Hz', 'OriginX', 'OriginY', 'Mirror', 'IsLink')
    if isinstance(data, dict):
        for k, v in data.items():
            if k in keys and not isinstance(v, (dict, list)):
                yield f'{path}/{k} = {v}'
            yield from summary(v, depth + 1, f'{path}/{k}')
    elif isinstance(data, list):
        for i, v in enumerate(data):
            yield from summary(v, depth + 1, f'{path}[{i}]')


def entry(source, dest, mode, uid, gid):
    return f'[[file]]\nvolume = "Data"\nsource = "{source}"\npath = "{dest}"\nmode = {mode}\nuid = {uid}\ngid = {gid}\n'


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('capture', type=Path)
    p.add_argument('--user', default='y700')
    a = p.parse_args()
    found = sorted(f for f in a.capture.rglob('com.apple.windowserver.displays*.plist') if f.is_file())
    if not found:
        sys.exit(f'no com.apple.windowserver.displays*.plist under {a.capture}')
    out = ['# S1 desk-7s3: the owner\'s display setting, captured on the tablet (tools/desktop/displays.py)']
    for f in found:
        data = plistlib.loads(f.read_bytes())          # raises on a file that is not a property list
        print(f'== {f} ({f.stat().st_size} bytes)', file=sys.stderr)
        for line in summary(data):
            print('  ' + line, file=sys.stderr)
        if f.name == SYSTEM:
            out.append(entry(f.resolve(), 'Library/Preferences/' + SYSTEM, 420, 0, 0))
        elif m := BYHOST.fullmatch(f.name):
            out.append(entry(f.resolve(), f'Users/{a.user}/Library/Preferences/ByHost/{f.name}', 384, 501, 20))
        else:
            sys.exit(f'unexpected file name: {f.name}')
    print('\n'.join(out))


if __name__ == '__main__':
    main()
