#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""profile.py (task WM, on the Mac): the owner's Wi-Fi join profile for the desktop seed (docs/wifi-macos.md), made and checked without
echoing or printing the network's name, the passphrase or the key.

  python3.14 tools/wifi/profile.py make [--out FILE] [--open]   asks for the name and the passphrase (no echo); FILE defaults to
                                                                ~/.cache/y700-wm/wifi-profile (mode 600, its folder 700, never git)
  python3.14 tools/wifi/profile.py check [FILE]                 the rules of reference A's parser and the file's mode; lengths only
  ... make --from-fd N                                          tests only: the name and the passphrase as two lines on fd N

The file is reference A's profile text (WifiProfile.h piano_wifi_profile_parse, read by Y700Wifi's level 7 and by piano-wifi-supplicant):
  ssid=NAME
  security=wpa2-psk
  psk=64 hex digits: the PMK, PBKDF2-HMAC-SHA1(passphrase, NAME, 4096 rounds, 32 bytes) (IEEE 802.11-2020 J.4)
so the seed and the boot image carry the network's key but never the passphrase itself. --open writes security=open and no psk."""
import argparse, getpass, hashlib, os, stat, sys, warnings
from pathlib import Path

DEFAULT = Path.home() / '.cache/y700-wm/wifi-profile'
REPO = Path(__file__).resolve().parents[2]


def problem_name(ssid: bytes) -> str | None:
    if not 1 <= len(ssid) <= 32: return 'a network name that is not 1 to 32 bytes'
    if b'\n' in ssid or ssid.endswith(b'\r'): return 'a network name with a line break (the profile is one line per key)'
    return None


def problem_passphrase(p: bytes) -> str | None:
    if len(p) == 64: return None if all(c in b'0123456789abcdefABCDEF' for c in p) else 'a 64-character key that is not hex'
    if not 8 <= len(p) <= 63: return 'a passphrase that is not 8 to 63 characters'
    if any(c < 0x20 or c > 0x7e for c in p): return 'a passphrase with a character that is not printable ASCII'
    return None


def pmk(passphrase: bytes, ssid: bytes) -> str:
    return passphrase.decode().lower() if len(passphrase) == 64 else hashlib.pbkdf2_hmac('sha1', passphrase, ssid, 4096, 32).hex()


def text(ssid: bytes, key: str | None) -> bytes:
    return b'ssid=' + ssid + b'\n' + (b'security=wpa2-psk\npsk=' + key.encode() + b'\n' if key else b'security=open\n')


def address(v: bytes) -> bytes | None:
    """aa:bb:cc:dd:ee:ff, as piano_wifi_profile_mac reads it."""
    if len(v) != 17 or any(v[3 * i + 2:3 * i + 3] != b':' for i in range(5)): return None
    try: return bytes(int(v[3 * i:3 * i + 2], 16) for i in range(6)) if all(c in b'0123456789abcdefABCDEF' for c in v[0::3] + v[1::3]) else None
    except ValueError: return None


def parse(data: bytes) -> tuple[str | None, dict]:
    """reference A's piano_wifi_profile_parse, line for line (the C file is the rule; tests/wifinet.sh runs both on the same files)."""
    p = {'ssid': b'', 'security': None, 'psk': b''}
    if not data or data[-1:] != b'\n': return 'its last line has no newline (a file still being written?)', p
    bad = False
    for line in data[:-1].split(b'\n'):
        if line.endswith(b'\r'): line = line[:-1]
        if not line or line.startswith(b'#') or b'=' not in line: continue
        key, value = line.split(b'=', 1)
        if key == b'ssid':
            bad |= not 1 <= len(value) <= 32
            p['ssid'] = value
        elif key == b'security':
            if value in (b'open', b'wpa2-psk'): p['security'] = value.decode()
            else: bad = True
        elif key == b'psk':
            bad |= len(value) > 64
            p['psk'] = value
        elif key in (b'bssid', b'mac'):
            mac = address(value)
            if mac is None: bad = True
            else: p[key.decode()] = mac
        else: bad = True
    if bad: return 'a line the profile does not allow (its key or the form of its value)', p
    if p['security'] is None: return 'no security line (security=open or security=wpa2-psk)', p
    if problem_name(p['ssid']): return problem_name(p['ssid']), p
    if 'bssid' in p and (not any(p['bssid']) or p['bssid'][0] & 1): return 'an access point address that is zero or a group address', p
    if 'mac' in p and p['mac'][0] & 3 != 2: return 'a station address that is not locally administered', p
    if p['security'] == 'open': return ('a passphrase for an open network' if p['psk'] else None), p
    return problem_passphrase(p['psk']), p


def write(path: Path, data: bytes) -> None:
    if not path.parent.exists(): path.parent.mkdir(mode=0o700, parents=True)
    st = path.parent.stat()
    if st.st_uid != os.getuid() or stat.S_IMODE(st.st_mode) & 0o077: sys.exit(f'refused: {path.parent} must be yours with mode 700')
    tmp = path.with_name(f'.{path.name}.{os.getpid()}')
    fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW, 0o600)
    try:
        view = memoryview(data)
        while view: view = view[os.write(fd, view):]
        os.fsync(fd)
        os.close(fd); fd = -1
        os.replace(tmp, path)
    except BaseException:
        if fd >= 0: os.close(fd)
        tmp.unlink(missing_ok=True)
        raise


def check(path: Path) -> int:
    st = path.lstat()
    if not stat.S_ISREG(st.st_mode) or stat.S_IMODE(st.st_mode) != 0o600 or st.st_uid != os.getuid() or st.st_size > 4096:
        print(f'refused: {path} must be a regular file of yours with mode 600, at most 4 KiB'); return 1
    if stat.S_IMODE(path.parent.stat().st_mode) & 0o077:
        print(f'refused: its folder {path.parent} must not be readable by others (mode 700)'); return 1
    why, p = parse(path.read_bytes())
    if why: print(f'refused: {why}'); return 1
    form = 'open' if p['security'] == 'open' else 'WPA2-PSK, ' + ('the key (PMK) form' if len(p['psk']) == 64 else 'a passphrase (make writes the PMK instead)')
    print(f'ok: a network name of {len(p["ssid"])} byte(s), {form}')
    return 0


def main() -> int:
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument('what', choices=('make', 'check'))
    a.add_argument('file', nargs='?', type=Path)
    a.add_argument('--out', type=Path)
    a.add_argument('--open', action='store_true')
    a.add_argument('--from-fd', type=int)
    o = a.parse_args()
    path = (o.out or o.file or DEFAULT).expanduser()
    if o.what == 'check': return check(path)
    if path.resolve().is_relative_to(REPO): print(f'refused: {path} is inside the repository; the profile never goes into git'); return 1
    if o.from_fd is not None:
        with os.fdopen(o.from_fd, 'rb') as f: lines = f.read().split(b'\n')
        ssid, passphrase = lines[0], (lines[1] if len(lines) > 1 else b'')
    else:
        warnings.simplefilter('error', getpass.GetPassWarning)   # no terminal to turn the echo off: stop rather than show the input
        try:
            ssid = getpass.getpass('network name (not shown): ').encode()
            passphrase = b'' if o.open else getpass.getpass('passphrase (not shown): ').encode()
        except getpass.GetPassWarning:
            print('refused: no terminal that can hide the input'); return 1
    try:
        if (why := problem_name(ssid) or (None if o.open else problem_passphrase(passphrase))): print(f'refused: {why}'); return 1
        write(path, text(ssid, None if o.open else pmk(passphrase, ssid)))
    finally:
        passphrase = ssid = b''
    print(f'written: {path} (mode 600)')
    return check(path)


if __name__ == '__main__':
    sys.exit(main())
