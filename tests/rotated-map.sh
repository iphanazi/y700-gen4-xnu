#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# rotated-map.sh (WM3, K5h, on a Mac): tools/desktop/y700-rotated.js's maps (touch-rotation-map) with Apple's osascript, nothing written
# to any service. K5h: no file or a bad one = pointer 0 0 0 0 (panel coordinates: macOS rotates the pointer itself), gestures 0 90 180 270;
# a first line sets the pointer map (WM3's 0 270 180 90 still works), an optional second line the gestures'; set refuses a non-rotation;
# the probe's verdict (corners where the top-left and top-right taps landed) gives the map entry that undoes a rotation.
set -euo pipefail; cd "$(dirname "$0")/.."; T=$(mktemp -d "${TMPDIR:-/tmp}/rotmap.XXXXXX"); trap 'rm -rf "$T"' EXIT
J=tools/desktop/y700-rotated.js
js() { Y700_ROTATION_MAP=$T/map osascript -l JavaScript "$J" "$@" 2>&1; }
want() { local got; got=$(js show "$1")   # want ROTATION POINTER GESTURES
  [[ "$got" == *"would tell $2, gestures $3" ]] || { echo "FAIL map [$(cat "$T/map" 2>/dev/null)] rotation $1: $got"; exit 1; }; }
defaults() { want 0 0 0; want 90 0 90; want 180 0 180; want 270 0 270; }
rm -f "$T/map"; defaults
for bad in '0 270 180' '0 271 180 90' 'x y z w' '0 270 180 90 0' '' '-90 0 0 0' $'0 0 0 0\n0 90 180' $'0 0 0 0\n0 90 180 270\n0 0 0 0'; do
  printf '%s\n' "$bad" > "$T/map"; defaults; done
printf '0 270 180 90\n' > "$T/map"; want 0 0 0; want 90 270 90; want 180 180 180; want 270 90 270      # WM3's map, one line
printf '  0\t0 0  0  \n' > "$T/map"; want 270 0 270
printf '0 0 0 0\n0 270 180 90\n' > "$T/map"; want 90 0 270; want 270 0 90                               # the gestures' line
printf '0 0 0 0\n\n' > "$T/map"; want 270 0 270                                                             # an empty line is no line
cmp -s tools/desktop/touch-rotation-map <(printf '0 0 0 0\n') || { echo "FAIL tools/desktop/touch-rotation-map is not 0 0 0 0"; exit 1; }
cp tools/desktop/touch-rotation-map "$T/map"; want 270 0 270
for s in 45 '90 45' '' '90 x'; do
  # shellcheck disable=SC2086
  [[ "$(js set $s)" == "set: 0, 90, 180 or 270"* ]] || { echo "FAIL set $s accepted"; exit 1; }; done
# verdict A B T R: the top-left tap landed in corner A, the top-right one in B, with the pointer told T at rotation R
v() { local got; got=$(js verdict "$1" "$2" "$3" "$4"); [[ "$got" == *"$5"* ]] || { echo "FAIL verdict $1 $2 $3 $4: $got"; exit 1; }; }
printf '0 0 0 0\n' > "$T/map"
v 0 90 0 270 'touch is right'
v 90 180 0 270 'printf "0 0 0 270\n"'       # landed a quarter turn clockwise: tell 270 (a display that does not rotate the pointer)
v 180 270 0 270 'printf "0 0 0 180\n"'
v 270 0 0 270 'printf "0 0 0 90\n"'
v 0 270 0 270 'a mirror'
v - 90 0 270 'did not land in a corner'
printf '0 0 0 90\n' > "$T/map"; v 90 180 90 270 'printf "0 0 0 0\n"'   # m1 (12-14): told 90, top-left landed top-right: tell 0
printf '0 0 0 0\n' > "$T/map"; v 0 90 90 270 'printf "0 0 0 90\n"'    # right with a hand-made set 90 while the file says 0: write it
printf '0 0 0 0\n0 270 180 90\n' > "$T/map"; v 90 180 0 270 'printf "0 0 0 270\n0 270 180 90\n"'   # keeps the gestures' line
echo "ok   y700-rotated.js: no or bad map = pointer 0 0 0 0 and gestures 0 90 180 270, one or two lines, set refuses 45, probe verdicts"
