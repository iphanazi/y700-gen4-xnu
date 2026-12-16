#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""wallpaper.py OUT.plist [IMAGE]: the account's wallpaper store (task M1, desk-6), a plain colour instead of macOS's default.

Why: on the tablet (desk3/desk4, 1904x3040) WallpaperAgent hit its 30 MB memory limit with the default dynamic wallpaper and was
relaunched again and again, so the desktop flickered to white. A solid colour from Apple's own "Solid Colors" folder (a 390-byte PNG,
present in 26C5035r's OS image) is drawn from a tiny image.

What: since macOS 14 the choice lives in ~/Library/Application Support/com.apple.wallpaper/Store/Index.plist, a binary plist. This
writes the shape a fresh account has (Type "linked": desktop and screen saver share one content; SystemDefault the same), with the
image provider (com.apple.wallpaper.choice.image) and the image as the choice's one file. Put it into the Data seed at that path,
owner 501:20 (recipe [[file]] with volume "Data", uid 501, gid 20). The format is read from a macOS 27 Mac and from admins' scripts,
not from Apple documentation; if WallpaperAgent does not take it, it falls back to its default, as before."""
import datetime
import plistlib
import sys
from pathlib import Path
from urllib.parse import quote

DEFAULT = '/System/Library/Desktop Pictures/Solid Colors/Space Gray.png'


def store(image):
    now = datetime.datetime(2026, 12, 14, 0, 0, 0)          # fixed: the same input gives the same bytes
    linked = {'Content': {'Choices': [{'Configuration': b'', 'Files': [{'relative': 'file://' + quote(image)}],
                                       'Provider': 'com.apple.wallpaper.choice.image'}],
                          'EncodedOptionValues': plistlib.dumps({'values': {}}, fmt=plistlib.FMT_BINARY),
                          'Shuffle': '$null'},
              'LastSet': now, 'LastUse': now}
    side = {'Linked': linked, 'Type': 'linked'}
    return plistlib.dumps({'AllSpacesAndDisplays': side, 'Displays': {}, 'Spaces': {}, 'SystemDefault': side},
                          fmt=plistlib.FMT_BINARY)


if __name__ == '__main__':
    if len(sys.argv) not in (2, 3):
        sys.exit(__doc__)
    image = sys.argv[2] if len(sys.argv) == 3 else DEFAULT
    if not image.startswith('/System/Library/Desktop Pictures/'):
        sys.exit('IMAGE: one of macOS\'s own pictures, under /System/Library/Desktop Pictures/')
    Path(sys.argv[1]).write_bytes(store(image))
    print(sys.argv[1], image)
