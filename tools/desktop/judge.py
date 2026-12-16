#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""judge.py DIR: task K1, did a run of tools/desktop/run.sh reach the desktop with the Dock and Finder? DIR holds T.ppm (screenshots, 800x600)
and T.txt (decoded logs) of one run. Prints the evidence and exits 0 only when all of these hold:
  log:    WindowServer was started (its exec line is in the first 128 KB, which the log area always keeps). Dock's and Finder's exec lines and
          "NativeGopDisplay: first swap submitted by pid N WindowServer" are reported when the kept log still has them: the rest of the log area
          is a ring of about 380 KB, so a run whose first screenshot is after ~1000 s may have lost them. A screenshot with a
          menu bar and a Dock is itself WindowServer's frame in the framebuffer (the kernel's console draws nothing like it);
  screen: at least one screenshot shows a menu bar (a band at the top with white text where "Finder" is written) and a Dock (a band of
          saturated icon colours at the bottom), and is not the black boot screen.
The thresholds come from the runs d7 (desktop, no Dock: 1080.ppm) and d8 (desktop with Dock: 1200.ppm), see docs/status/k1.md."""
import re, sys
from pathlib import Path

def ppm(path):
    b = path.read_bytes(); parts = b.split(maxsplit=4); w, h = int(parts[1]), int(parts[2]); return w, h, parts[4]

def stats(path):
    w, h, px = ppm(path)
    def pix(x, y): o = (y * w + x) * 3; return px[o], px[o + 1], px[o + 2]
    def region(x0, x1, y0, y1):
        for y in range(y0, y1):
            for x in range(x0, x1): yield pix(x, y)
    lum = lambda p: (p[0] * 299 + p[1] * 587 + p[2] * 114) // 1000
    sat = lambda p: (max(p) - min(p)) * 255 // max(1, max(p))
    whole = [lum(p) for p in region(0, w, 0, h, ) if True][::7]
    bar = [lum(p) for p in region(0, w, 2, 24)]
    word = [lum(p) for p in region(52, 98, 6, 22)]              # where the menu bar writes "Finder"
    dock = list(region(30, w - 30, 552, 592))
    return dict(mean=sum(whole) / len(whole), bar=sum(bar) / len(bar), text=sum(1 for v in word if v > 200),
                icons=sum(1 for p in dock if sat(p) > 140 and max(p) > 150))

def main(d):
    d = Path(d); shots = sorted(d.glob('*.ppm'), key=lambda p: int(p.stem)) if d.is_dir() else []
    if not shots: print(f'{d}: no screenshots'); return 1
    logs = ' '.join(p.read_text(errors='replace') for p in d.glob('*.txt'))
    swap = re.search(r'first swap submitted by pid \d+ WindowServer', logs)
    ws = re.search(r'exec: pid \d+ WindowServer\n', logs)
    dock, finder = re.search(r'exec: pid \d+ Dock\n', logs), re.search(r'exec: pid \d+ Finder\n', logs)
    good = []
    for shot in shots:
        s = stats(shot)
        ok = s['mean'] > 40 and s['bar'] > 100 and s['text'] > 40 and s['icons'] > 800
        good += [shot.name] if ok else []
        print(f'  {shot.name}: mean {s["mean"]:.0f}, menu bar {s["bar"]:.0f}, menu text {s["text"]}, dock icon pixels {s["icons"]} -> {"desktop with Dock" if ok else "no"}')
    passed = bool(good) and bool(ws)
    print(f'{d.name}: screenshots with menu bar and Dock: {" ".join(good) or "none"}; log: WindowServer {"yes" if ws else "no"} (first swap line {"kept" if swap else "not in the kept log"}), Dock exec {"kept" if dock else "not kept"},'
          f' Finder exec {"kept" if finder else "not kept"} -> {"PASS" if passed else "FAIL"}')
    return 0 if passed else 1

if __name__ == '__main__':
    sys.exit(main(sys.argv[1]))
