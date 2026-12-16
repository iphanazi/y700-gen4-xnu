#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# display.sh: on the build host, boots a collection with NativeGopDisplay (tools/build-drivers.sh, then the link command it prints) in the emulator.
# The driver must draw its colour bars; refuse a framebuffer with another address, size or row, or a region that is too small,
# while the rest of the system goes on; and stay away with native-gop-display=0. KC names another collection, ONLY the one case to run.
# Needs the memory root disk out/root, which it builds. Exits nonzero when a case fails.
# display.sh plugin KLOG.txt: which processes loaded NativeSoftMetal, our Metal plug-in, according to a log (boot with stderr-log=1). Fails if none did.
set -u; cd "$(dirname "$0")/.."
if [ "${1:-}" = plugin ]; then
  who=$(sed -nE 's/^.*NativeSoftMetal: ([^:]+): .*/\1/p' "$2" | sort | uniq -c); [ -n "$who" ] || { echo "FAIL no process loaded NativeSoftMetal"; exit 1; }
  echo "NativeSoftMetal was loaded by (lines, process):"; echo "$who"; exit; fi
r=tests/run-in-container.sh; bad=0; N="NativeGopDisplay: "; export KC=${KC:-out/kc-graphics.bin}
$r bash loader/build.sh > /dev/null && $r bash tools/mkramdisk.sh > /dev/null || { echo "FAIL build"; exit 1; }
# bars SCREEN: exit 0 when the picture is the eight bars. The kernel draws its own progress meter over them, 234x18 (xnu's video_console.c), until
# somebody submits a frame; that one place may differ.
bars() { python3 -B -c 'import sys; sys.path.insert(0, "tests"); from frame import BARS, ppm
w, h, p = ppm(open(sys.argv[1], "rb").read()); d = [(i % w, i // w) for i, c in enumerate(p) if c != BARS[i % w * 8 // w]]
n = sum(not (283 <= x < 517 and 521 <= y < 539) for x, y in d); print(f"     {w}x{h}, {n} pixels are not the bars, {len(d) - n} more in the progress meter"); sys.exit(n > 0 or (w, h) != (800, 600))' "$1"; }
# run NAME "ARGUMENTS" yes|no LINE...: the bars are (not) on the screen, and the log has each LINE
run() { n=$1 args=$2 shown=$3; shift 3; [ "${ONLY:-$n}" = "$n" ] || return 0; e=; rm -f out/klog.txt out/screen.ppm
  DISPLAY_ON=1 DISK=out/root tools/bundle.sh qemu "native-gop-display-bars=1 native-gop-display-flip=0 native-gop-display-gpu-fence=0 $args" > /dev/null || { echo "FAIL $n: bundle"; bad=1; return; }
  $r bash tests/live-log.sh ${S:-60} > /dev/null 2>&1; cp out/klog.txt "out/display-$n.txt"; cp out/screen.ppm "out/display-$n.ppm"
  grep -q "ALL STEPS DONE" out/klog.txt || e="the system did not go on; "; ! grep -qE "FAILED|panic\(" out/klog.txt || e="${e}a failure or a panic; "
  for l in "$@"; do grep -qE "$l" out/klog.txt || e="${e}not in the log: $l; "; done
  if [ $shown = yes ]; then bars out/screen.ppm || e="${e}no bars on the screen; "
  else ! grep -qE "^${N}(started|framebuffer|first)" out/klog.txt || e="${e}the driver started; "; ! bars out/screen.ppm > /dev/null || e="${e}bars on the screen; "; fi
  if [ -z "$e" ]; then echo "ok   $n"; else echo "FAIL $n: $e"; grep "$N" out/klog.txt | tail -${L:-15}; bad=1; fi; }
run bars "" yes "^${N}boot framebuffer 0x[0-9a-f]+ 800x600 row 3200 depth 32" "^${N}framebuffer shows the colour bars" "^${N}started"
# D1: the measurement run at start (y700-dbench=1) with dirty segments and four held-frame bands, then with the cacheable framebuffer
# (y700-dfb=1): the bars must survive both (the run puts back what it read), and its line must come.
run bench "y700-dbench=1 y700-ddirty=1 y700-dmt=4" yes "^${N}Y700Display: write-combined framebuffer, filled in [0-9]+ us; stats every 10 s; bands: y700-dmt \(held frames\) 4; writes: dirty segments; bench at start" "^${N}Y700Display: bench \(start, write-combined framebuffer 800x600\): panel read [0-9]+ us" "^${N}Y700Display: bench dirty: recorded [0-9]+ us, unchanged [0-9]+ us \(0 bytes written\), all changed [0-9]+ us \(1 MB\); 4 bands [0-9]+ us"
run bench-fb "y700-dbench=1 y700-dfb=1" yes "^${N}framebuffer mapped (cacheable|write-combined)" "^${N}Y700Display: bench \(start, (cacheable|write-combined) framebuffer 800x600\)" "^${N}Y700Display: bench changed \(every pixel\) [0-9]+ us"
run wrong-address native-gop-display-wrong=address no "^${N}refused: another address"
run wrong-size native-gop-display-wrong=size no "^${N}refused: another size"
run wrong-row native-gop-display-wrong=row no "^${N}refused: the device tree's size or row"
run wrong-region native-gop-display-wrong=region no "^${N}refused: the device tree's region"
run off native-gop-display=0 no "^${N}probe on .*native-gop-display=0"
[ $bad = 0 ] && echo "all passed"; exit $bad
