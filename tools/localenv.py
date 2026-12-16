# SPDX-License-Identifier: BSD-2-Clause-Patent
"""localenv.py: your own machines' names for the Python tools, from the same files and with the same rules as tools/local.sh."""
import os, re, sys
from pathlib import Path


def setting(name):
    """The value of NAME: the environment's, else the first one in the files; '' when there is none."""
    if name in os.environ: return os.environ[name]     # also when it is empty, as in bash
    one = os.environ.get('Y700_LOCAL_ENV')
    for f in [Path(one)] if one else [Path(__file__).resolve().parent / 'local.env', Path.home() / '.config/y700-macos/local.env']:
        try: text = f.read_text() if not f.is_dir() else ''
        except OSError: continue
        for line in text.split('\n'):
            m = re.fullmatch(r'(Y700_[A-Z0-9_]*)=(.*)', line.rstrip('\r'))
            if m and m[1] == name: return m[2]
    return ''


def need(name, what):
    v = setting(name)
    if not v: sys.exit(f'{name} is not set: {what}. Put it into tools/local.env (see tools/local.env.example) or into the environment.')
    return v
