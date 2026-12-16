#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""tests/input-forward-test.py: tools/input-forward.py against fake evdev streams (FIFOs) and a pty (task K5g).

No real input device, no /dev/ttyACM*, no root. Checks: coalescing, button order, wheels, keyboard keys, hotkey toggle,
exit and release on SIGINT, exit when the console (pty) disappears, refusal of a non-Y700 tty.
Run: PYTHONDONTWRITEBYTECODE=1 python3 tests/input-forward-test.py
"""
import os
import pty
import select
import signal
import struct
import subprocess
import sys
import tempfile
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
FWD = os.path.join(HERE, "..", "tools", "input-forward.py")
EVENT = struct.Struct("llHHi")
EV_SYN, EV_KEY, EV_REL = 0, 1, 2
BTN_LEFT, BTN_RIGHT, BTN_SIDE = 0x110, 0x111, 0x113
KEY_A, KEY_LEFTSHIFT, KEY_SCROLLLOCK, KEY_PAUSE, KEY_LEFTMETA, KEY_C = 30, 42, 70, 119, 125, 46
KEY_LEFTCTRL, KEY_RIGHTCTRL, KEY_RIGHTSHIFT = 29, 97, 54


def ev(t, c, v):
    return EVENT.pack(0, 0, t, c, v)


def syn():
    return ev(EV_SYN, 0, 0)


class Reader(threading.Thread):
    def __init__(self, fd):
        super().__init__(daemon=True)
        self.fd, self.data, self.lock = fd, b"", threading.Lock()

    stop = False

    def run(self):
        # select with a timeout: a read blocked on the master would keep it open after close() (no hangup for the slave).
        while not self.stop:
            try:
                r, _, _ = select.select([self.fd], [], [], 0.05)
            except (OSError, ValueError):
                return
            if not r:
                continue
            try:
                d = os.read(self.fd, 4096)
            except OSError:
                return
            if not d:
                return
            with self.lock:
                self.data += d

    def lines(self):
        with self.lock:
            return [l for l in self.data.decode().split("\n") if l]


class Rig:
    def __init__(self, extra=(), keyboard=True):
        self.tmp = tempfile.mkdtemp(prefix="k5g-fwd-")
        self.mouse_path = os.path.join(self.tmp, "mouse")
        self.kbd_path = os.path.join(self.tmp, "kbd")
        os.mkfifo(self.mouse_path)
        os.mkfifo(self.kbd_path)
        # Keep a writer on each FIFO (O_RDWR never blocks) so the forwarder does not see EOF before we are done.
        self.mw = os.open(self.mouse_path, os.O_RDWR)
        self.kw = os.open(self.kbd_path, os.O_RDWR)
        self.master, slave = pty.openpty()
        self.slave_path = os.ttyname(slave)
        self.slave = slave   # kept open: on macOS a master whose slave was never/no longer open reads EOF at once
        self.reader = Reader(self.master)
        self.reader.start()
        cmd = [sys.executable, FWD, "--mouse", self.mouse_path, "--kbd", self.kbd_path, "--tty", self.slave_path,
               "--any-tty", "--no-grab", *extra]
        if keyboard:
            cmd.append("--keyboard")
        env = dict(os.environ, PYTHONDONTWRITEBYTECODE="1")
        self.proc = subprocess.Popen(cmd, stderr=subprocess.PIPE, env=env)
        time.sleep(0.4)

    def mouse(self, data):
        os.write(self.mw, data)

    def kbd(self, data):
        os.write(self.kw, data)

    def wait_lines(self, n, timeout=2.0):
        end = time.time() + timeout
        while time.time() < end and len(self.reader.lines()) < n:
            time.sleep(0.01)
        return self.reader.lines()

    def finish(self, sig=None, close_master=False, timeout=3.0):
        if sig:
            self.proc.send_signal(sig)
        if close_master:
            self.reader.stop = True
            self.reader.join(2)
            os.close(self.master)
        try:
            rc = self.proc.wait(timeout)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            raise AssertionError("forwarder did not exit")
        time.sleep(0.15)
        self.reader.stop = True
        self.reader.join(2)
        err = self.proc.stderr.read().decode()
        for fd in (self.mw, self.kw, self.slave) + (() if close_master else (self.master,)):
            try:
                os.close(fd)
            except OSError:
                pass
        for f in (self.mouse_path, self.kbd_path):
            os.unlink(f)
        os.rmdir(self.tmp)
        return rc, err


def parse_m(lines):
    out = []
    for l in lines:
        if l.startswith("m "):
            f = [int(x) for x in l.split()[1:]]
            f += [0] * (5 - len(f))
            out.append(f)
    return out


def check(cond, msg):
    if not cond:
        raise AssertionError(msg)
    print(f"ok   {msg}", flush=True)


def main():
    signal.alarm(120)   # never hang a test run
    # 1. Coalescing: 250 moves at ~1 kHz in 0.25 s -> far fewer lines, exact sum, nothing else
    r = Rig()
    for _ in range(250):
        r.mouse(ev(EV_REL, 0, 2) + ev(EV_REL, 1, -1) + syn())
        time.sleep(0.001)
    time.sleep(0.2)
    ms = parse_m(r.wait_lines(1))
    sx, sy = sum(m[0] for m in ms), sum(m[1] for m in ms)
    check(sx == 500 and sy == -250, f"coalesced motion sums exactly (dx {sx}, dy {sy})")
    check(0 < len(ms) <= 250 * 0.001 / 0.004 * 2 + 10, f"250 moves -> {len(ms)} lines (4 ms interval)")
    check(all(m[2] == 0 for m in ms), "no buttons while moving")
    n0 = len(r.reader.lines())

    # 2. Button order: press, drag, release, right click, side button; wheel and hwheel
    r.mouse(ev(EV_KEY, BTN_LEFT, 1) + syn())
    for _ in range(5):
        r.mouse(ev(EV_REL, 0, 10) + syn())
    r.mouse(ev(EV_KEY, BTN_LEFT, 0) + syn())
    r.mouse(ev(EV_KEY, BTN_RIGHT, 1) + syn() + ev(EV_KEY, BTN_RIGHT, 0) + syn())
    r.mouse(ev(EV_KEY, BTN_SIDE, 1) + syn() + ev(EV_KEY, BTN_SIDE, 0) + syn())
    time.sleep(0.05)
    r.mouse(ev(EV_REL, 8, -1) + syn())
    time.sleep(0.05)
    r.mouse(ev(EV_REL, 6, 2) + syn())
    time.sleep(0.2)
    ms = parse_m(r.reader.lines()[n0:])
    states = [m[2] for m in ms]
    dedup = [s for i, s in enumerate(states) if i == 0 or s != states[i - 1]]
    check(dedup == [1, 0, 2, 0, 8, 0], f"button transitions in order {dedup}")
    check(sum(m[0] for m in ms if m[2] == 1) + sum(m[0] for m in ms if m[2] == 0) == 50, "drag motion kept")
    check([m[3] for m in ms if m[3]] == [-1], "vertical wheel line")
    check([m[4] for m in ms if m[4]] == [2], "horizontal wheel line")
    n1 = len(r.reader.lines())

    # 2b. SYN_DROPPED while a button is held: events up to the next SYN_REPORT are ignored, then the buttons are resynced
    #     (a FIFO cannot be asked with EVIOCGKEY, so all buttons go up)
    r.mouse(ev(EV_KEY, BTN_LEFT, 1) + syn())
    time.sleep(0.05)
    r.mouse(ev(EV_SYN, 3, 0) + ev(EV_REL, 0, 99) + ev(EV_KEY, BTN_RIGHT, 1) + syn())
    time.sleep(0.2)
    got = r.reader.lines()[n1:]
    check(got == ["m 0 0 1", "m 0 0 0"], f"SYN_DROPPED resync releases the lost button {got}")
    n1 = len(r.reader.lines())

    # 3. Keyboard: shift+a, cmd+c
    r.kbd(ev(EV_KEY, KEY_LEFTSHIFT, 1) + syn() + ev(EV_KEY, KEY_A, 1) + syn() + ev(EV_KEY, KEY_A, 0) + syn()
          + ev(EV_KEY, KEY_LEFTSHIFT, 0) + syn())
    r.kbd(ev(EV_KEY, KEY_LEFTMETA, 1) + ev(EV_KEY, KEY_C, 1) + syn() + ev(EV_KEY, KEY_C, 0)
          + ev(EV_KEY, KEY_LEFTMETA, 0) + syn())
    time.sleep(0.2)
    keys = [l for l in r.reader.lines()[n1:] if l.startswith("key ")]
    check(keys == ["key shift+a", "key cmd+c"], f"keyboard lines {keys}")
    n2 = len(r.reader.lines())

    # 4. Hotkey toggle (Scroll Lock): off -> release lines, motion ignored; both Ctrl + both Shift -> on again
    r.kbd(ev(EV_KEY, KEY_SCROLLLOCK, 1) + syn() + ev(EV_KEY, KEY_SCROLLLOCK, 0) + syn())
    time.sleep(0.3)
    r.mouse(ev(EV_REL, 0, 7) + syn())
    time.sleep(0.2)
    off = r.reader.lines()[n2:]
    check(off == ["m 0 0 0", "release"], f"toggle off sends release only {off}")
    r.kbd(ev(EV_KEY, KEY_LEFTCTRL, 1) + ev(EV_KEY, KEY_RIGHTCTRL, 1) + ev(EV_KEY, KEY_LEFTSHIFT, 1)
          + ev(EV_KEY, KEY_RIGHTSHIFT, 1) + syn())
    r.kbd(ev(EV_KEY, KEY_LEFTCTRL, 0) + ev(EV_KEY, KEY_RIGHTCTRL, 0) + ev(EV_KEY, KEY_LEFTSHIFT, 0)
          + ev(EV_KEY, KEY_RIGHTSHIFT, 0) + syn())
    time.sleep(0.3)
    r.mouse(ev(EV_REL, 1, 3) + syn())
    time.sleep(0.2)
    on = r.reader.lines()[n2 + 2:]
    check(on == ["m 0 3 0"], f"toggle on forwards again {on}")

    # 5. SIGINT: exits 0 and sends the release lines
    n3 = len(r.reader.lines())
    rc, err = r.finish(sig=signal.SIGINT)
    time.sleep(0.1)
    tail = r.reader.lines()[n3:]
    check(rc == 0 and tail == ["m 0 0 0", "release"] and "grabs released" in err, f"SIGINT: rc {rc}, tail {tail}")

    # 6. The console disappears (pty master closed): the forwarder stops by itself
    r = Rig(keyboard=False)
    r.mouse(ev(EV_REL, 0, 1) + syn())
    time.sleep(0.1)
    t0 = time.time()
    rc, err = r.finish(close_master=True)
    check(rc == 3 and "went away" in err and time.time() - t0 < 2.0, f"console gone: rc {rc} in {time.time() - t0:.2f} s")

    # 7. Pause quits; the mouse stream ending also stops cleanly
    r = Rig()
    r.kbd(ev(EV_KEY, KEY_PAUSE, 1) + syn())
    rc, err = r.finish()
    check(rc == 0 and "quit requested" in err, f"Pause quits (rc {rc})")
    r = Rig(keyboard=False)
    os.close(r.mw)
    rc, err = r.finish()
    check(rc == 0 and "ended" in err, f"mouse stream end stops (rc {rc})")

    # 8. Without --any-tty a pty is refused (not USB 1209:7004)
    master, slave = pty.openpty()
    p = subprocess.run([sys.executable, FWD, "--tty", os.ttyname(slave), "--mouse", "/dev/null", "--no-grab"],
                       capture_output=True, text=True, env=dict(os.environ, PYTHONDONTWRITEBYTECODE="1"))
    os.close(master)
    os.close(slave)
    check(p.returncode != 0 and "not the Y700 console" in p.stderr, "non-Y700 tty refused")

    print("ok   tests/input-forward-test.py: all checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
