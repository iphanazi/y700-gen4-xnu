// SPDX-License-Identifier: BSD-2-Clause-Patent
// Portable virtual HID mouse for Y700Usb (y700-usb-input=1, task K5g): the `m` console command parser, the 7-byte report
// layout and descriptor, and the tablet-side coalescer. Zero kernel headers: compiled into both the Y700Usb kext
// (UsbInput.cpp) and the host unit tests (tests/usb_mouse_host.cpp).
//
// Command (one line, printable ASCII, fields separated by one or more spaces):
//   m <dx> <dy> <buttons> [<wheel> [<hwheel>]]
//     dx, dy    relative motion, decimal, -32767..32767 (positive: right, down)
//     buttons   decimal 0..31, the CURRENT state of buttons 1..5 (bit0 left, bit1 right, bit2 middle, bit3 back, bit4 forward);
//               it is a state, not an edge, so a lost line can never leave a button stuck once the next line arrives
//     wheel     vertical wheel detents, -127..127 (positive: away from the user, evdev REL_WHEEL), default 0
//     hwheel    horizontal wheel detents, -127..127 (positive: right, evdev REL_HWHEEL; HID AC Pan), default 0
//   Success is silent (no reply), so hundreds of lines per second produce no console TX.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace y700usb {

constexpr uint32_t kUsbMouseVendorId  = 0x1af4U;  // 6900, as the keyboard
constexpr uint32_t kUsbMouseProductId = 0x5056U;  // 20566 (keyboard is 0x5055)
constexpr unsigned kMouseReportBytes  = 7U;       // [buttons, dx lo, dx hi, dy lo, dy hi, wheel, hwheel]
constexpr int32_t  kMouseMaxXY        = 32767;
constexpr int32_t  kMouseMaxWheel     = 127;
constexpr uint8_t  kMouseButtonMask   = 0x1fU;
constexpr unsigned kMouseMinGapMs     = 4U;       // at most one report per 4 ms (250 Hz); motion arriving meanwhile is merged
constexpr unsigned kMouseQueueSlots   = 32U;      // distinct button states waiting (motion with the same buttons is merged)
constexpr int32_t  kMouseAccumXY      = 4 * kMouseMaxXY;     // saturation bounds of merged deltas: a frame never needs more
constexpr int32_t  kMouseAccumWheel   = 4 * kMouseMaxWheel;  // than 4 reports (motion beyond that in 4 ms is not real)

// Boot-protocol-compatible relative mouse with 16-bit X/Y, wheel and AC Pan. No Report ID (a separate IOHIDDevice).
constexpr uint8_t kMouseDescriptor[] = {
    0x05, 0x01,        // Usage Page (Generic Desktop)
    0x09, 0x02,        // Usage (Mouse)
    0xa1, 0x01,        // Collection (Application)
    0x09, 0x01,        //   Usage (Pointer)
    0xa1, 0x00,        //   Collection (Physical)
    0x05, 0x09,        //     Usage Page (Button)
    0x19, 0x01,        //     Usage Minimum (1)
    0x29, 0x05,        //     Usage Maximum (5)
    0x15, 0x00,        //     Logical Minimum (0)
    0x25, 0x01,        //     Logical Maximum (1)
    0x95, 0x05,        //     Report Count (5)
    0x75, 0x01,        //     Report Size (1)
    0x81, 0x02,        //     Input (Data, Variable, Absolute): buttons 1..5
    0x95, 0x01,        //     Report Count (1)
    0x75, 0x03,        //     Report Size (3)
    0x81, 0x01,        //     Input (Constant): padding
    0x05, 0x01,        //     Usage Page (Generic Desktop)
    0x09, 0x30,        //     Usage (X)
    0x09, 0x31,        //     Usage (Y)
    0x16, 0x01, 0x80,  //     Logical Minimum (-32767)
    0x26, 0xff, 0x7f,  //     Logical Maximum (32767)
    0x75, 0x10,        //     Report Size (16)
    0x95, 0x02,        //     Report Count (2)
    0x81, 0x06,        //     Input (Data, Variable, Relative): X, Y
    0x09, 0x38,        //     Usage (Wheel)
    0x15, 0x81,        //     Logical Minimum (-127)
    0x25, 0x7f,        //     Logical Maximum (127)
    0x75, 0x08,        //     Report Size (8)
    0x95, 0x01,        //     Report Count (1)
    0x81, 0x06,        //     Input (Data, Variable, Relative): wheel
    0x05, 0x0c,        //     Usage Page (Consumer)
    0x0a, 0x38, 0x02,  //     Usage (AC Pan)
    0x15, 0x81,        //     Logical Minimum (-127)
    0x25, 0x7f,        //     Logical Maximum (127)
    0x75, 0x08,        //     Report Size (8)
    0x95, 0x01,        //     Report Count (1)
    0x81, 0x06,        //     Input (Data, Variable, Relative): horizontal wheel
    0xc0,              //   End Collection
    0xc0,              // End Collection
};

struct MouseReport {
  uint8_t bytes[kMouseReportBytes];
};

struct MouseCmd {
  int32_t dx      = 0;
  int32_t dy      = 0;
  int32_t wheel   = 0;
  int32_t hwheel  = 0;
  uint8_t buttons = 0;
};

// A run of motion with one button state: the buttons are reported with (not after) the motion.
struct MouseFrame {
  int32_t dx      = 0;
  int32_t dy      = 0;
  int32_t wheel   = 0;
  int32_t hwheel  = 0;
  uint8_t buttons = 0;
};

enum class MouseParse : uint8_t { NotMouse = 0, Ok, Error };

inline MouseReport makeMouseAllUpReport()
{
  return MouseReport{};
}

namespace mousedetail {

inline int32_t satAdd(int32_t a, int32_t b, int32_t lim)
{
  const int64_t s = int64_t(a) + int64_t(b);
  if (s > lim) return lim;
  if (s < -lim) return -lim;
  return int32_t(s);
}

inline int32_t clampTo(int32_t v, int32_t lim)
{
  return v > lim ? lim : (v < -lim ? -lim : v);
}

// Strict decimal: optional '-', 1..6 digits, value within [-lim, lim]. No '+', no hex, no spaces inside.
inline bool parseInt(const char *s, size_t len, int32_t lim, int32_t *out)
{
  if (len == 0) return false;
  size_t i = 0;
  bool neg = false;
  if (s[0] == '-') {
    neg = true;
    i = 1;
  }
  if (i >= len || len - i > 6U) return false;
  int32_t v = 0;
  for (; i < len; ++i) {
    if (s[i] < '0' || s[i] > '9') return false;
    v = v * 10 + int32_t(s[i] - '0');
  }
  if (v > lim) return false;
  *out = neg ? -v : v;
  return true;
}

}  // namespace mousedetail

// True when the first token (after leading spaces/tabs) is exactly `m` (case-insensitive).
inline bool isMouseVerb(const char *line, size_t len)
{
  if (!line || len == 0) return false;
  size_t pos = 0;
  while (pos < len && (line[pos] == ' ' || line[pos] == '\t')) ++pos;
  if (pos >= len || (line[pos] != 'm' && line[pos] != 'M')) return false;
  return pos + 1U == len || line[pos + 1U] == ' ' || line[pos + 1U] == '\t';
}

// Parse `m <dx> <dy> <buttons> [<wheel> [<hwheel>]]`. On Error, `*err` names the problem (never echoes input).
inline MouseParse parseMouseCommand(const char *line, size_t len, MouseCmd &out, const char **err)
{
  if (err) *err = nullptr;
  out = MouseCmd{};
  if (!isMouseVerb(line, len)) return MouseParse::NotMouse;
  auto fail = [&](const char *m) {
    if (err) *err = m;
    out = MouseCmd{};
    return MouseParse::Error;
  };
  if (len > 255U) return fail("line too long (max 255 bytes)");
  for (size_t i = 0; i < len; ++i) {
    const uint8_t b = uint8_t(line[i]);
    if (b < 0x20U || b > 0x7eU) return fail("invalid character (printable ASCII 0x20..0x7e only)");
  }
  size_t p = 0;
  while (p < len && line[p] == ' ') ++p;
  ++p;  // the verb
  const char *tok[6];
  size_t tokLen[6];
  unsigned n = 0;
  while (p < len) {
    while (p < len && line[p] == ' ') ++p;
    if (p >= len) break;
    const size_t s = p;
    while (p < len && line[p] != ' ') ++p;
    if (n >= 5U) return fail("too many fields (usage: m dx dy buttons [wheel [hwheel]])");
    tok[n] = line + s;
    tokLen[n] = p - s;
    ++n;
  }
  if (n < 3U) return fail("missing fields (usage: m dx dy buttons [wheel [hwheel]])");
  int32_t v[5] = {0, 0, 0, 0, 0};
  const int32_t lim[5] = {kMouseMaxXY, kMouseMaxXY, int32_t(kMouseButtonMask), kMouseMaxWheel, kMouseMaxWheel};
  for (unsigned i = 0; i < n; ++i) {
    if (!mousedetail::parseInt(tok[i], tokLen[i], lim[i], &v[i])) {
      return fail(i < 2U ? "bad dx/dy (decimal -32767..32767)"
                         : (i == 2U ? "bad buttons (decimal 0..31)" : "bad wheel (decimal -127..127)"));
    }
  }
  if (v[2] < 0) return fail("bad buttons (decimal 0..31)");
  out.dx = v[0];
  out.dy = v[1];
  out.buttons = uint8_t(v[2]);
  out.wheel = v[3];
  out.hwheel = v[4];
  return MouseParse::Ok;
}

// Tablet-side coalescer. Lines with the same button state as the newest waiting frame are summed into it, so a burst of
// moves becomes one report per kMouseMinGapMs. A button change starts a new frame so presses and releases keep their
// order. If the queue is full, the newest frame takes the new buttons and the motion (an intermediate state can be lost,
// the final button state never is). `sentButtons` is the state the HID device last reported.
struct MouseCoalescer {
  MouseFrame q[kMouseQueueSlots] = {};
  unsigned   head        = 0;
  unsigned   count       = 0;
  uint8_t    sentButtons = 0;
  uint32_t   merged      = 0;
  uint32_t   overflowed  = 0;

  void clear()
  {
    head = count = 0;
  }

  void push(const MouseCmd &c)
  {
    const uint8_t b = uint8_t(c.buttons & kMouseButtonMask);
    const bool motion = c.dx || c.dy || c.wheel || c.hwheel;
    if (count == 0U && b == sentButtons && !motion) return;  // nothing to report
    if (count > 0U) {
      MouseFrame &t = q[(head + count - 1U) % kMouseQueueSlots];
      if (t.buttons == b || count == kMouseQueueSlots) {
        if (t.buttons != b) {
          ++overflowed;
          t.buttons = b;
        } else {
          ++merged;
        }
        t.dx = mousedetail::satAdd(t.dx, c.dx, kMouseAccumXY);
        t.dy = mousedetail::satAdd(t.dy, c.dy, kMouseAccumXY);
        t.wheel = mousedetail::satAdd(t.wheel, c.wheel, kMouseAccumWheel);
        t.hwheel = mousedetail::satAdd(t.hwheel, c.hwheel, kMouseAccumWheel);
        return;
      }
    }
    MouseFrame &f = q[(head + count) % kMouseQueueSlots];
    f.dx = c.dx;
    f.dy = c.dy;
    f.wheel = c.wheel;
    f.hwheel = c.hwheel;
    f.buttons = b;
    ++count;
  }

  bool pop(MouseFrame &out)
  {
    if (count == 0U) return false;
    out = q[head];
    head = (head + 1U) % kMouseQueueSlots;
    --count;
    sentButtons = out.buttons;
    return true;
  }
};

inline void putLe16(uint8_t *p, int32_t v)
{
  const uint16_t u = uint16_t(int16_t(v));
  p[0] = uint8_t(u & 0xffU);
  p[1] = uint8_t(u >> 8);
}

// Take the next report's worth out of `f` (each axis clamped to the report's range). Returns true while `f` still has
// motion left for another report. The first report of a frame is always produced, even with no motion (button change).
inline bool takeMouseReport(MouseFrame &f, MouseReport &r)
{
  const int32_t dx = mousedetail::clampTo(f.dx, kMouseMaxXY);
  const int32_t dy = mousedetail::clampTo(f.dy, kMouseMaxXY);
  const int32_t w  = mousedetail::clampTo(f.wheel, kMouseMaxWheel);
  const int32_t hw = mousedetail::clampTo(f.hwheel, kMouseMaxWheel);
  f.dx -= dx;
  f.dy -= dy;
  f.wheel -= w;
  f.hwheel -= hw;
  r.bytes[0] = uint8_t(f.buttons & kMouseButtonMask);
  putLe16(r.bytes + 1, dx);
  putLe16(r.bytes + 3, dy);
  r.bytes[5] = uint8_t(int8_t(w));
  r.bytes[6] = uint8_t(int8_t(hw));
  return f.dx || f.dy || f.wheel || f.hwheel;
}

// Next send deadline for the pacing gap: the first report goes out at once; later ones no sooner than lastSend + gap.
inline bool mouseGapElapsed(uint64_t now, uint64_t lastSend, uint64_t gap, bool everSent)
{
  if (!everSent) return true;
  if (now < lastSend) return true;  // clock oddity: do not stall
  return now - lastSend >= gap;
}

// A worst-case frame (saturated on every axis) needs this many reports; the worker sends them back to back.
constexpr unsigned kMouseMaxReportsPerFrame = 4U;
static_assert(kMouseAccumXY / kMouseMaxXY <= int32_t(kMouseMaxReportsPerFrame) &&
              kMouseAccumWheel / kMouseMaxWheel <= int32_t(kMouseMaxReportsPerFrame), "frame report bound");

}  // namespace y700usb
