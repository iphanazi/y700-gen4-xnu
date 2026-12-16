// SPDX-License-Identifier: BSD-2-Clause-Patent
// y700-rotated.js (K5g, WM3, K5h): tells Y700Touch the rotation macOS shows, so touch follows System Settings > Displays > Rotation.
// JavaScript for Automation, run by Apple's own /usr/bin/osascript (no new program, no trust cache change):
//   osascript -l JavaScript y700-rotated.js            poll every second, write on change (a LaunchAgent: com.y700.rotated.plist)
//   osascript -l JavaScript y700-rotated.js once       write once and exit
//   osascript -l JavaScript y700-rotated.js show [R]   print what it would write (for rotation R instead of macOS's), write nothing
//   osascript -l JavaScript y700-rotated.js set N [G]  write the pointer rotation N (and the gestures' G) once, unmapped: by hand
//   osascript -l JavaScript y700-rotated.js probe [S]  K5h: for S seconds (default 60) print where the pointer goes after each touch,
//                                                      and, after taps on the top-left then the top-right corner, the map to write
// It reads the public CGDisplayRotation of the main display (the panel; reference A's piano-rotated reads the same) and sets two
// properties on the Y700Touch service (IORegistryEntrySetCFProperty), which Y700Touch takes from an administrator or the console user
// and applies at the next touch-down:
//   "piano-touch-rotation"         the absolute pointer's rotation (the HID report's X/Y): MAP[CGDisplayRotation / 90]
//   "y700-touch-gesture-rotation"  the gestures' rotation (two-finger scroll in the owner's up/down): GMAP[CGDisplayRotation / 90]
//                                  (K5h, drivers/Y700Touch/TouchPointer.h). A driver before K5h refuses it: then it is left alone.
//
// The maps are read from MAP_FILE at every poll, so they can be changed on the running tablet without a reboot (within a second, at the
// next touch-down). First line: MAP, four of 0/90/180/270 for what macOS shows as 0, 90, 180 and 270:
//   sudo sh -c 'echo 0 0 0 0 > "/Library/Application Support/Y700/touch-rotation-map"'
// K5h (docs/status/k5h.md): the 12-14 desk runs had the pointer wrong at both 270 (MAP 0 90 180 270) and 90 (MAP 0 270 180 90): macOS
// rotates this absolute pointer with the display itself, so the driver must send panel coordinates, MAP 0 0 0 0, also the default
// without the file or with a bad one. An optional second line is GMAP (default 0 90 180 270, CGDisplayRotation's own sense). An agent
// before K5h takes a two-line file as bad (and falls back to 0 90 180 270): keep one line on those images.
ObjC.import('CoreGraphics');
ObjC.import('IOKit');
ObjC.import('Foundation');

var MAP_FILE = (function () {   // Y700_ROTATION_MAP: another file, for tests/rotated-map.sh only
  var e = ObjC.unwrap($.NSProcessInfo.processInfo.environment.objectForKey('Y700_ROTATION_MAP'));
  return e ? e : '/Library/Application Support/Y700/touch-rotation-map';
})();
var POINTER_DEFAULT = [0, 0, 0, 0];
var GESTURE_DEFAULT = [0, 90, 180, 270];
var POINTER_KEY = 'piano-touch-rotation', GESTURE_KEY = 'y700-touch-gesture-rotation';
var UNSUPPORTED = 0xe00002c7;   // kIOReturnUnsupported: a Y700Touch before K5h does not know GESTURE_KEY

function valid(r) { return r === 0 || r === 90 || r === 180 || r === 270; }
function num(s) { return /^[0-9]+$/.test(s || '') ? parseInt(s, 10) : -1; }

function rotation() {
  var r = Math.round($.CGDisplayRotation($.CGMainDisplayID()));
  r = ((r % 360) + 360) % 360;
  return valid(r) ? r : -1;
}

function four(line) {
  var f = line.trim().split(/\s+/);
  if (f.length !== 4) return null;
  var m = f.map(num);
  return m.every(valid) ? m : null;
}

// {pointer, gesture}: the file's first line and its optional second line. A bad line, or more than two, and the file counts as absent.
function maps() {
  var none = {pointer: POINTER_DEFAULT, gesture: GESTURE_DEFAULT};
  var s = $.NSString.stringWithContentsOfFileEncodingError($(MAP_FILE), $.NSUTF8StringEncoding, null);
  if (!s || s.isNil()) return none;
  var lines = ObjC.unwrap(s).split('\n').filter(function (l) { return l.trim() !== ''; });
  if (lines.length < 1 || lines.length > 2) return none;
  var p = four(lines[0]), g = lines.length === 2 ? four(lines[1]) : GESTURE_DEFAULT;
  return p && g ? {pointer: p, gesture: g} : none;
}

// Writes {key: degrees, ...} to the Y700Touch service in one call (Y700Touch takes the two keys together, so a touch-down never sees half
// of a pair). 0 on success, else an IOReturn (or -1: no Y700Touch service).
function tell(pairs) {
  var svc = $.IOServiceGetMatchingService(0, $.IOServiceMatching('Y700Touch'));
  if (!svc) return -1;
  var d = $.NSMutableDictionary.dictionary;
  for (var k in pairs) d.setObjectForKey($.NSNumber.numberWithInt(pairs[k]), $(k));
  var rc = $.IORegistryEntrySetCFProperties(svc, d);
  $.IOObjectRelease(svc);
  return rc >>> 0;
}
function tellKey(key, deg) { var p = {}; p[key] = deg; return tell(p); }
function both(t, g) { var p = {}; p[POINTER_KEY] = t; p[GESTURE_KEY] = g; return tell(p); }

// What the driver was last told (the properties Y700Touch publishes on a request), or -1.
ObjC.bindFunction('IORegistryEntryCreateCFProperty', ['id', ['unsigned int', 'id', 'void *', 'unsigned int']]);
function told(key) {
  var svc = $.IOServiceGetMatchingService(0, $.IOServiceMatching('Y700Touch'));
  if (!svc) return -1;
  var v = $.IORegistryEntryCreateCFProperty(svc, $(key), null, 0);
  $.IOObjectRelease(svc);
  if (!v || (v.isNil && v.isNil())) return -1;
  var n = ObjC.unwrap(v);
  return typeof n === 'number' && valid(n) ? n : -1;
}
function said(rc) { return rc === 0 ? 'ok' : rc === -1 ? 'no Y700Touch service' : 'IORegistryEntrySetCFProperty 0x' + rc.toString(16); }

// probe (K5h): where the pointer lands after each touch, as fractions of the main display. The owner taps the top-left corner of the
// screen, then the top-right one (as he sees them). With the pointer told t at rotation r, a pure rotation m of the result (the top-left
// tap landing top-left: 0, top-right: 90, bottom-right: 180, bottom-left: 270, TouchRotation.h's sense) is undone by telling t - m.
var CORNER = {0: 'top-left', 90: 'top-right', 180: 'bottom-right', 270: 'bottom-left'};
function corner(fx, fy) {
  var e = 0.15, l = fx < e, r = fx > 1 - e, t = fy < e, b = fy > 1 - e;
  return l && t ? 0 : r && t ? 90 : r && b ? 180 : l && b ? 270 : -1;
}

function cursor() {
  var ev = $.CGEventCreate(null);
  if (!ev) return null;
  var p = $.CGEventGetLocation(ev);   // no CFRelease: the bridge owns ev (releasing it here crashes osascript)
  return {x: p.x, y: p.y};
}

// The verdict from the two corners the taps landed in (top-left's a, top-right's b), the told t at rotation r and the map.
function verdict(a, b, t, r, m) {
  if (a < 0 || b < 0) return 'probe: a touch did not land in a corner: not a rotation (scaled or offset); keep these lines for the log';
  if (b !== (a + 90) % 360) return 'probe: top-left went ' + CORNER[a] + ', top-right went ' + CORNER[b] + ': a mirror, not a rotation; keep these lines';
  if (!valid(t)) return 'probe: CGDisplayRotation is not 0/90/180/270';
  var want = ((t - a) % 360 + 360) % 360, nm = m.pointer.slice();
  // right as told, and the map says the same (a hand-made set N can be right while the file is not: Codex K5h round 2)
  if (want === t && m.pointer[r / 90] === t) return 'probe: touch is right (pointer told ' + t + ' at rotation ' + r + '); nothing to change';
  nm[r / 90] = want;
  var lines = m.gesture.join(' ') === GESTURE_DEFAULT.join(' ') ? nm.join(' ') : nm.join(' ') + '\\n' + m.gesture.join(' ');
  return 'probe: tell ' + want + ' at rotation ' + r + ' (now ' + t + '):\n  sudo sh -c \'printf "' + lines +
         '\\n" > "/Library/Application Support/Y700/touch-rotation-map"\'';
}

// A tap is a left-button press from the HID system (CGEventSourceCounterForEventType: kCGEventSourceStateHIDSystemState 1,
// kCGEventLeftMouseDown 1); its place is where the pointer is once it has stood still for 0.3 s after the press.
function presses() { return $.CGEventSourceCounterForEventType(1, 1); }

function probe(seconds) {
  var d = $.CGMainDisplayID(), bd = $.CGDisplayBounds(d), r = rotation(), m = maps();
  if (!(bd.size.width > 0 && bd.size.height > 0)) return 'probe: no main display (run it in the logged-in session: sudo launchctl asuser <uid> osascript ...)';
  if (r < 0) return 'probe: CGDisplayRotation is not 0/90/180/270';
  var t = told(POINTER_KEY);   // what the driver was told, not what the map says (a hand-made set, a failed write: Codex K5h P1)
  console.log('y700-rotated probe: display ' + bd.size.width + 'x' + bd.size.height + ' points, CGDisplayRotation ' + r + ', map ' +
              m.pointer.join(' ') + ' (gestures ' + m.gesture.join(' ') + '), Y700Touch told ' + t + ' (gestures ' + told(GESTURE_KEY) + ')');
  if (t < 0) return 'probe: Y700Touch has not been told a rotation (is com.y700.rotated running?): nothing to measure against';
  if (!cursor()) return 'probe: no pointer location (run it in the logged-in session: sudo launchctl asuser <uid> osascript ...)';
  var ask = ['Tap the TOP-LEFT corner of the screen (as you see it), once, briefly.', 'Now tap the TOP-RIGHT corner, once, briefly.'];
  var seen = [], n0 = presses(), pressed = false, last = null, still = 0;
  console.log(ask[0]);
  for (var i = 0; i < seconds * 10; i++) {
    delay(0.1);
    if (rotation() !== r || told(POINTER_KEY) !== t) return 'probe: the rotation changed during the probe; start again';
    var n = presses();
    if (n !== n0) { n0 = n; pressed = true; last = cursor(); still = 0; continue; }
    if (!pressed) continue;
    var c = cursor();
    if (!c) continue;
    if (!last || Math.abs(c.x - last.x) > 2 || Math.abs(c.y - last.y) > 2) { last = c; still = 0; continue; }
    if (++still < 3) continue;
    pressed = false;
    var fx = (c.x - bd.origin.x) / bd.size.width, fy = (c.y - bd.origin.y) / bd.size.height, k = corner(fx, fy);
    console.log('pointer at ' + Math.round(c.x) + ',' + Math.round(c.y) + ' (' + fx.toFixed(2) + ', ' + fy.toFixed(2) + ')' +
                (k >= 0 ? ': the ' + CORNER[k] + ' corner' : ''));
    seen.push(k);
    if (seen.length === 2) return verdict(seen[0], seen[1], t, r, m);
    console.log(ask[1]);
  }
  return 'probe: ' + seen.length + ' tap(s) in ' + seconds + ' s; tap the top-left corner, then the top-right one';
}

function run(argv) {
  var mode = argv.length ? argv[0] : 'poll';
  if (mode === 'set') {
    var n = num(argv[1]), g = argv.length > 2 ? num(argv[2]) : -2;
    if (!valid(n) || (g !== -2 && !valid(g))) return 'set: 0, 90, 180 or 270 (and optionally the gestures\' 0, 90, 180 or 270)';
    return 'y700-rotated: told ' + n + (g === -2 ? ': ' + said(tellKey(POINTER_KEY, n)) : ', gestures ' + g + ': ' + said(both(n, g)));
  }
  if (mode === 'show') {
    var r0 = valid(num(argv[1])) ? num(argv[1]) : rotation(), m0 = maps();
    return 'CGDisplayRotation ' + r0 + ', map ' + m0.pointer.join(' ') + ', gestures ' + m0.gesture.join(' ') +
           (r0 >= 0 ? ', would tell ' + m0.pointer[r0 / 90] + ', gestures ' + m0.gesture[r0 / 90] : '');
  }
  // tests/rotated-map.sh only: verdict A B T R, A and B the corners (0/90/180/270, '-' none), T told at rotation R, the file's map
  if (mode === 'verdict') return verdict(num(argv[1]), num(argv[2]), num(argv[3]), num(argv[4]), maps());
  if (mode === 'probe') return probe(num(argv[1]) > 0 ? num(argv[1]) : 60);
  var lastP = -2, lastG = -2, legacy = false;   // legacy: a Y700Touch before K5h refuses the pair; it takes the pointer's key alone
  while (true) {
    var r = rotation();
    if (r >= 0) {
      var m = maps(), t = m.pointer[r / 90], gt = m.gesture[r / 90];
      if (t !== lastP || (!legacy && gt !== lastG)) {
        var rc = legacy ? UNSUPPORTED : both(t, gt);
        if (rc === UNSUPPORTED) {
          if (!legacy) console.log('y700-rotated: Y700Touch takes no gesture rotation (before K5h): the pointer only');
          legacy = true;
          rc = tellKey(POINTER_KEY, t);
        }
        console.log('y700-rotated: rotation ' + r + ', told ' + t + (legacy ? '' : ', gestures ' + gt) + ': ' + said(rc));
        if (rc === 0) { lastP = t; lastG = gt; }
      }
    }
    if (mode === 'once') return;
    delay(1);
  }
}
