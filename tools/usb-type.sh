#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# tools/usb-type.sh: Send keyboard text or special keys from Mac into macOS on Y700 over the
# Y700Usb CDC serial console (requires y700-usb-console=1 y700-usb-input=1).
#
# Ported in design from:
#   - UniXNU-native:tooling/native/piano-input.py (US QWERTY CLI, --secret, key specs, no-echo privacy)
#   - tools/usb-log.sh (ioreg Y700 USB CDC discovery & DTR/RTS open)
#
# Usage:
#   tools/usb-type.sh "hello world"             # type printable US ASCII text
#   tools/usb-type.sh --enter "hello world"     # type text then press Return
#   tools/usb-type.sh --secret [--enter]        # read password from TTY without echo (never in argv/logs)
#   tools/usb-type.sh --key return              # press Return (or tab, esc, up/down/left/right, backspace, f1..f12)
#   tools/usb-type.sh --key cmd+space           # modifier combo (cmd, ctrl, alt/option, shift, rcmd, ...)
#   tools/usb-type.sh --key tab --repeat 3      # repeat special key N times
#   tools/usb-type.sh --release                 # send explicit all-keys-up release report
#   tools/usb-type.sh --status                  # query tablet Y700UsbInput counters
#   tools/usb-type.sh --keys                    # list supported modifiers & special key names
#   tools/usb-type.sh --dry-run "hello"         # validate & print protocol commands without opening USB
set -euo pipefail
export PYTHONDONTWRITEBYTECODE=1

exec python3 -c '
import argparse
import contextlib
import fcntl
import os
import plistlib
import re
import select
import struct
import subprocess
import sys
import termios
import time
import tty

PRODUCT_NAMES = {"Y700 USB Console", "Y700 XNU Debug"}
DEFAULT_VID = 0x1209
DEFAULT_PID = 0x7004
MAX_TYPE_CHARS = 128
MAX_CMD_LINE_BYTES = 255
MAX_KEY_PARTS = 10
SHIFTED_CHARS = set("ABCDEFGHIJKLMNOPQRSTUVWXYZ!@#$%^&*()_+{}|:\"~<>?")
OK_RE = re.compile(r"^\[Y700UsbInput\] ok seq=(\d+) reports=(\d+)$")
STATUS_READY_RE = re.compile(r"^\[Y700UsbInput\] status ready=([01])\s+seq=(\d+)(?=\s|$)")
TIOCMBIS = getattr(termios, "TIOCMBIS", 0x8004746C)
TIOCM_DTR = getattr(termios, "TIOCM_DTR", 0x2)
TIOCM_RTS = getattr(termios, "TIOCM_RTS", 0x4)

MODIFIERS = {
    "ctrl", "control", "shift", "alt", "opt", "option", "cmd", "command", "gui", "meta",
    "rctrl", "rshift", "ralt", "ropt", "roption", "rcmd", "rcommand", "rgui",
}
SPECIAL_KEYS = {
    "return", "enter", "esc", "escape", "backspace", "delete", "bs", "tab", "space",
    "minus", "equal", "lbracket", "rbracket", "backslash", "semicolon", "quote",
    "grave", "comma", "period", "slash", "capslock", "insert", "home", "pageup",
    "forwarddelete", "del", "fwddelete", "end", "pagedown", "right", "left", "down", "up",
    *(f"f{n}" for n in range(1, 13)),
}


def walk_ioreg(node):
    yield node
    for child in node.get("IORegistryEntryChildren", []):
        yield from walk_ioreg(child)


def find_y700_device(vid=DEFAULT_VID, pid=DEFAULT_PID):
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
        for dev in walk_ioreg(root):
            if dev.get("IOObjectClass") != "IOUSBHostDevice":
                continue
            d_vid = dev.get("idVendor", 0)
            d_pid = dev.get("idProduct", 0)
            # Strictly require exact VID:PID match; NEVER fall back to /dev/cu.usbmodem* names.
            if not (d_vid == vid and d_pid == pid):
                continue
            for node in walk_ioreg(dev):
                callout = node.get("IOCalloutDevice")
                if callout and callout not in seen:
                    seen.add(callout)
                    found.append(callout)

    if len(found) > 1:
        joined = ", ".join(found)
        raise SystemExit(
            f"[usb-type] error: multiple matching Y700 USB CDC devices found ({joined}); pass --device explicitly"
        )
    return found[0] if found else None


def open_secret_tty():
    try:
        return os.open("/dev/tty", os.O_RDWR), True
    except OSError:
        if sys.stdin.isatty():
            return sys.stdin.fileno(), False
        raise SystemExit(
            "[usb-type] error: --secret requires an interactive TTY with echo disabled; nothing sent"
        )


@contextlib.contextmanager
def no_echo_tty():
    # Open controlling TTY (or stdin if TTY), disable ECHO ONCE, verify via tcgetattr readback,
    # yield tty_fd across readiness check + secret entry, and unconditionally restore in finally.
    tty_fd, close_fd = open_secret_tty()
    old = None
    changed = False
    try:
        try:
            old = termios.tcgetattr(tty_fd)
        except (OSError, termios.error):
            raise SystemExit(
                "[usb-type] error: cannot query TTY attributes to disable echo for --secret; nothing sent"
            )
        noecho = list(old)
        noecho[3] &= ~termios.ECHO
        try:
            termios.tcsetattr(tty_fd, termios.TCSADRAIN, noecho)
            changed = True
            cur = termios.tcgetattr(tty_fd)
        except (OSError, termios.error):
            raise SystemExit(
                "[usb-type] error: failed to disable TTY echo for --secret; nothing sent"
            )
        if cur[3] & termios.ECHO:
            raise SystemExit(
                "[usb-type] error: TTY refused to disable echo for --secret; nothing sent"
            )
        yield tty_fd
    finally:
        if changed and old is not None:
            try:
                termios.tcsetattr(tty_fd, termios.TCSADRAIN, old)
            except (OSError, termios.error):
                pass
        if close_fd:
            try:
                os.close(tty_fd)
            except OSError:
                pass


def read_secret_from_tty(tty_fd, prompt="Secret text to type on Y700: "):
    try:
        os.write(tty_fd, prompt.encode("ascii"))
        raw = bytearray()
        while True:
            ch = os.read(tty_fd, 1)
            if not ch:
                raise SystemExit("[usb-type] error: EOF while reading --secret; nothing sent")
            if ch in (b"\n", b"\r"):
                break
            raw.extend(ch)
        os.write(tty_fd, b"\n")
        try:
            return raw.decode("ascii")
        except UnicodeDecodeError:
            raise SystemExit(
                "[usb-type] error: non-ASCII byte in --secret input; nothing sent"
            )
    except KeyboardInterrupt:
        try:
            os.write(tty_fd, b"\n")
        except OSError:
            pass
        raise SystemExit("[usb-type] aborted")


def validate_ascii(text):
    bad = sum(1 for ch in text if not (0x20 <= ord(ch) <= 0x7E))
    if bad:
        raise SystemExit(f"[usb-type] error: {bad} character(s) outside printable US ASCII (0x20..0x7e); nothing sent")


def expected_reports_for_type(chunk):
    return sum(4 if ch in SHIFTED_CHARS else 2 for ch in chunk)


def validate_key_spec(spec):
    if not spec or any(not (0x21 <= ord(ch) <= 0x7E) for ch in spec):
        raise SystemExit("[usb-type] error: key spec must be non-empty printable ASCII without spaces")
    if len(f"key {spec}") > MAX_CMD_LINE_BYTES:
        raise SystemExit(f"[usb-type] error: key command exceeds {MAX_CMD_LINE_BYTES} bytes")
    if spec == "+":
        return 4  # shifted + -> 4 reports
    parts = spec.split("+")
    if len(parts) >= 3 and parts[-1] == "" and parts[-2] == "":
        # cmd++ -> ["cmd", "", ""] -> ["cmd", "+"]
        parts = parts[:-2] + ["+"]
    if len(parts) > MAX_KEY_PARTS:
        raise SystemExit(f"[usb-type] error: too many key combo parts (max {MAX_KEY_PARTS})")
    if any(p == "" for p in parts):
        raise SystemExit(f"[usb-type] error: malformed key spec {spec!r}")
    *mods, key = parts
    for m in mods:
        if m.lower() not in MODIFIERS:
            raise SystemExit(f"[usb-type] error: unknown modifier {m!r} (try --keys)")
    kl = key.lower()
    if kl in SPECIAL_KEYS:
        return 4 if mods else 2
    if not mods and kl in MODIFIERS:
        return 2
    if len(key) == 1 and 0x20 <= ord(key) <= 0x7E:
        has_mod = bool(mods) or (key in SHIFTED_CHARS)
        return 4 if has_mod else 2
    raise SystemExit(f"[usb-type] error: unknown key {key!r} (try --keys)")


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


def drain_input(fd, seconds=0.08):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        r, _, _ = select.select([fd], [], [], max(0.0, end - time.monotonic()))
        if not r:
            break
        try:
            if not os.read(fd, 65536):
                break
        except BlockingIOError:
            break


def send_and_wait(fd, cmd_line, timeout_s, expect_prefix, expected_reports=None, min_seq=0):
    wire = (cmd_line + "\r").encode("ascii")
    sent = 0
    while sent < len(wire):
        _, w, _ = select.select([], [fd], [], timeout_s)
        if not w:
            raise SystemExit("[usb-type] error: timed out writing to USB serial port")
        sent += os.write(fd, wire[sent:])

    buf = b""
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        rem = max(0.05, deadline - time.monotonic())
        r, _, _ = select.select([fd], [], [], rem)
        if not r:
            continue
        chunk = os.read(fd, 8192)
        if not chunk:
            raise SystemExit("[usb-type] error: USB serial disconnected before reply")
        buf += chunk
        while b"\n" in buf:
            raw_line, buf = buf.split(b"\n", 1)
            line = raw_line.replace(b"\r", b"").decode("ascii", "replace").strip()
            if line.startswith("[Y700UsbInput] err:"):
                raise SystemExit(f"[usb-type] tablet rejected command: {line}")
            if line.startswith(expect_prefix):
                if expected_reports is not None:
                    m = OK_RE.match(line)
                    if not m:
                        raise SystemExit(f"[usb-type] error: malformed reply: {line}")
                    seq = int(m.group(1))
                    reps = int(m.group(2))
                    if seq <= min_seq:
                        continue  # ignore any stale earlier-sequence ack
                    if reps != expected_reports:
                        raise SystemExit(
                            f"[usb-type] error: reply report count mismatch (got {reps}, expected {expected_reports}): {line}"
                        )
                    return line, seq
                return line, min_seq
    raise SystemExit("[usb-type] error: timed out waiting for tablet [Y700UsbInput] reply (is y700-usb-input=1 enabled?)")


def main():
    p = argparse.ArgumentParser(
        prog="tools/usb-type.sh",
        description="Type text or send special keys to macOS on Y700 via Y700Usb CDC serial.",
    )
    p.add_argument("text", nargs="?", help="Printable US ASCII text to type")
    p.add_argument("--enter", action="store_true", help="Press Return after typing text")
    p.add_argument("--secret", action="store_true", help="Read text from TTY without echo (password mode)")
    p.add_argument("--key", help="Send a special key or combo (e.g. return, tab, esc, up, cmd+space, cmd+shift+3)")
    p.add_argument("--repeat", type=int, default=1, help="Repeat --key N times (1..100, default 1)")
    p.add_argument("--release", action="store_true", help="Send an explicit all-keys-up release report")
    p.add_argument("--status", action="store_true", help="Print tablet Y700UsbInput status and exit")
    p.add_argument("--keys", action="store_true", help="List supported modifiers and special key names")
    p.add_argument("--device", help="Explicit serial device path (default: auto-detect Y700 1209:7004)")
    p.add_argument("--pid", type=lambda x: int(x, 0), default=None, help="USB PID (default: 0x7004)")
    p.add_argument("--timeout", type=float, default=6.0, help="Per-command reply timeout in seconds (default: 6.0)")
    p.add_argument("--dry-run", action="store_true", help="Validate and print protocol command(s) without opening USB")
    args = p.parse_args()

    if args.keys:
        print("Modifiers: " + ", ".join(sorted(MODIFIERS)))
        print("Special keys: " + ", ".join(sorted(SPECIAL_KEYS)))
        print("Single printable ASCII keys (e.g. a, 3, +, space) can also follow modifiers (e.g. cmd+c, cmd+shift+3, cmd++).")
        return 0

    if args.repeat < 1 or args.repeat > 100:
        raise SystemExit("[usb-type] error: --repeat must be between 1 and 100")

    actions = sum(bool(x) for x in (args.text is not None, args.secret, args.key is not None, args.release, args.status))
    if actions != 1:
        p.error("specify exactly one of: TEXT, --secret, --key SPEC, --release, --status, or --keys")

    pid = args.pid if args.pid is not None else DEFAULT_PID

    cmds = []
    secret_mode = bool(args.secret)

    def build_type_cmds(text):
        if not text:
            raise SystemExit("[usb-type] error: text must not be empty")
        validate_ascii(text)
        out = []
        for off in range(0, len(text), MAX_TYPE_CHARS):
            chunk = text[off:off + MAX_TYPE_CHARS]
            out.append((f"type {chunk}", "[Y700UsbInput] ok", expected_reports_for_type(chunk)))
        if args.enter:
            out.append(("key return", "[Y700UsbInput] ok", 2))
        return out

    if args.status:
        cmds.append(("input-status", "[Y700UsbInput] status", None))
    elif args.release:
        cmds.append(("release", "[Y700UsbInput] ok", 1))
    elif args.key is not None:
        exp_reps = validate_key_spec(args.key)
        for _ in range(args.repeat):
            cmds.append((f"key {args.key}", "[Y700UsbInput] ok", exp_reps))
    elif not secret_mode:
        cmds = build_type_cmds(args.text)
    elif args.dry_run:
        with no_echo_tty() as tty_fd:
            text = read_secret_from_tty(tty_fd, "Secret text to type on Y700: ")
        cmds = build_type_cmds(text)

    if args.dry_run:
        for line, _, _ in cmds:
            if secret_mode and line.startswith("type "):
                print(f"type <redacted {len(line) - 5} chars>")
            else:
                print(line)
        return 0

    def run_live(secret_tty_fd):
        nonlocal cmds
        dev = args.device or find_y700_device(DEFAULT_VID, pid)
        if not dev:
            raise SystemExit(f"[usb-type] error: no Y700 USB CDC console found matching 1209:{pid:04x}; use --device to override")

        fd = open_serial(dev)
        try:
            drain_input(fd)
            last_reply = ""
            last_seq = 0
            if not args.status:
                # Query input-status first to verify ready=1 and require a valid seq=<N> so no stale
                # earlier-sequence acknowledgement can match the first command in this session.
                st_line, _ = send_and_wait(fd, "input-status", args.timeout, "[Y700UsbInput] status")
                m = STATUS_READY_RE.match(st_line)
                if not m or m.group(1) != "1":
                    raise SystemExit(f"[usb-type] error: tablet USB input is not ready or missing seq ({st_line}); nothing sent")
                last_seq = int(m.group(2))
                if secret_mode:
                    text = read_secret_from_tty(secret_tty_fd, "Secret text to type on Y700: ")
                    cmds = build_type_cmds(text)

            for line, expect, exp_reps in cmds:
                last_reply, last_seq = send_and_wait(
                    fd, line, args.timeout, expect, expected_reports=exp_reps, min_seq=last_seq
                )
            if args.status:
                print(last_reply)
            else:
                print(f"[usb-type] {last_reply}")
        finally:
            try:
                os.close(fd)
            except OSError:
                pass

    if secret_mode:
        # Disable and verify ECHO ONCE before discovery/open/status, retain through secret read,
        # and restore original termios unconditionally on exit.
        with no_echo_tty() as tty_fd:
            run_live(tty_fd)
    else:
        run_live(None)
    return 0


if __name__ == "__main__":
    sys.exit(main())
' "$@"
