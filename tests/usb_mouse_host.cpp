// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for the Y700Usb virtual mouse (K5g): `m` parser hardening, descriptor layout, report packing,
// tablet-side coalescing, pacing gap and console routing of the `m` verb.
#undef NDEBUG
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../drivers/Y700Usb/UsbInputMouse.h"
#include "../drivers/Y700Usb/UsbInputParser.h"

using namespace y700usb;

static MouseParse parse(const char *s, MouseCmd &c, const char **err = nullptr)
{
  const char *e = nullptr;
  const MouseParse r = parseMouseCommand(s, strlen(s), c, &e);
  if (err) *err = e;
  if (r == MouseParse::Error) assert(e != nullptr);
  return r;
}

static int16_t le16(const uint8_t *p) { return int16_t(uint16_t(p[0] | (p[1] << 8))); }

static unsigned descriptorInputBits(const uint8_t *d, size_t n)
{
  // Minimal HID item walker: sum Report Size * Report Count over Input items (no Report ID expected).
  unsigned size = 0, count = 0, bits = 0;
  for (size_t i = 0; i < n;) {
    const uint8_t pfx = d[i];
    const unsigned len = (pfx & 3U) == 3U ? 4U : (pfx & 3U);
    uint32_t v = 0;
    for (unsigned k = 0; k < len; ++k) v |= uint32_t(d[i + 1 + k]) << (8 * k);
    const uint8_t tag = pfx & 0xfcU;
    assert(tag != 0x84U);  // no Report ID
    if (tag == 0x74U) size = v;
    if (tag == 0x94U) count = v;
    if (tag == 0x80U) bits += size * count;
    i += 1 + len;
  }
  return bits;
}

int main()
{
  MouseCmd c;
  const char *err = nullptr;

  // 1. Descriptor: 7-byte input report, balanced collections, mouse usage, AC Pan present
  {
    assert(descriptorInputBits(kMouseDescriptor, sizeof kMouseDescriptor) == kMouseReportBytes * 8U);
    assert(kMouseDescriptor[0] == 0x05 && kMouseDescriptor[1] == 0x01 && kMouseDescriptor[2] == 0x09 && kMouseDescriptor[3] == 0x02);
    int depth = 0;
    for (size_t i = 0; i < sizeof kMouseDescriptor;) {
      const uint8_t pfx = kMouseDescriptor[i];
      if (pfx == 0xa1) ++depth;
      if (pfx == 0xc0) --depth;
      assert(depth >= 0);
      i += 1 + ((pfx & 3U) == 3U ? 4U : (pfx & 3U));
    }
    assert(depth == 0);
    bool pan = false;
    for (size_t i = 0; i + 2 < sizeof kMouseDescriptor; ++i)
      if (kMouseDescriptor[i] == 0x0a && kMouseDescriptor[i + 1] == 0x38 && kMouseDescriptor[i + 2] == 0x02) pan = true;
    assert(pan);
    assert(kUsbMouseVendorId == 0x1af4U && kUsbMouseProductId == 0x5056U && kUsbMouseProductId != 0x5055U);
  }

  // 2. Valid commands, optional wheel fields, extra spaces, case of the verb
  {
    assert(parse("m 5 -3 0", c) == MouseParse::Ok && c.dx == 5 && c.dy == -3 && c.buttons == 0 && c.wheel == 0 && c.hwheel == 0);
    assert(parse("m 0 0 1 -2", c) == MouseParse::Ok && c.buttons == 1 && c.wheel == -2 && c.hwheel == 0);
    assert(parse("m -32767 32767 31 127 -127", c) == MouseParse::Ok && c.dx == -32767 && c.dy == 32767 &&
           c.buttons == 31 && c.wheel == 127 && c.hwheel == -127);
    assert(parse("  M   1   2   3  ", c) == MouseParse::Ok && c.dx == 1 && c.dy == 2 && c.buttons == 3);
    assert(parse("m 007 -0 0", c) == MouseParse::Ok && c.dx == 7 && c.dy == 0);
  }

  // 3. Hardening: range, junk, missing/extra fields, signs, hex, overlong, control bytes, NUL, UTF-8
  {
    const char *bad[] = {
        "m", "m ", "m 1", "m 1 2", "m 1 2 32", "m 1 2 -1", "m 32768 0 0", "m 0 -32768 0", "m 0 0 0 128", "m 0 0 0 0 -128",
        "m 0 0 0 0 0 0", "m +1 0 0", "m 0x10 0 0", "m 1a 0 0", "m - 0 0", "m -- 0 0", "m 1-2 0 0", "m 1,2 0", "m 1234567 0 0",
        "m 99999999999999999999 0 0", "m 1 2 3 4 5 6 7",
    };
    for (const char *s : bad) {
      if (parse(s, c, &err) != MouseParse::Error) {
        fprintf(stderr, "accepted bad line: '%s'\n", s);
        return 1;
      }
      assert(c.dx == 0 && c.dy == 0 && c.buttons == 0);  // nothing half-parsed leaks out
    }
    char tabbed[] = "m 1\t2 0";
    assert(parse(tabbed, c) == MouseParse::Error);
    char nul[] = "m 1 2 0";
    nul[3] = '\0';
    assert(parseMouseCommand(nul, 7, c, &err) == MouseParse::Error);
    const char utf8[] = "m 1 2 0 \xc3\xa9";
    assert(parse(utf8, c) == MouseParse::Error);
    char longLine[300];
    memset(longLine, ' ', sizeof longLine);
    longLine[0] = 'm';
    longLine[299] = '\0';
    assert(parse(longLine, c, &err) == MouseParse::Error && strstr(err, "too long"));
    // Not the mouse verb: left to the other parsers
    assert(parse("mouse 1 2 0", c) == MouseParse::NotMouse);
    assert(parse("move 1 2 0", c) == MouseParse::NotMouse);
    assert(parse("", c) == MouseParse::NotMouse);
    assert(parseMouseCommand(nullptr, 3, c, &err) == MouseParse::NotMouse);
  }

  // 4. Routing: `m` is a reserved input verb (never echoed by the generic console), `mouse`/`move` are not
  {
    assert(isReservedInputVerb("m 1 2 0", 7));
    assert(isReservedInputVerb("  M", 3));
    assert(!isReservedInputVerb("mouse", 5));
    assert(!isReservedInputVerb("move 1", 6));
    assert(isMouseVerb("m", 1) && isMouseVerb(" m 1", 4) && !isMouseVerb("mm", 2));
    // The keyboard parser leaves `m` alone, so it never becomes a keyboard job
    static ParsedInputCmd pk;
    parseInputCommand("m 1 2 0", 7, pk);
    assert(pk.kind == InputCmdKind::NotInput && pk.count == 0);
    // The CDC collector keeps `m` lines intact and flags control bytes
    CdcLineCollector col;
    const char *line = "m -4 7 1 0 0\r";
    bool ready = false;
    for (const char *p = line; *p; ++p) ready = col.feed(uint8_t(*p));
    assert(ready && !col.hasBadByte && !col.overflow && strcmp(col.buf, "m -4 7 1 0 0") == 0);
    col.reset();
    const uint8_t withBs[] = {'m', ' ', '1', 0x7f, '2', ' ', '0', ' ', '0', '\n'};
    for (uint8_t b : withBs) ready = col.feed(b);
    assert(ready && col.hasBadByte);  // no line editing inside input commands
  }

  // 5. Report packing: little-endian int16 X/Y, int8 wheels, 5 button bits only
  {
    MouseFrame f{};
    f.dx = -2;
    f.dy = 300;
    f.wheel = -1;
    f.hwheel = 2;
    f.buttons = 0x15;
    MouseReport r{};
    assert(!takeMouseReport(f, r));
    assert(r.bytes[0] == 0x15 && le16(r.bytes + 1) == -2 && le16(r.bytes + 3) == 300 &&
           int8_t(r.bytes[5]) == -1 && int8_t(r.bytes[6]) == 2);
    MouseReport up = makeMouseAllUpReport();
    for (unsigned i = 0; i < kMouseReportBytes; ++i) assert(up.bytes[i] == 0);
  }

  // 6. Large frames split into at most kMouseMaxReportsPerFrame reports and keep the exact sum
  {
    MouseFrame f{};
    f.dx = 70000;
    f.dy = -40000;
    f.wheel = 300;
    f.buttons = 1;
    int32_t sx = 0, sy = 0, sw = 0;
    unsigned n = 0;
    bool more = true;
    while (more) {
      MouseReport r{};
      more = takeMouseReport(f, r);
      assert(r.bytes[0] == 1);
      sx += le16(r.bytes + 1);
      sy += le16(r.bytes + 3);
      sw += int8_t(r.bytes[5]);
      ++n;
    }
    assert(sx == 70000 && sy == -40000 && sw == 300 && n == 3 && n <= kMouseMaxReportsPerFrame);
    // A button-only frame still produces exactly one report
    MouseFrame b{};
    b.buttons = 2;
    MouseReport r{};
    assert(!takeMouseReport(b, r) && r.bytes[0] == 2 && le16(r.bytes + 1) == 0);
  }

  // 7. Coalescing: a burst of 200 moves with the same buttons becomes one frame with the summed motion
  {
    static MouseCoalescer q;
    q = MouseCoalescer{};
    for (int i = 0; i < 200; ++i) {
      MouseCmd m;
      m.dx = 3;
      m.dy = -1;
      m.wheel = (i % 50 == 0) ? 1 : 0;
      q.push(m);
    }
    assert(q.count == 1 && q.merged == 199);
    MouseFrame f{};
    assert(q.pop(f) && f.dx == 600 && f.dy == -200 && f.wheel == 4 && f.buttons == 0 && q.count == 0);
    // An idle line with unchanged buttons queues nothing
    q.push(MouseCmd{});
    assert(q.count == 0);
  }

  // 8. Button order is kept: press, drag, release, move -> 3 frames in order; release never lost
  {
    static MouseCoalescer q;
    q = MouseCoalescer{};
    MouseCmd m;
    m.buttons = 1;
    q.push(m);                       // press
    m.dx = 5; q.push(m); q.push(m);  // drag (merged into the press frame)
    m.dx = 0; m.buttons = 0; q.push(m);  // release
    m.dx = 2; q.push(m);             // move after release (merged into the release frame)
    assert(q.count == 2);
    MouseFrame f{};
    assert(q.pop(f) && f.buttons == 1 && f.dx == 10 && q.sentButtons == 1);
    assert(q.pop(f) && f.buttons == 0 && f.dx == 2 && q.sentButtons == 0);
    // Click with no motion: two frames (down, up)
    m = MouseCmd{};
    m.buttons = 4; q.push(m);
    m.buttons = 0; q.push(m);
    assert(q.count == 2);
    assert(q.pop(f) && f.buttons == 4);
    assert(q.pop(f) && f.buttons == 0);
  }

  // 9. Queue full (HID stalled): the newest frame takes the final buttons; final state is never lost
  {
    static MouseCoalescer q;
    q = MouseCoalescer{};
    MouseCmd m;
    for (unsigned i = 0; i < kMouseQueueSlots + 10U; ++i) {
      m.buttons = uint8_t(i & 1U ? 0 : 1);
      m.dx = 1;
      q.push(m);
    }
    assert(q.count == kMouseQueueSlots && q.overflowed == 10U);
    MouseFrame f{};
    uint8_t last = 0xff;
    int32_t total = 0;
    while (q.pop(f)) {
      last = f.buttons;
      total += f.dx;
    }
    assert(last == uint8_t(((kMouseQueueSlots + 9U) & 1U) ? 0 : 1));
    assert(total == int32_t(kMouseQueueSlots + 10U));
  }

  // 10. Saturation: merged deltas stop at the accumulation bounds (no int32 overflow, at most 4 reports)
  {
    static MouseCoalescer q;
    q = MouseCoalescer{};
    MouseCmd m;
    m.dx = 32767;
    m.dy = -32767;
    m.wheel = 127;
    m.hwheel = -127;
    for (int i = 0; i < 100000; ++i) q.push(m);
    MouseFrame f{};
    assert(q.pop(f) && f.dx == kMouseAccumXY && f.dy == -kMouseAccumXY && f.wheel == kMouseAccumWheel && f.hwheel == -kMouseAccumWheel);
    unsigned n = 0;
    bool more = true;
    while (more) {
      MouseReport r{};
      more = takeMouseReport(f, r);
      ++n;
    }
    assert(n == kMouseMaxReportsPerFrame);
  }

  // 11. Clear (disconnect/release) drops waiting frames; with sentButtons forced to 0 a held button is re-sent
  {
    static MouseCoalescer q;
    q = MouseCoalescer{};
    MouseCmd m;
    m.buttons = 1;
    q.push(m);
    MouseFrame f{};
    assert(q.pop(f) && q.sentButtons == 1);
    m.dx = 4;
    q.push(m);
    q.clear();
    q.sentButtons = 0;  // what requestMouseRelease() does before the all-up report
    assert(q.count == 0);
    m.dx = 0;
    q.push(m);          // the host still holds button 1: must be queued again, not dropped as a no-op
    assert(q.count == 1);
  }

  // 12. Pacing gap: the first report is immediate, later ones wait kMouseMinGapMs, clock oddities never stall
  {
    const uint64_t gap = kMouseMinGapMs * 1000000ULL;
    assert(kMouseMinGapMs <= 8U && kMouseMinGapMs != kInterReportMs);
    assert(mouseGapElapsed(5, 0, gap, false));
    assert(!mouseGapElapsed(1000 + gap - 1, 1000, gap, true));
    assert(mouseGapElapsed(1000 + gap, 1000, gap, true));
    assert(mouseGapElapsed(10, 1000, gap, true));
  }

  printf("ok   tests/usb_mouse_host.cpp: all 12 USB mouse parser, descriptor, packing, coalescing and pacing tests passed\n");
  return 0;
}
