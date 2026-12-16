#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# tools/usb-log.sh: Mac-side live USB CDC-ACM kernel log viewer and recorder for Y700Usb.
#
# Ported in design from:
#   - UniXNU-native:tooling/native/usb-console.py (ioreg USB CDC discovery, raw termios, DTR/RTS)
#   - UNIXNU_elden_TAY@fdd0265:scripts/elden-usb-control.py (Y700 VID:PID 1209:7004 / serial matching)
#
# Usage:
#   tools/usb-log.sh                           # wait/reconnect, stream live to stdout + out/tablet/usb-<timestamp>.txt
#   tools/usb-log.sh --out out/tablet/foo.txt  # write log to a new file under out/ (refuses existing files & symlinks)
#   tools/usb-log.sh --device /dev/cu.usbmodem...  # skip auto-discovery and open a specific serial device
#   tools/usb-log.sh --timeout SECONDS         # stop after SECONDS (default: run until Ctrl-C)
#   tools/usb-log.sh --list                    # list detected Y700 / USB CDC serial devices and exit
#   tools/usb-log.sh --interactive             # also forward keyboard input (e.g. 'status', 'help', 'replay'); Ctrl-] quits
set -euo pipefail
REPO_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
export PYTHONDONTWRITEBYTECODE=1

# Run via -c (not a stdin heredoc) so sys.stdin stays attached to the controlling TTY for --interactive.
exec python3 -c '
import argparse
import datetime
import fcntl
import os
import plistlib
import re
import select
import signal
import struct
import subprocess
import sys
import termios
import time
import tty
from pathlib import Path

REPO = Path(sys.argv[1]).resolve()
ARGV = sys.argv[2:]

PRODUCT_NAMES = {"Y700 USB Console", "Y700 XNU Debug"}
DEFAULT_VID = 0x1209
DEFAULT_PID = 0x7004
TIOCMBIS = getattr(termios, "TIOCMBIS", 0x8004746C)
TIOCM_DTR = getattr(termios, "TIOCM_DTR", 0x2)
TIOCM_RTS = getattr(termios, "TIOCM_RTS", 0x4)

stopping = False


def on_signal(_signum, _frame):
    global stopping
    stopping = True


def walk_ioreg(node, parents=()):
    yield node, parents
    for child in node.get("IORegistryEntryChildren", []):
        yield from walk_ioreg(child, parents + (node,))


def find_y700_devices(vid=DEFAULT_VID, pid=DEFAULT_PID):
    """Return list of (callout_path, description) for attached Y700 USB CDC consoles."""
    found = []
    seen = set()
    try:
        out = subprocess.run(
            ["ioreg", "-a", "-l", "-r", "-c", "IOUSBHostDevice"],
            capture_output=True,
            check=True,
        ).stdout
        roots = plistlib.loads(out) if out.strip() else []
    except (OSError, subprocess.CalledProcessError, plistlib.InvalidFileException):
        roots = []

    for root in roots:
        for dev, _ in walk_ioreg(root):
            if dev.get("IOObjectClass") != "IOUSBHostDevice":
                continue
            prod = dev.get("kUSBProductString", dev.get("USB Product Name", ""))
            d_vid = dev.get("idVendor", 0)
            d_pid = dev.get("idProduct", 0)
            serial = dev.get("kUSBSerialNumberString", dev.get("USB Serial Number", ""))
            matched = (prod in PRODUCT_NAMES) or (d_vid == vid and d_pid == pid)
            if not matched:
                continue
            desc = f"{d_vid:04x}:{d_pid:04x} product={prod!r} serial={serial!r}"
            callouts = []
            for node, _ in walk_ioreg(dev):
                callout = node.get("IOCalloutDevice")
                if callout:
                    callouts.append(callout)
            if callouts:
                for c in sorted(callouts):
                    if c not in seen:
                        seen.add(c)
                        found.append((c, desc))
            else:
                found.append((None, f"{desc} (no /dev/cu.* bound yet)"))

    if not any(c for c, _ in found):
        for p in sorted(Path("/dev").glob("cu.usbmodem*")):
            suffix = p.name.removeprefix("cu.usbmodem")
            if re.match(r"^(Y700|ELDEN)", suffix, re.I):
                s = str(p)
                if s not in seen:
                    seen.add(s)
                    found.append((s, "matched by /dev/cu.usbmodem name"))
    return found


def configure_port(fd):
    # UniXNU-native@2438556:tooling/native/usb-console.py open_port, BSD-2-Clause-Patent, Copyright (c) 2026 Leo Zhang
    tty.setraw(fd)
    attrs = termios.tcgetattr(fd)
    attrs[2] |= termios.CLOCAL | termios.CREAD
    attrs[2] &= ~getattr(termios, "CRTSCTS", 0)
    attrs[4] = attrs[5] = termios.B115200
    termios.tcsetattr(fd, termios.TCSANOW, attrs)
    try:
        fcntl.ioctl(fd, TIOCMBIS, struct.pack("I", TIOCM_DTR | TIOCM_RTS))   # DTR: the tablet starts to send
    except OSError:
        pass   # a tty without modem lines (a pty in tests); macOS raises DTR on open anyway


def open_serial(path):
    port = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    ready = False
    try:
        configure_port(port)
        ready = True
    finally:
        if not ready:
            os.close(port)
    return port


def open_safe_output(raw_out):
    """Restrict output strictly under <repo>/out/, checking every lexical path component for symlinks BEFORE resolving."""
    repo_root = REPO.resolve()
    out_dir = repo_root / "out"
    if os.path.islink(out_dir):
        raise SystemExit(f"[usb-log] refused symlink at {out_dir}")

    if raw_out:
        p = Path(raw_out)
        raw_abs = os.path.normpath(str(p) if p.is_absolute() else os.path.join(os.getcwd(), str(p)))
    else:
        ts = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
        raw_abs = os.path.normpath(str(out_dir / "tablet" / f"usb-{ts}.txt"))

    out_str = str(out_dir)
    if os.path.commonpath([out_str, raw_abs]) != out_str or raw_abs == out_str:
        raise SystemExit(f"[usb-log] refused --out outside {out_dir}: {raw_abs}")

    rel = os.path.relpath(raw_abs, out_str)
    parts = Path(rel).parts
    if not parts or any(pt in ("", ".", "..") for pt in parts):
        raise SystemExit(f"[usb-log] refused invalid filename: {raw_abs}")

    # Walk every lexical component starting at <repo>/out BEFORE creating or opening anything.
    cur = out_dir
    for pt in parts[:-1]:
        if os.path.islink(cur):
            raise SystemExit(f"[usb-log] refused symlink component: {cur}")
        if not cur.exists():
            os.mkdir(str(cur), 0o755)
        elif not cur.is_dir():
            raise SystemExit(f"[usb-log] refused non-directory component: {cur}")
        cur = cur / pt
    if os.path.islink(cur):
        raise SystemExit(f"[usb-log] refused symlink component: {cur}")
    if not cur.exists():
        os.mkdir(str(cur), 0o755)
    elif not cur.is_dir():
        raise SystemExit(f"[usb-log] refused non-directory component: {cur}")

    target = cur / parts[-1]
    if os.path.islink(target):
        raise SystemExit(f"[usb-log] refused symlink target: {target}")
    if target.exists():
        raise SystemExit(f"[usb-log] refused existing file (will not overwrite): {target}")

    # Double-check resolved parent still lives inside resolved out_dir.
    if os.path.commonpath([str(out_dir.resolve()), str(cur.resolve())]) != str(out_dir.resolve()):
        raise SystemExit(f"[usb-log] refused escaped path: {target}")

    flags = os.O_WRONLY | os.O_CREAT | os.O_EXCL
    if hasattr(os, "O_NOFOLLOW"):
        flags |= os.O_NOFOLLOW
    try:
        fd = os.open(str(target), flags, 0o644)
    except FileExistsError:
        raise SystemExit(f"[usb-log] refused existing file (will not overwrite): {target}")
    except OSError as e:
        raise SystemExit(f"[usb-log] cannot create {target}: {e}")
    return target, os.fdopen(fd, "wb")


def main():
    parser = argparse.ArgumentParser(
        prog="tools/usb-log.sh",
        description="Live USB CDC-ACM kernel log viewer and recorder for Y700Usb.",
    )
    parser.add_argument("--device", help="Explicit serial device path (e.g. /dev/cu.usbmodemY700XNU1)")
    parser.add_argument("--out", help="Output log path under out/ (default: out/tablet/usb-YYYYMMDD-HHMMSS.txt)")
    parser.add_argument("--timeout", type=float, default=0.0, help="Stop after N seconds (0 = forever)")
    parser.add_argument("--pid", type=lambda x: int(x, 0), default=DEFAULT_PID, help="USB PID to match (default: 0x7004)")
    parser.add_argument("--list", action="store_true", help="List detected Y700 USB consoles and exit")
    parser.add_argument("--interactive", action="store_true", help="Forward keyboard input to console (Ctrl-] quits)")
    args = parser.parse_args(ARGV)

    if args.list:
        devs = find_y700_devices(DEFAULT_VID, args.pid)
        if not devs:
            print("[usb-log] no Y700 USB CDC console found (VID:PID 1209:%04x)" % args.pid)
            other = sorted(str(p) for p in Path("/dev").glob("cu.usbmodem*"))
            if other:
                print("[usb-log] other /dev/cu.usbmodem* ports:", ", ".join(other))
            return 1
        for path, desc in devs:
            label = path if path else "(unbound)"
            print(f"{label}\t{desc}")
        return 0

    signal.signal(signal.SIGINT, on_signal)
    signal.signal(signal.SIGTERM, on_signal)

    out_path, log_file = open_safe_output(args.out)

    deadline = (time.monotonic() + args.timeout) if args.timeout > 0 else None
    total_bytes = 0
    saved_tty = None
    interactive = args.interactive and sys.stdin.isatty()
    if args.interactive and not interactive:
        print("[usb-log] warning: --interactive requested but stdin is not a TTY", file=sys.stderr)

    print(f"[usb-log] saving to {out_path}", file=sys.stderr)
    if interactive:
        print("[usb-log] interactive mode enabled (Ctrl-C while waiting; Ctrl-] while connected)", file=sys.stderr)

    try:
        with log_file:
            waiting_msg = False
            while not stopping and (deadline is None or time.monotonic() < deadline):
                dev_path = args.device
                if not dev_path:
                    devs = [c for c, _ in find_y700_devices(DEFAULT_VID, args.pid) if c]
                    dev_path = devs[0] if devs else None
                if not dev_path or not os.path.exists(dev_path):
                    if not waiting_msg:
                        print(f"[usb-log] waiting for Y700 USB CDC console (1209:{args.pid:04x}) ...", file=sys.stderr)
                        waiting_msg = True
                    time.sleep(0.3)
                    continue

                waiting_msg = False
                try:
                    fd = open_serial(dev_path)
                except OSError as e:
                    print(f"[usb-log] open {dev_path} failed: {e}; retrying", file=sys.stderr)
                    time.sleep(0.5)
                    continue

                print(f"[usb-log] connected: {dev_path}", file=sys.stderr)
                if interactive:
                    saved_tty = termios.tcgetattr(sys.stdin.fileno())
                    tty.setraw(sys.stdin.fileno())
                try:
                    while not stopping and (deadline is None or time.monotonic() < deadline):
                        fds = [fd] + ([sys.stdin.fileno()] if interactive else [])
                        ready, _, _ = select.select(fds, [], [], 0.25)
                        if fd in ready:
                            data = os.read(fd, 65536)
                            if not data:
                                raise OSError("EOF (device disconnected)")
                            log_file.write(data)
                            log_file.flush()
                            total_bytes += len(data)
                            sys.stdout.buffer.write(data)
                            sys.stdout.buffer.flush()
                        if interactive and sys.stdin.fileno() in ready:
                            key = os.read(sys.stdin.fileno(), 1024)
                            if b"\x1d" in key:
                                return 0
                            os.write(fd, key.replace(b"\n", b"\r"))
                except OSError as e:
                    print(f"\n[usb-log] disconnected ({e}); waiting for reconnect", file=sys.stderr)
                finally:
                    if saved_tty is not None:
                        termios.tcsetattr(sys.stdin.fileno(), termios.TCSADRAIN, saved_tty)
                        saved_tty = None
                    try:
                        os.close(fd)
                    except OSError:
                        pass
    finally:
        if saved_tty is not None:
            termios.tcsetattr(sys.stdin.fileno(), termios.TCSADRAIN, saved_tty)
        print(f"\n[usb-log] stopped; wrote {total_bytes} bytes to {out_path}", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
' "$REPO_ROOT" "$@"
