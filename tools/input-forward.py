#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""tools/input-forward.py: forward a real mouse (and optionally keyboard) from the build host into macOS on the Y700 (task K5g).

Reads Linux evdev devices, grabs them (EVIOCGRAB) so the host desktop does not also move, and writes Y700Usb console
commands to the tablet's CDC-ACM console (/dev/ttyACM0, needs y700-usb-console=1 y700-usb-input=1 and a Y700Usb with
the K5g mouse):
  m <dx> <dy> <buttons> [<wheel> [<hwheel>]]   pointer (coalesced here to at most one line per --interval ms)
  key <mods+name>                              keyboard (with --keyboard): one press+release per key down / autorepeat
  release                                      all keys and buttons up (on toggle-off and exit)

Hotkeys (read from the keyboard device; it is watched without a grab when --keyboard is not given):
  Scroll Lock, or both Ctrl + both Shift   toggle forwarding (off = grabs released, the host gets the input back)
  Pause                                    quit
SIGUSR1 toggles too; Ctrl-C / SIGTERM quit. On quit, or when the tablet console disappears, all grabs are released.

Python standard library only. Run as root (the owner is not in the input group), e.g.:
  sudo python3 tools/input-forward.py
  sudo python3 tools/input-forward.py --keyboard
"""
import argparse
import errno
import fcntl
import os
import select
import signal
import stat
import struct
import sys
import termios
import time
import tty

MOUSE_DEFAULT = "/dev/input/by-id/usb-Logitech_USB_Receiver-if01-event-mouse"
KBD_DEFAULT = "/dev/input/by-id/usb-Logitech_USB_Receiver-event-kbd"
TTY_DEFAULT = "/dev/ttyACM0"
Y700_USB_IDS = {("1209", "7004")}          # Y700Usb's VID:PID (y700-usb-pid may change the PID: --any-tty)

EVENT = struct.Struct("llHHi")             # struct input_event on 64-bit Linux: timeval, type, code, value (24 bytes)
EVIOCGRAB = 0x40044590                     # _IOW('E', 0x90, int)
KEY_BYTES = 0x2ff // 8 + 1                 # KEY_MAX 0x2ff
EVIOCGKEY = 0x80000000 | (KEY_BYTES << 16) | (ord("E") << 8) | 0x18   # _IOC(_IOC_READ, 'E', 0x18, len): keys/buttons held now
TIOCMBIS = getattr(termios, "TIOCMBIS", 0x5416)
TIOCM_DTR = getattr(termios, "TIOCM_DTR", 0x002)
TIOCM_RTS = getattr(termios, "TIOCM_RTS", 0x004)

EV_SYN, EV_KEY, EV_REL = 0, 1, 2
SYN_REPORT, SYN_DROPPED = 0, 3
REL_X, REL_Y, REL_HWHEEL, REL_WHEEL = 0, 1, 6, 8
MOUSE_BUTTONS = {0x110: 0x01, 0x111: 0x02, 0x112: 0x04,   # BTN_LEFT, BTN_RIGHT, BTN_MIDDLE
                 0x113: 0x08, 0x116: 0x08,                 # BTN_SIDE, BTN_BACK  -> HID button 4 (back)
                 0x114: 0x10, 0x115: 0x10}                 # BTN_EXTRA, BTN_FORWARD -> HID button 5 (forward)

KEY_LEFTCTRL, KEY_RIGHTCTRL, KEY_LEFTSHIFT, KEY_RIGHTSHIFT = 29, 97, 42, 54
KEY_LEFTALT, KEY_RIGHTALT, KEY_LEFTMETA, KEY_RIGHTMETA = 56, 100, 125, 126
KEY_SCROLLLOCK, KEY_PAUSE = 70, 119
MODIFIER_NAMES = {KEY_LEFTCTRL: "ctrl", KEY_RIGHTCTRL: "rctrl", KEY_LEFTSHIFT: "shift", KEY_RIGHTSHIFT: "rshift",
                  KEY_LEFTALT: "alt", KEY_RIGHTALT: "ralt", KEY_LEFTMETA: "cmd", KEY_RIGHTMETA: "rcmd"}
MOD_ORDER = ["ctrl", "rctrl", "alt", "ralt", "shift", "rshift", "cmd", "rcmd"]
# Linux key code -> Y700Usb `key` name (drivers/Y700Usb/UsbInputParser.h lookupSpecialKey / single ASCII characters).
KEY_NAMES = {1: "esc", 12: "minus", 13: "equal", 14: "backspace", 15: "tab", 26: "lbracket", 27: "rbracket",
             28: "return", 39: "semicolon", 40: "quote", 41: "grave", 43: "backslash", 51: "comma", 52: "period",
             53: "slash", 57: "space", 58: "capslock", 87: "f11", 88: "f12", 96: "return", 102: "home", 103: "up",
             104: "pageup", 105: "left", 106: "right", 107: "end", 108: "down", 109: "pagedown", 110: "insert",
             111: "del"}
KEY_NAMES.update({2 + i: str((i + 1) % 10) for i in range(10)})                      # 1..9, 0
KEY_NAMES.update({16 + i: c for i, c in enumerate("qwertyuiop")})
KEY_NAMES.update({30 + i: c for i, c in enumerate("asdfghjkl")})
KEY_NAMES.update({44 + i: c for i, c in enumerate("zxcvbnm")})
KEY_NAMES.update({59 + i: f"f{i + 1}" for i in range(10)})                           # F1..F10

MAX_XY, MAX_WHEEL = 32767, 127
OUT_LIMIT = 16384                          # bytes waiting for the tty before motion is dropped (buttons never are)


def log(msg):
    # Never block the event loop (and so the hotkeys, tty-loss detection and grab release) on a full stderr pipe.
    try:
        os.write(2, f"[input-forward] {msg}\n".encode("utf-8", "replace"))
    except OSError:
        pass


def nonblocking_if_pipe(fd):
    try:
        if not os.isatty(fd):
            fcntl.fcntl(fd, fcntl.F_SETFL, fcntl.fcntl(fd, fcntl.F_GETFL) | os.O_NONBLOCK)
    except OSError:
        pass


def clamp(v, lim):
    return lim if v > lim else (-lim if v < -lim else v)


def usb_ids_of_tty(path):
    """VID:PID of the USB device behind a ttyACM, from sysfs; None when it cannot be told."""
    try:
        name = os.path.basename(os.path.realpath(path))
        dev = os.path.realpath(f"/sys/class/tty/{name}/device")
        for _ in range(6):
            dev = os.path.dirname(dev)
            vid_p, pid_p = os.path.join(dev, "idVendor"), os.path.join(dev, "idProduct")
            if os.path.exists(vid_p) and os.path.exists(pid_p):
                with open(vid_p) as v, open(pid_p) as p:
                    return v.read().strip().lower(), p.read().strip().lower()
    except OSError:
        pass
    return None


class Device:
    """One evdev input (or, for tests, a FIFO/file with the same 24-byte records)."""

    def __init__(self, path, role, want_grab):
        self.path, self.role = path, role
        self.fd = os.open(path, os.O_RDONLY | os.O_NONBLOCK)
        self.buf = b""
        self.grabbed = False
        self.want_grab = want_grab
        st = os.fstat(self.fd)
        self.is_evdev = stat.S_ISCHR(st.st_mode)

    def grab(self, on):
        if on == self.grabbed:
            return
        if not self.want_grab:
            self.grabbed = on
            return
        fcntl.ioctl(self.fd, EVIOCGRAB, 1 if on else 0)
        self.grabbed = on

    def held_codes(self):
        """Key/button codes held now (EVIOCGKEY), or None when it cannot be asked (a FIFO in the tests)."""
        if not self.is_evdev:
            return None
        try:
            bits = fcntl.ioctl(self.fd, EVIOCGKEY, bytes(KEY_BYTES))
        except OSError:
            return None
        return {i * 8 + b for i, byte in enumerate(bits) for b in range(8) if byte >> b & 1}

    def read_events(self):
        """Returns (events, eof). EOF: the device went away (ENODEV) or the test stream ended."""
        try:
            data = os.read(self.fd, EVENT.size * 64)
        except BlockingIOError:
            return [], False
        except OSError as e:
            if e.errno in (errno.ENODEV, errno.EIO, errno.ENXIO):
                return [], True
            raise
        if not data:
            return [], True
        self.buf += data
        n = len(self.buf) // EVENT.size
        evs = [EVENT.unpack_from(self.buf, i * EVENT.size)[2:] for i in range(n)]
        self.buf = self.buf[n * EVENT.size:]
        return evs, False

    def close(self):
        try:
            if self.grabbed and self.want_grab:
                fcntl.ioctl(self.fd, EVIOCGRAB, 0)
        except OSError:
            pass
        self.grabbed = False
        try:
            os.close(self.fd)
        except OSError:
            pass


class TabletConsole:
    """Non-blocking writer to the tablet's CDC-ACM console. Never reads unless asked (another reader may be logging)."""

    def __init__(self, path, any_tty, show):
        if not any_tty:
            ids = usb_ids_of_tty(path)
            if ids not in Y700_USB_IDS:
                raise SystemExit(f"[input-forward] {path} is USB {ids}, not the Y700 console (1209:7004); "
                                 "pass --any-tty to use it anyway")
        self.path = path
        self.fd = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        self.show = show
        self.out = bytearray()
        self.inbuf = b""
        self.gone = False
        try:
            # Raw: no echo of the tablet's log back to it as commands, no CR/LF translation (usb-type.sh does the same).
            tty.setraw(self.fd, termios.TCSANOW)
        except termios.error as e:
            log(f"warning: could not set raw mode on {path}: {e}")
        try:
            fcntl.ioctl(self.fd, TIOCMBIS, struct.pack("i", TIOCM_DTR | TIOCM_RTS))   # the tablet only reads with DTR set
        except OSError:
            pass                                                                      # a pty (tests) has no modem lines

    def queue(self, line, essential=False):
        data = (line + "\n").encode("ascii")
        if not essential and len(self.out) + len(data) > OUT_LIMIT:
            return False
        self.out += data
        return True

    def busy(self):
        return bool(self.out)

    def flush(self):
        while self.out and not self.gone:
            try:
                n = os.write(self.fd, self.out)
            except BlockingIOError:
                return
            except OSError as e:
                if e.errno in (errno.EIO, errno.ENODEV, errno.ENXIO, errno.EPIPE, errno.EBADF):
                    self.gone = True
                    return
                raise
            del self.out[:n]

    def drain_input(self):
        try:
            data = os.read(self.fd, 4096)
        except BlockingIOError:
            return
        except OSError as e:
            if e.errno in (errno.EIO, errno.ENODEV, errno.ENXIO):
                self.gone = True
                return
            raise
        if not data:
            return
        if self.show:
            try:
                os.write(1, data)
            except OSError:
                pass                                   # a full stdout pipe never stalls the loop

    def check_alive(self):
        if self.gone:
            return False
        if not os.path.exists(self.path):
            self.gone = True
            return False
        p = select.poll()
        p.register(self.fd, select.POLLERR | select.POLLHUP | select.POLLNVAL)
        for _, ev in p.poll(0):
            if ev & (select.POLLHUP | select.POLLNVAL | select.POLLERR):
                self.gone = True
        return not self.gone

    def close(self):
        try:
            os.close(self.fd)
        except OSError:
            pass


class Forwarder:
    def __init__(self, args):
        self.args = args
        self.interval = args.interval / 1000.0
        self.console = TabletConsole(args.tty, args.any_tty, args.show)
        self.mouse = Device(args.mouse, "mouse", not args.no_grab)
        self.kbd = None
        if args.keyboard or args.hotkey_device:
            path = args.kbd
            try:
                self.kbd = Device(path, "keyboard", (not args.no_grab) and args.keyboard)
            except OSError as e:
                if args.keyboard:
                    raise
                log(f"no keyboard device for the hotkeys ({path}: {e.strerror}); toggle with SIGUSR1 (kill -USR1 {os.getpid()})")
        self.forwarding = False
        self.buttons = 0          # current physical button state
        self.sent_buttons = 0     # state the tablet last got
        self.acc = [0, 0, 0, 0]   # dx, dy, wheel, hwheel waiting
        self.frame = [0, 0, 0, 0]
        self.last_flush = 0.0
        self.keys_down = set()
        self.mods_down = set()
        self.toggle_wanted = False
        self.quit_wanted = False
        self.lines = 0
        self.dropped = 0
        self.mouse_dropping = False   # after SYN_DROPPED: ignore events up to the next SYN_REPORT, then resync
        self.kbd_dropping = False

    # ---------------------------------------------------------------- state
    def set_forwarding(self, on):
        if on == self.forwarding:
            return
        if on:
            self.mouse.grab(True)
            if self.kbd and self.args.keyboard:
                self.kbd.grab(True)
            self.forwarding = True
            self.buttons = self.sent_buttons = 0
            self.acc = [0, 0, 0, 0]
            log("forwarding ON (host input grabbed); Scroll Lock or both Ctrl + both Shift: back to the host")
        else:
            self.forwarding = False
            self.release_tablet()
            self.mouse.grab(False)
            if self.kbd:
                self.kbd.grab(False)
            log("forwarding OFF (host has the mouse and keyboard back)")

    def release_tablet(self):
        self.acc = [0, 0, 0, 0]
        self.frame = [0, 0, 0, 0]
        self.console.queue("m 0 0 0", essential=True)
        self.console.queue("release", essential=True)
        self.sent_buttons = 0
        self.console.flush()

    # ---------------------------------------------------------------- mouse
    def emit_motion(self, force):
        """Write one or more `m` lines from the accumulated motion. Called on SYN or when the interval elapses."""
        dx, dy, w, hw = self.acc
        if not force and not (dx or dy or w or hw) and self.buttons == self.sent_buttons:
            return
        now = time.monotonic()
        if not force and now - self.last_flush < self.interval:
            return
        if self.console.busy() and self.buttons == self.sent_buttons:
            return                                     # the tablet is behind: keep merging motion here
        first = True
        while first or dx or dy or w or hw:
            first = False
            cx, cy, cw, ch = clamp(dx, MAX_XY), clamp(dy, MAX_XY), clamp(w, MAX_WHEEL), clamp(hw, MAX_WHEEL)
            dx, dy, w, hw = dx - cx, dy - cy, w - cw, hw - ch
            line = f"m {cx} {cy} {self.buttons}"
            if cw or ch:
                line += f" {cw}"
            if ch:
                line += f" {ch}"
            if self.console.queue(line, essential=(self.buttons != self.sent_buttons)):
                self.lines += 1
            else:
                self.dropped += 1
        self.acc = [0, 0, 0, 0]
        self.sent_buttons = self.buttons
        self.last_flush = now
        self.console.flush()

    def resync_mouse(self):
        held = self.mouse.held_codes()
        self.buttons = 0
        for code in held or ():
            self.buttons |= MOUSE_BUTTONS.get(code, 0)
        if held is None:
            log("events dropped and the buttons cannot be read back: all buttons up")
        self.frame = [0, 0, 0, 0]

    def on_mouse_event(self, etype, code, value):
        if self.mouse_dropping:
            if etype == EV_SYN and code == SYN_REPORT:
                self.mouse_dropping = False
                self.resync_mouse()
                if self.forwarding:
                    self.emit_motion(force=True)
            return
        if etype == EV_REL:
            idx = {REL_X: 0, REL_Y: 1, REL_WHEEL: 2, REL_HWHEEL: 3}.get(code)
            if idx is not None:
                self.frame[idx] += value
        elif etype == EV_KEY and code in MOUSE_BUTTONS:
            bit = MOUSE_BUTTONS[code]
            if value:
                self.buttons |= bit
            else:
                self.buttons &= ~bit
        elif etype == EV_SYN and code == SYN_REPORT:
            for i in range(4):
                self.acc[i] += self.frame[i]
            self.frame = [0, 0, 0, 0]
            if self.forwarding:
                self.emit_motion(force=(self.buttons != self.sent_buttons))
            else:
                self.acc = [0, 0, 0, 0]
        elif etype == EV_SYN and code == SYN_DROPPED:
            # The kernel's buffer overflowed: a button edge may be lost (Codex P1). Drop to the next SYN_REPORT, then ask the
            # device which buttons are held (EVIOCGKEY) and send that state; if it cannot be asked, all buttons go up.
            self.frame = [0, 0, 0, 0]
            self.mouse_dropping = True

    # ---------------------------------------------------------------- keyboard
    def on_key_event(self, etype, code, value):
        if self.kbd_dropping:
            if etype == EV_SYN and code == SYN_REPORT:
                self.kbd_dropping = False
                held = self.kbd.held_codes() if self.kbd else None
                self.keys_down = set(held or ())
                self.mods_down = {MODIFIER_NAMES[c] for c in self.keys_down if c in MODIFIER_NAMES}
            return
        if etype == EV_SYN and code == SYN_DROPPED:
            self.kbd_dropping = True
            return
        if etype != EV_KEY:
            return
        if value:
            self.keys_down.add(code)
        else:
            self.keys_down.discard(code)
        if code in MODIFIER_NAMES:
            (self.mods_down.add if value else self.mods_down.discard)(MODIFIER_NAMES[code])
        both = {KEY_LEFTCTRL, KEY_RIGHTCTRL, KEY_LEFTSHIFT, KEY_RIGHTSHIFT}
        if value == 1 and (code == KEY_SCROLLLOCK or (code in both and both <= self.keys_down)):
            self.toggle_wanted = True
            return
        if value == 1 and code == KEY_PAUSE:
            self.quit_wanted = True
            return
        if not (self.forwarding and self.args.keyboard) or value == 0 or code in MODIFIER_NAMES:
            return
        name = KEY_NAMES.get(code)
        if not name:
            return
        mods = [m for m in MOD_ORDER if m in self.mods_down]
        self.console.queue("key " + "+".join(mods + [name]), essential=True)
        self.console.flush()

    # ---------------------------------------------------------------- loop
    def run(self):
        self.set_forwarding(not self.args.start_off)
        last_alive = 0.0
        devices = [d for d in (self.mouse, self.kbd) if d]
        while not self.quit_wanted:
            if self.toggle_wanted:
                self.toggle_wanted = False
                self.set_forwarding(not self.forwarding)
            now = time.monotonic()
            if now - last_alive >= 0.25:
                last_alive = now
                if not self.console.check_alive():
                    log(f"{self.args.tty} went away; stopping")
                    return 3
            timeout = 0.25
            if self.forwarding and any(self.acc):
                timeout = max(0.0, self.interval - (now - self.last_flush))
            rlist = [d.fd for d in devices]
            if self.args.show:
                rlist.append(self.console.fd)
            wlist = [self.console.fd] if self.console.busy() else []
            try:
                r, w, _ = select.select(rlist, wlist, [], timeout)
            except InterruptedError:
                continue
            if self.console.fd in w:
                self.console.flush()
            if self.console.fd in r:
                self.console.drain_input()
            for d in list(devices):
                if d.fd not in r:
                    continue
                evs, eof = d.read_events()
                handler = self.on_mouse_event if d is self.mouse else self.on_key_event
                for ev in evs:
                    handler(*ev)
                if eof:
                    if d is self.mouse or self.args.keyboard:
                        log(f"{d.role} device {d.path} ended; stopping")
                        return 0 if not d.is_evdev else 4
                    log(f"hotkey keyboard {d.path} went away; SIGUSR1 still toggles")
                    devices.remove(d)
                    d.close()
                    self.kbd = None
            if self.forwarding and any(self.acc):
                self.emit_motion(force=False)
            if self.console.gone:
                log(f"{self.args.tty} went away; stopping")
                return 3
        log("quit requested")
        return 0

    def shutdown(self):
        for d in (self.mouse, self.kbd):     # grabs first, before anything that could wait
            if d:
                d.close()
        try:
            if not self.console.gone:
                self.release_tablet()
                deadline = time.monotonic() + 0.5
                while self.console.busy() and not self.console.gone and time.monotonic() < deadline:
                    select.select([], [self.console.fd], [], 0.05)
                    self.console.flush()
        except OSError:
            pass
        self.console.close()
        log(f"grabs released; {self.lines} mouse lines sent, {self.dropped} dropped")


def main():
    p = argparse.ArgumentParser(description="Forward a host mouse/keyboard to macOS on the Y700 over the Y700Usb console.")
    p.add_argument("--mouse", default=MOUSE_DEFAULT, help=f"mouse evdev (default {MOUSE_DEFAULT})")
    p.add_argument("--kbd", default=KBD_DEFAULT, help=f"keyboard evdev (default {KBD_DEFAULT})")
    p.add_argument("--keyboard", action="store_true", help="forward the keyboard too (grabbed while forwarding)")
    p.add_argument("--no-hotkey-device", dest="hotkey_device", action="store_false",
                   help="do not open the keyboard just to watch for the hotkeys")
    p.add_argument("--tty", default=TTY_DEFAULT, help=f"tablet console (default {TTY_DEFAULT})")
    p.add_argument("--any-tty", action="store_true", help="skip the 1209:7004 USB check of --tty")
    p.add_argument("--interval", type=float, default=4.0, help="minimum ms between mouse lines (default 4; 1..50)")
    p.add_argument("--start-off", action="store_true", help="start with forwarding off (toggle with the hotkey)")
    p.add_argument("--show", action="store_true", help="also read the console and print the tablet's output "
                   "(do not use while another program logs the console)")
    p.add_argument("--no-grab", action="store_true", help="never EVIOCGRAB (tests with a FIFO; the host also gets the input)")
    args = p.parse_args()
    if not 1.0 <= args.interval <= 50.0:
        p.error("--interval must be 1..50 ms")

    nonblocking_if_pipe(1)
    nonblocking_if_pipe(2)
    fw = Forwarder(args)

    def on_toggle(*_):
        fw.toggle_wanted = True

    def on_quit(*_):
        fw.quit_wanted = True

    signal.signal(signal.SIGUSR1, on_toggle)
    signal.signal(signal.SIGINT, on_quit)    # Ctrl-C: always handled, even when started with SIGINT ignored
    signal.signal(signal.SIGTERM, on_quit)
    signal.signal(signal.SIGHUP, on_quit)
    rc = 0
    try:
        rc = fw.run()
    except KeyboardInterrupt:
        log("interrupted")
    finally:
        fw.shutdown()
    return rc


if __name__ == "__main__":
    sys.exit(main())
