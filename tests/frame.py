#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""frame.py SCREEN.ppm KLOG.txt REFERENCE.ppm [LOG1.txt]: does this boot show the first frame that WindowServer drew? Prints one line for each of
three conditions, says what is missing, and exits 0 only when all hold. "frame.py test" runs its own tests.
frame.py log KLOG.txt LOG1.txt: only the first two, for the tablet, where a person judges the picture (tools/on-tablet.sh).

1. The colour bars are off in the boot arguments. The kernel prints at most 254 characters of a line and live-log.sh keeps 210, so for a long
   command line the loader's log (LOG1.txt, out/last/log1.txt of the same boot) must show the rest.
2. The process that submitted the first swap was WindowServer, NativeGopDisplay copied a frame after that, and this process did not end until the
   log stops. The kernel reports ends only with exec-log=1, so without it a silent log proves nothing. NativeGopDisplay must name the process:
       NativeGopDisplay: first swap submitted by pid 81 WindowServer
3. The picture is new. REFERENCE is a screenshot of the same bundle started with native-gop-display=0: the driver then stays away, and the screen
   keeps whatever firmware, loader and kernel left on it. A pointer on black differs from that, and it has smooth edges, which no console text has."""
import re, struct, sys
from collections import Counter
POINTER = 20            # this many pixels must differ from the background; a pointer has over a hundred, one line of a small letter fewer
GAP = '----- latest part of the log -----'      # logdec.py: between the start of the log and the ring with its end; lines may be lost there
BARS = [bytes(c) for c in ((255, 255, 255), (255, 255, 0), (0, 255, 255), (0, 255, 0), (255, 0, 255), (255, 0, 0), (0, 0, 255), (0, 0, 0))]

def arguments(log, loader):
    """The kernel's command line, or why it is not known."""
    m = re.findall(r'^Kernel boot args: (.*)', log, re.M)
    if len(m) != 1: return None, f'the log has {len(m)} lines "Kernel boot args:", not one'
    if loader is None: return (m[0], '') if len(m[0]) < 180 else (None, 'the boot arguments are cut off in the log, and the loader\'s log was not given')
    full = re.findall(r'^args: (.*)', loader, re.M)
    if not full or full[-1].strip()[:180] != m[0].strip()[:180]: return None, 'the loader\'s log shows other boot arguments than the kernel\'s: not the same boot'
    return full[-1], ''

def number(args, name):
    """As the kernel reads it: of two the last one counts, and a bare name is 1. None: not there. -1: not a number."""
    n = None
    for a in args.split():
        k, eq, v = a.partition('=')
        if k == name:
            try: n = int(v, 0) if eq else 1
            except ValueError: n = -1
    return n

def bars_off(log, loader=None):
    args, why = arguments(log, loader)
    if args is None: return why
    if number(args, 'native-gop-display-bars'): return 'native-gop-display-bars is on in the boot arguments'      # None and 0 are off
    if 'NativeGopDisplay: framebuffer shows the colour bars' in log: return 'the driver says that it drew the colour bars'
    return ''

def alive(log, loader=None):
    args, why = arguments(log, loader)
    if args is None: return why
    if (number(args, 'exec-log') or 0) < 1: return 'exec-log=1 is not in the boot arguments, so the log would not show that WindowServer ended'
    if 'panic(' in log: return 'the kernel panicked'
    s = re.search(r'^NativeGopDisplay: first swap submitted(.*)', log, re.M)
    if not s: return 'nobody submitted a frame: no line "NativeGopDisplay: first swap submitted"'
    who = re.fullmatch(r' by pid (\d+) (.+?)\s*', s[1])
    if not who: return 'the driver does not say which process submitted the first frame'
    if who[2] != 'WindowServer': return f'the first frame came from {who[2]}, not from WindowServer'
    pid, after = who[1], log[s.end():]
    if not re.search(r'^NativeGopDisplay: first copy \d+x\d+ format \S+ into the framebuffer', after, re.M):
        return 'WindowServer submitted a frame, but the driver did not copy it: no line "NativeGopDisplay: first copy ... into the framebuffer"'
    for line in after.splitlines():
        m = re.search(r'\b(?:exit|crash|abort): pid (\d+)\b', line)
        if m[1] == pid if m else 'WindowServer' in line and re.search(r'exited|crash|abort|SIG[A-Z]|kill|terminat|corpse', line, re.I):
            return f'WindowServer (pid {pid}) ended after its frame: {line.strip()[:150]}'
    if GAP in after: return 'the log has a gap after the frame, and the end of WindowServer may be in it'
    return ''

def ppm(data):
    m = re.match(rb'P6\s+(?:#[^\n]*\n\s*)*(\d+)\s+(\d+)\s+255\s', data)
    if not m: raise ValueError('not a P6 picture with 8 bits a colour')
    w, h = int(m[1]), int(m[2]); d = data[m.end():]
    if not w or not h or len(d) != w * h * 3: raise ValueError(f'{w}x{h} needs {w * h * 3} bytes, not {len(d)}')
    return w, h, [d[i:i + 3] for i in range(0, len(d), 3)]

def new_picture(shot, ref):
    try: w, h, p = ppm(shot)
    except ValueError as e: return f'the screenshot is unusable: {e}'
    try: rw, rh, r = ppm(ref)
    except ValueError as e: return f'the reference is unusable: {e}'
    if (w, h) != (rw, rh): return f'the reference is {rw}x{rh}, the screenshot {w}x{h}'
    ground, n = Counter(p).most_common(1)[0]
    if w * h - n < POINTER: return f'one plain colour, #{ground.hex()}: {w * h - n} other pixels'
    col = [c * w // 8 for c in range(9)]; hit = 0
    for c in range(8):
        part = Counter(); [part.update(p[y * w + col[c]:y * w + col[c + 1]]) for y in range(0, h, 4)]
        hit += part[BARS[c]] * 10 > sum(part.values()) * 8      # 80 %: a pointer or some text over the bars does not make them a frame
    if hit == 8: return 'the 8 colour bars'
    # Still the old picture: both its background and what was on it are mostly where they were.
    old = Counter(r).most_common(1)[0][0]; ink = [a == b for a, b in zip(p, r) if b != old]; rest = sum(a == b == old for a, b in zip(p, r))
    if len(ink) >= POINTER and sum(ink) * 2 > len(ink) and rest * 2 > w * h - len(ink): return 'the same picture as without the display driver (firmware, loader or kernel)'
    # The text console moves on between two boots, so the reference does not catch it. Its letters have hard edges: 8x8 blocks of just two colours
    # with at least three different rows (the straight edge of a window has two). What WindowServer draws is smoothed and has more colours.
    if len(set(p)) == 2: return 'only two colours: a text console or its cursor'
    hard = soft = 0
    for y in range(0, h - h % 8, 8):
        for x in range(0, w - w % 8, 8):
            rows = [p[(y + i) * w + x:(y + i) * w + x + 8] for i in range(8)]; n = len(set().union(*rows)); soft += n > 2; hard += n == 2 and len(set(map(tuple, rows))) > 2
    if hard and hard >= soft * 9: return f'a text console: {hard} blocks with hard edges, {soft} with smooth ones'
    return ''

def judge_log(log, loader=None): return [('colour bars off', bars_off(log, loader)), ('WindowServer alive, its frame copied', alive(log, loader))]
def judge(shot, log, ref, loader=None): return judge_log(log, loader) + [('a new picture', new_picture(shot, ref))]

def main(argv):
    only_log = argv[:1] == ['log']; argv = argv[only_log:]
    if len(argv) not in ((2,) if only_log else (3, 4)): sys.exit(__doc__)
    b = [open(f, 'rb').read() for f in argv]; t = lambda x: x.decode('latin-1').replace('\r', '')
    found = judge_log(t(b[0]), t(b[1])) if only_log else judge(b[0], t(b[1]), b[2], t(b[3]) if b[3:] else None)
    bad = [(n, why) for n, why in found if print(f'{"NO" if why else "ok"}   {n}{": " + why if why else ""}') or why]
    print('no first frame' if bad else 'the log shows a first frame' if only_log else 'FIRST FRAME'); return bool(bad)

def test():
    W, H = 320, 240; black, white = b'\0\0\0', b'\xff\xff\xff'; bad = 0
    def image(at): return b'P6\n%d %d\n255\n' % (W, H) + b''.join(at(x, y) for y in range(H) for x in range(W))
    def pointer(x, y, under):      # an arrow 12 wide and 19 high: black, a white edge, and a soft grey one outside it
        x -= 100; y -= 90; edge = min(x, y - x * 1.5) if y < 19 else -9
        return black if edge >= 2 else white if edge >= 1 else b'\x80\x80\x80' if edge >= 0 else under
    def letters(seed, lit=white, under=black, rows=99):       # hard-edged 8x16 cells with some noise as glyphs, as a console draws them
        def at(x, y):
            v = (x // 8 * 7919 + y // 16 * 104729 + seed) * 2654435761 >> 7 & 0xffffffff
            return lit if y // 16 < rows and x // 8 % 9 and 0 < x % 8 < 7 and 2 < y % 16 < 13 and (v >> (x % 8 + y % 16 * 3) % 29) & 1 else under
        return at
    def logo(x, y): d = (x - 160) ** 2 + (y - 120) ** 2; return bytes((60 + x // 4, 90, 40 + y // 2)) if d < 1600 else black      # smooth colours, as a firmware logo
    bar = lambda x, y: BARS[x * 8 // W]; window = lambda x, y: bytes((200 + x // 16, 210, 220)) if 40 < x < 280 and 30 < y < 200 else b'\x20\x30\x50'
    text, plain, arrow = image(letters(1)), image(lambda x, y: black), image(lambda x, y: pointer(x, y, black))
    args = '-x rd=md0 exec-log=1 native-gop-display-flip=0'
    # The kernel reports an exec inside a process as an end of the old image with the same pid (seen in a real log), here that of xpcproxy.
    def log(args=args, drop=None, more='', name=' by pid 81 WindowServer'):
        l = ['Darwin Kernel Version 25.5.0', 'Kernel boot args: ' + args, 'exec: pid 81 WindowServer', 'exit: pid 81 xpcproxy status 0', 'NativeGopDisplay: framebuffer cleared to black', 'NativeGopDisplay: first swap submitted' + name,
             'NativeGopDisplay: first frame (swap 1); boot console released from the screen (at 9000 ms)', 'NativeGopDisplay: first copy 320x240 format 0x42475241 into the framebuffer in 900 us', 'exec: pid 90 bash']
        return '\n'.join(x for x in l if not (drop and drop in x)) + '\n' + more
    good = log(); long = args + ' filler=' + 'x' * 250; cut = log(long).replace('Kernel boot args: ' + long, ('Kernel boot args: ' + long)[:210])
    def case(name, want, shot=arrow, text_=good, ref=text, loader=None):
        nonlocal bad; got = [bool(why) for _, why in judge(shot, text_, ref, loader)]; ok = got == [i in want for i in (1, 2, 3)]; bad += not ok
        print(f'{"ok  " if ok else "FAIL"} {"accepted" if not want else "refused"}: {name}' + ('' if ok else f'  {judge(shot, text_, ref, loader)}'))
    # Accepted. The number in the other cases is the only condition that may fail.
    case('pointer on black, text before', ()); case('pointer on black, black before', (), ref=plain); case('pointer on black, a logo before', (), ref=image(logo))
    case('a window', (), shot=image(window)); case('a window, a white reference', (), shot=image(window), ref=image(lambda x, y: white))
    case('bars=0 written out', (), text_=log(args + ' native-gop-display-bars=0')); case('bars=1 after bars=0', (1,), text_=log(args + ' native-gop-display-bars=0 native-gop-display-bars=1'))
    case('an earlier WindowServer ended before the frame', (), text_='exit: pid 70 WindowServer status 0x6\n' + good)
    case('another process ended', (), text_=log(more='exit: pid 90 bash status 0\nexit: pid 810 x status 0\n')); case('a long command line with the loader\'s log', (), text_=cut, loader='args: ' + long + '\n')
    case('the log is cut before the frame', (), text_='start\n' + GAP + '\n' + good)
    for a in ('=1', '', '=0x1', '=yes'): case('bars on: native-gop-display-bars' + a, (1,), text_=log(args + ' native-gop-display-bars' + a))
    case('bars drawn according to the driver', (1,), text_=log(more='NativeGopDisplay: framebuffer shows the colour bars\n'))
    case('no boot arguments in the log', (1, 2), text_=log(drop='Kernel boot args')); case('boot arguments cut off', (1, 2), text_=cut); case('bars in the part that was cut off', (1,), text_=cut, loader='args: ' + long + ' native-gop-display-bars=1\n')
    case('the loader\'s log of another boot', (1, 2), loader='args: -v\n')
    case('ends are not logged', (2,), text_=log(args.replace('exec-log=1 ', ''))); case('ends are not logged, exec-log=0', (2,), text_=log(args.replace('exec-log=1', 'exec-log=0')))
    case('nothing submitted', (2,), text_=log(drop='submitted')); case('submitted, not copied', (2,), text_=log(drop='first copy')); case('only the second display copied', (2,), text_=good.replace('Display: first copy', 'Display-ext: first copy'))
    case('the driver does not name the process', (2,), text_=log(name='')); case('the frame is somebody else\'s', (2,), text_=log(name=' by pid 60 recoveryosd'))
    for e in ('exit: pid 81 WindowServer status 0x6', 'crash: pid 81 WindowServer exc 1 code 0x1 0x0', 'abort: pid 81 WindowServer cache 0x0', 'Process[81] crashed: WindowServer. Too many corpses being created.', 'com.apple.WindowServer: exited due to SIGKILL'):
        case('after the frame: ' + e, (2,), text_=log(more=e + '\n'))
    case('ended, then started again', (2,), text_=log(more='exit: pid 81 WindowServer status 0x6\nexec: pid 99 WindowServer\n')); case('a panic', (2,), text_=log(more='panic(cpu 0 caller 0x0): x\n')); case('a gap after the frame', (2,), text_=log(more=GAP + '\nend\n'))
    case('8 bars', (3,), shot=image(bar)); case('8 bars with a pointer', (3,), shot=image(lambda x, y: pointer(x, y, bar(x, y))))
    case('the same console text', (3,), shot=text); case('other console text', (3,), shot=image(letters(5))); case('grey console text on blue', (3,), shot=image(letters(9, b'\xaa\xaa\xaa', b'\0\0\x80')))
    case('a single line of console text', (3,), shot=image(letters(3, rows=1)), ref=plain); case('only the cursor of a console', (3,), shot=image(lambda x, y: white if x < 8 and 16 <= y < 32 else black), ref=plain); case('console text with a pointer', (3,), shot=image(lambda x, y: pointer(x, y, letters(5)(x, y))))
    case('the firmware picture', (3,), shot=image(logo), ref=image(logo)); case('the firmware picture with a pointer', (3,), shot=image(lambda x, y: pointer(x, y, logo(x, y))), ref=image(logo))
    case('black', (3,), shot=plain); case('white', (3,), shot=image(lambda x, y: white)); case('black, black before', (3,), shot=plain, ref=plain)
    case('a few odd pixels', (3,), shot=image(lambda x, y: white if y == 0 and x < 9 else black)); case('a cut screenshot', (3,), shot=arrow[:-1]); case('no screenshot', (3,), shot=b''); case('no reference', (3,), ref=b''); case('a reference of another size', (3,), ref=b'P6\n1 1\n255\nabc')
    print('all passed' if not bad else f'{bad} failed'); return bool(bad)

if __name__ == '__main__': sys.exit(test() if sys.argv[1:] == ['test'] else main(sys.argv[1:]))
