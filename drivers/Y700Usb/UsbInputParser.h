// SPDX-License-Identifier: BSD-2-Clause-Patent
// Portable USB CDC keyboard command parser & US QWERTY HID boot keyboard report
// sequence generator for Y700Usb (y700-usb-input=1).
//
// Ported in design from:
//   - onepluspad-2pro-macos@403128f:drivers/soc/usb/PianoDwc3/HidInput.h
//   - onepluspad-2pro-macos@403128f:drivers/board/erhai/keyboard/HidReports.h
//   - UniXNU-native:tooling/native/piano-input.py (US QWERTY usage table & press/release order)
//
// Zero kernel headers: compiled directly into both Y700Usb kext and host unit tests.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace y700usb {

constexpr size_t   kMaxCmdLineBytes  = 255U;   // maximum accepted input line length (excluding CR/LF)
constexpr size_t   kMaxTypeChars     = 128U;   // maximum characters per single `type <text>` command
constexpr uint8_t  kReportIdKeyboard = 0x05U;  // Report ID 5 (matches Ref A PianoUsbHID / HidReports.h)
constexpr uint8_t  kReportIdConsumer = 0x06U;  // Report ID 6 (Consumer Control, matches Ref A HidReports.h)
constexpr unsigned kBootReportBytes  = 9U;     // 9-byte keyboard input report: [0x05, mods, 0, k0..k5]
constexpr unsigned kInterReportMs    = 20U;    // 20 ms spacing within and across normal jobs (matches Ref A RTT+delay)
constexpr unsigned kMaxReportsPerCmd = kMaxTypeChars * 4U;  // worst-case 128 shifted chars = 512 reports

// Exact proven HID Report Descriptor ported from:
//   - onepluspad-2pro-macos@403128f:drivers/board/erhai/keyboard/HidReports.h (92 bytes)
//   - UniXNU-native:package/PianoKeyboard/HidDescriptors.h (used by PianoUsbHID on macOS 27.3)
// Report ID 5 (Keyboard): 9-byte input report [0x05, modifiers, reserved, key0..key5]
//                         + 1-byte LED output report (Report ID 5)
// Report ID 6 (Consumer): 5-byte input report [0x06, u0_lo, u0_hi, u1_lo, u1_hi] (two 16-bit usages)
constexpr uint8_t kBootKeyboardDescriptor[] = {
    0x05, 0x01,        // Usage Page (Generic Desktop)
    0x09, 0x06,        // Usage (Keyboard)
    0xa1, 0x01,        // Collection (Application)
    0x85, 0x05,        //   Report ID (5)
    0x05, 0x07,        //   Usage Page (Keyboard/Keypad)
    0x19, 0xe0,        //   Usage Minimum (Left Control, 0xe0)
    0x29, 0xe7,        //   Usage Maximum (Right GUI, 0xe7)
    0x15, 0x00,        //   Logical Minimum (0)
    0x25, 0x01,        //   Logical Maximum (1)
    0x75, 0x01,        //   Report Size (1)
    0x95, 0x08,        //   Report Count (8)
    0x81, 0x02,        //   Input (Data, Variable, Absolute): modifier bits
    0x75, 0x08,        //   Report Size (8)
    0x95, 0x01,        //   Report Count (1)
    0x81, 0x01,        //   Input (Constant): reserved byte
    0x05, 0x08,        //   Usage Page (LEDs)
    0x19, 0x01,        //   Usage Minimum (Num Lock)
    0x29, 0x05,        //   Usage Maximum (Kana)
    0x75, 0x01,        //   Report Size (1)
    0x95, 0x05,        //   Report Count (5)
    0x91, 0x02,        //   Output (Data, Variable, Absolute): LEDs
    0x75, 0x03,        //   Report Size (3)
    0x95, 0x01,        //   Report Count (1)
    0x91, 0x01,        //   Output (Constant): LED padding
    0x05, 0x07,        //   Usage Page (Keyboard/Keypad)
    0x19, 0x00,        //   Usage Minimum (0)
    0x2a, 0xff, 0x00,  //   Usage Maximum (255)
    0x15, 0x00,        //   Logical Minimum (0)
    0x26, 0xff, 0x00,  //   Logical Maximum (255)
    0x75, 0x08,        //   Report Size (8)
    0x95, 0x06,        //   Report Count (6)
    0x81, 0x00,        //   Input (Data, Array): 6-key rollover array
    0xc0,              // End Collection
    0x05, 0x0c,        // Usage Page (Consumer)
    0x09, 0x01,        // Usage (Consumer Control)
    0xa1, 0x01,        // Collection (Application)
    0x85, 0x06,        //   Report ID (6)
    0x19, 0x00,        //   Usage Minimum (0)
    0x2a, 0xff, 0x03,  //   Usage Maximum (0x3ff)
    0x15, 0x00,        //   Logical Minimum (0)
    0x26, 0xff, 0x03,  //   Logical Maximum (0x3ff)
    0x75, 0x10,        //   Report Size (16)
    0x95, 0x02,        //   Report Count (2)
    0x81, 0x00,        //   Input (Data, Array)
    0xc0,              // End Collection
};

constexpr uint8_t kModLCtrl  = 0x01U;
constexpr uint8_t kModLShift = 0x02U;
constexpr uint8_t kModLAlt   = 0x04U;
constexpr uint8_t kModLGui   = 0x08U;
constexpr uint8_t kModRCtrl  = 0x10U;
constexpr uint8_t kModRShift = 0x20U;
constexpr uint8_t kModRAlt   = 0x40U;
constexpr uint8_t kModRGui   = 0x80U;

struct BootKeyboardReport {
  uint8_t bytes[kBootReportBytes];
};

inline BootKeyboardReport makeAllUpReport()
{
  BootKeyboardReport r{};
  r.bytes[0] = kReportIdKeyboard;
  return r;
}

enum class InputCmdKind : uint8_t {
  NotInput = 0,  // not a USB input command (let Y700Usb handle help/status/etc.)
  Type,
  Key,
  Release,
  Status,
  Error,
};

struct ParsedInputCmd {
  InputCmdKind       kind  = InputCmdKind::NotInput;
  const char        *error = nullptr;
  unsigned           count = 0;  // number of HID reports in `reports[0..count-1]`
  BootKeyboardReport reports[kMaxReportsPerCmd] = {};
};

namespace detail {

inline bool isPrintableAscii(uint8_t b) { return b >= 0x20U && b <= 0x7eU; }

inline char toLowerAscii(char c)
{
  return (c >= 'A' && c <= 'Z') ? char(c - 'A' + 'a') : c;
}

inline bool tokenEqLower(const char *s, size_t len, const char *lit)
{
  size_t i = 0;
  for (; i < len && lit[i] != '\0'; ++i) {
    if (toLowerAscii(s[i]) != lit[i]) return false;
  }
  return i == len && lit[i] == '\0';
}

inline bool pushReport(ParsedInputCmd &out, uint8_t mods, uint8_t usage)
{
  if (out.count >= kMaxReportsPerCmd) return false;
  BootKeyboardReport &r = out.reports[out.count++];
  r.bytes[0] = kReportIdKeyboard;
  r.bytes[1] = mods;
  r.bytes[2] = 0;
  r.bytes[3] = usage;
  r.bytes[4] = 0;
  r.bytes[5] = 0;
  r.bytes[6] = 0;
  r.bytes[7] = 0;
  r.bytes[8] = 0;
  return true;
}

// Emit a complete paired press+release sequence that always ends with all keys/modifiers released.
// Matches UniXNU-native piano-input.py: modifiers down -> modifiers+key -> modifiers -> all up.
inline bool pushKeyPress(ParsedInputCmd &out, uint8_t mods, uint8_t usage)
{
  if (mods && usage) {
    return pushReport(out, mods, 0) &&
           pushReport(out, mods, usage) &&
           pushReport(out, mods, 0) &&
           pushReport(out, 0, 0);
  }
  if (usage) {
    return pushReport(out, 0, usage) &&
           pushReport(out, 0, 0);
  }
  if (mods) {
    return pushReport(out, mods, 0) &&
           pushReport(out, 0, 0);
  }
  return false;
}

// Map printable US ASCII (0x20..0x7e) to USB HID Usage Page 0x07 code + Shift flag.
inline bool lookupUsAscii(uint8_t ch, uint8_t *outUsage, bool *outShift)
{
  if (ch >= 'a' && ch <= 'z') { *outUsage = uint8_t(0x04U + (ch - 'a')); *outShift = false; return true; }
  if (ch >= 'A' && ch <= 'Z') { *outUsage = uint8_t(0x04U + (ch - 'A')); *outShift = true;  return true; }
  if (ch >= '1' && ch <= '9') { *outUsage = uint8_t(0x1eU + (ch - '1')); *outShift = false; return true; }
  if (ch == '0')              { *outUsage = 0x27U; *outShift = false; return true; }

  static constexpr char kShiftDigits[10] = {'!', '@', '#', '$', '%', '^', '&', '*', '(', ')'};
  for (unsigned i = 0; i < 10U; ++i) {
    if (ch == uint8_t(kShiftDigits[i])) {
      *outUsage = uint8_t(0x1eU + i);
      *outShift = true;
      return true;
    }
  }

  switch (ch) {
  case ' ':  *outUsage = 0x2cU; *outShift = false; return true;
  case '-':  *outUsage = 0x2dU; *outShift = false; return true;
  case '_':  *outUsage = 0x2dU; *outShift = true;  return true;
  case '=':  *outUsage = 0x2eU; *outShift = false; return true;
  case '+':  *outUsage = 0x2eU; *outShift = true;  return true;
  case '[':  *outUsage = 0x2fU; *outShift = false; return true;
  case '{':  *outUsage = 0x2fU; *outShift = true;  return true;
  case ']':  *outUsage = 0x30U; *outShift = false; return true;
  case '}':  *outUsage = 0x30U; *outShift = true;  return true;
  case '\\': *outUsage = 0x31U; *outShift = false; return true;
  case '|':  *outUsage = 0x31U; *outShift = true;  return true;
  case ';':  *outUsage = 0x33U; *outShift = false; return true;
  case ':':  *outUsage = 0x33U; *outShift = true;  return true;
  case '\'': *outUsage = 0x34U; *outShift = false; return true;
  case '"':  *outUsage = 0x34U; *outShift = true;  return true;
  case '`':  *outUsage = 0x35U; *outShift = false; return true;
  case '~':  *outUsage = 0x35U; *outShift = true;  return true;
  case ',':  *outUsage = 0x36U; *outShift = false; return true;
  case '<':  *outUsage = 0x36U; *outShift = true;  return true;
  case '.':  *outUsage = 0x37U; *outShift = false; return true;
  case '>':  *outUsage = 0x37U; *outShift = true;  return true;
  case '/':  *outUsage = 0x38U; *outShift = false; return true;
  case '?':  *outUsage = 0x38U; *outShift = true;  return true;
  default:   return false;
  }
}

inline uint8_t lookupModifier(const char *s, size_t len)
{
  if (tokenEqLower(s, len, "ctrl") || tokenEqLower(s, len, "control")) return kModLCtrl;
  if (tokenEqLower(s, len, "shift")) return kModLShift;
  if (tokenEqLower(s, len, "alt") || tokenEqLower(s, len, "opt") || tokenEqLower(s, len, "option")) return kModLAlt;
  if (tokenEqLower(s, len, "cmd") || tokenEqLower(s, len, "command") || tokenEqLower(s, len, "gui") || tokenEqLower(s, len, "meta")) return kModLGui;
  if (tokenEqLower(s, len, "rctrl")) return kModRCtrl;
  if (tokenEqLower(s, len, "rshift")) return kModRShift;
  if (tokenEqLower(s, len, "ralt") || tokenEqLower(s, len, "ropt") || tokenEqLower(s, len, "roption")) return kModRAlt;
  if (tokenEqLower(s, len, "rcmd") || tokenEqLower(s, len, "rcommand") || tokenEqLower(s, len, "rgui")) return kModRGui;
  return 0;
}

inline uint8_t lookupSpecialKey(const char *s, size_t len)
{
  if (tokenEqLower(s, len, "return") || tokenEqLower(s, len, "enter")) return 0x28U;
  if (tokenEqLower(s, len, "esc") || tokenEqLower(s, len, "escape")) return 0x29U;
  if (tokenEqLower(s, len, "backspace") || tokenEqLower(s, len, "delete") || tokenEqLower(s, len, "bs")) return 0x2aU;
  if (tokenEqLower(s, len, "tab")) return 0x2bU;
  if (tokenEqLower(s, len, "space")) return 0x2cU;
  if (tokenEqLower(s, len, "minus")) return 0x2dU;
  if (tokenEqLower(s, len, "equal")) return 0x2eU;
  if (tokenEqLower(s, len, "lbracket")) return 0x2fU;
  if (tokenEqLower(s, len, "rbracket")) return 0x30U;
  if (tokenEqLower(s, len, "backslash")) return 0x31U;
  if (tokenEqLower(s, len, "semicolon")) return 0x33U;
  if (tokenEqLower(s, len, "quote")) return 0x34U;
  if (tokenEqLower(s, len, "grave")) return 0x35U;
  if (tokenEqLower(s, len, "comma")) return 0x36U;
  if (tokenEqLower(s, len, "period")) return 0x37U;
  if (tokenEqLower(s, len, "slash")) return 0x38U;
  if (tokenEqLower(s, len, "capslock")) return 0x39U;
  if (tokenEqLower(s, len, "insert")) return 0x49U;
  if (tokenEqLower(s, len, "home")) return 0x4aU;
  if (tokenEqLower(s, len, "pageup")) return 0x4bU;
  if (tokenEqLower(s, len, "forwarddelete") || tokenEqLower(s, len, "del") || tokenEqLower(s, len, "fwddelete")) return 0x4cU;
  if (tokenEqLower(s, len, "end")) return 0x4dU;
  if (tokenEqLower(s, len, "pagedown")) return 0x4eU;
  if (tokenEqLower(s, len, "right")) return 0x4fU;
  if (tokenEqLower(s, len, "left")) return 0x50U;
  if (tokenEqLower(s, len, "down")) return 0x51U;
  if (tokenEqLower(s, len, "up")) return 0x52U;
  // Function keys f1..f12 (0x3a..0x45)
  if ((len == 2U || len == 3U) && toLowerAscii(s[0]) == 'f') {
    unsigned num = 0;
    for (size_t i = 1; i < len; ++i) {
      if (s[i] < '0' || s[i] > '9') return 0;
      num = num * 10U + unsigned(s[i] - '0');
    }
    if (num >= 1U && num <= 12U) return uint8_t(0x3aU + (num - 1U));
  }
  return 0;
}

}  // namespace detail

// True if the trimmed first token of `line` (ignoring leading spaces/tabs, case-insensitive)
// is one of the reserved USB input verbs: type, key, release, input-status, m (mouse).
inline bool isReservedInputVerb(const char *line, size_t len)
{
  if (!line || len == 0) return false;
  size_t pos = 0;
  while (pos < len && (line[pos] == ' ' || line[pos] == '\t')) ++pos;
  if (pos >= len) return false;
  size_t verbEnd = pos;
  while (verbEnd < len && line[verbEnd] != ' ' && line[verbEnd] != '\t') ++verbEnd;
  const char *verb = line + pos;
  const size_t verbLen = verbEnd - pos;
  return detail::tokenEqLower(verb, verbLen, "type") ||
         detail::tokenEqLower(verb, verbLen, "key") ||
         detail::tokenEqLower(verb, verbLen, "release") ||
         detail::tokenEqLower(verb, verbLen, "input-status") ||
         detail::tokenEqLower(verb, verbLen, "m");  // K5g virtual mouse (UsbInputMouse.h)
}

// Portable CDC console line accumulator shared between Y700Usb and host unit tests.
// Enforces a strict 255-byte raw pre-newline cap and disables Backspace/DEL line editing once
// the line begins with any reserved USB input verb (case-insensitive, ignoring leading spaces/tabs),
// so control/DEL/NUL/UTF-8 bytes inside `type`/`key`/`release`/`input-status` are always rejected.
struct CdcLineCollector {
  char   buf[kMaxCmdLineBytes + 1U] = {};
  size_t len        = 0;
  size_t rawBytes   = 0;
  bool   overflow   = false;
  bool   hasBadByte = false;

  void reset()
  {
    // Explicitly scrub the buffer so an unfinished `type <password>` never lingers across
    // start/stop, DTR transitions, or gadget rebind.
    volatile char *p = buf;
    for (size_t i = 0; i < sizeof buf; ++i) p[i] = '\0';
    len        = 0;
    rawBytes   = 0;
    overflow   = false;
    hasBadByte = false;
  }

  bool isInputCommandPrefix() const
  {
    return isReservedInputVerb(buf, len);
  }

  // Feed one raw byte from CDC bulk OUT. Returns true on CR or LF (line ready).
  bool feed(uint8_t b)
  {
    if (b == '\r' || b == '\n') {
      buf[len] = '\0';
      return true;
    }
    ++rawBytes;
    if (rawBytes > kMaxCmdLineBytes) {
      overflow = true;
      return false;
    }
    if (overflow) return false;
    if ((b == 0x7fu || b == 0x08u) && !isInputCommandPrefix()) {
      if (len > 0) --len;
      return false;
    }
    if (!detail::isPrintableAscii(b)) {
      hasBadByte = true;
      // Preserve whitespace token separation (e.g. `type\tsecret`) so reserved input verbs
      // stay recognizable and are never misrouted to generic console handlers.
      if (b == '\t' && len < kMaxCmdLineBytes) {
        buf[len++] = '\t';
      }
      return false;
    }
    if (len < kMaxCmdLineBytes) {
      buf[len++] = char(b);
    } else {
      overflow = true;
    }
    return false;
  }
};

// Parse one raw line (without CR/LF) into a USB input command and HID report sequence.
// Returns kind == InputCmdKind::NotInput if the verb is not one of:
//   type <text> | key <spec> | release | input-status
inline void parseInputCommand(const char *line, size_t len, ParsedInputCmd &out)
{
  out.kind  = InputCmdKind::NotInput;
  out.error = nullptr;
  out.count = 0;

  if (!line || len == 0) return;

  // Skip leading spaces/tabs to identify reserved input verbs first; any tab is then rejected
  // below by the strict printable-ASCII check so `\ttype secret` can never fall through to echo.
  size_t pos = 0;
  while (pos < len && (line[pos] == ' ' || line[pos] == '\t')) ++pos;
  if (pos >= len) return;

  size_t verbEnd = pos;
  while (verbEnd < len && line[verbEnd] != ' ' && line[verbEnd] != '\t') ++verbEnd;
  const char *verb = line + pos;
  const size_t verbLen = verbEnd - pos;

  const bool isType   = detail::tokenEqLower(verb, verbLen, "type");
  const bool isKey    = detail::tokenEqLower(verb, verbLen, "key");
  const bool isRel    = detail::tokenEqLower(verb, verbLen, "release");
  const bool isStatus = detail::tokenEqLower(verb, verbLen, "input-status");
  if (!isType && !isKey && !isRel && !isStatus) return;

  if (len > kMaxCmdLineBytes) {
    out.kind  = InputCmdKind::Error;
    out.error = "line too long (max 255 bytes)";
    return;
  }

  // Strictly validate printable ASCII across the entire command line (no NUL, control, DEL, or UTF-8).
  for (size_t i = 0; i < len; ++i) {
    if (!detail::isPrintableAscii(uint8_t(line[i]))) {
      out.kind  = InputCmdKind::Error;
      out.error = "invalid character (printable ASCII 0x20..0x7e only)";
      return;
    }
  }

  if (isStatus) {
    size_t p = verbEnd;
    while (p < len && line[p] == ' ') ++p;
    if (p != len) {
      out.kind  = InputCmdKind::Error;
      out.error = "input-status takes no arguments";
      return;
    }
    out.kind = InputCmdKind::Status;
    return;
  }

  if (isRel) {
    size_t p = verbEnd;
    while (p < len && line[p] == ' ') ++p;
    if (p != len) {
      out.kind  = InputCmdKind::Error;
      out.error = "release takes no arguments";
      return;
    }
    out.kind = InputCmdKind::Release;
    (void)detail::pushReport(out, 0, 0);
    return;
  }

  if (isType) {
    // Expect exactly one separating space after "type", preserving any further leading spaces in <text>.
    if (verbEnd >= len || line[verbEnd] != ' ') {
      out.kind  = InputCmdKind::Error;
      out.error = "empty text (usage: type <ascii text>)";
      return;
    }
    const char *text = line + verbEnd + 1;
    const size_t textLen = len - (verbEnd + 1);
    if (textLen == 0) {
      out.kind  = InputCmdKind::Error;
      out.error = "empty text (usage: type <ascii text>)";
      return;
    }
    if (textLen > kMaxTypeChars) {
      out.kind  = InputCmdKind::Error;
      out.error = "text too long (max 128 chars per command)";
      return;
    }
    for (size_t i = 0; i < textLen; ++i) {
      uint8_t usage = 0;
      bool shifted = false;
      if (!detail::lookupUsAscii(uint8_t(text[i]), &usage, &shifted)) {
        out.kind  = InputCmdKind::Error;
        out.error = "unsupported character";
        out.count = 0;
        return;
      }
      if (!detail::pushKeyPress(out, shifted ? kModLShift : 0U, usage)) {
        out.kind  = InputCmdKind::Error;
        out.error = "report buffer overflow";
        out.count = 0;
        return;
      }
    }
    out.kind = InputCmdKind::Type;
    return;
  }

  // `key <spec>` (e.g. return, tab, esc, up, cmd+space, cmd+shift+3, cmd++)
  size_t specStart = verbEnd;
  while (specStart < len && line[specStart] == ' ') ++specStart;
  size_t specEnd = len;
  while (specEnd > specStart && line[specEnd - 1] == ' ') --specEnd;
  if (specStart >= specEnd) {
    out.kind  = InputCmdKind::Error;
    out.error = "missing key spec (usage: key <name|mod+name>)";
    return;
  }
  for (size_t i = specStart; i < specEnd; ++i) {
    if (line[i] == ' ') {
      out.kind  = InputCmdKind::Error;
      out.error = "key spec must not contain spaces";
      return;
    }
  }

  const char *spec = line + specStart;
  const size_t specLen = specEnd - specStart;

  // Split '+'-separated tokens, with explicit support for lone '+' and trailing '++' (e.g. cmd++).
  const char *tokPtr[10];
  size_t      tokLen[10];
  unsigned    ntok = 0;

  if (specLen == 1U && spec[0] == '+') {
    tokPtr[0] = spec;
    tokLen[0] = 1U;
    ntok = 1U;
  } else {
    size_t i = 0;
    while (i < specLen) {
      if (ntok >= 10U) {
        out.kind  = InputCmdKind::Error;
        out.error = "too many key combo parts";
        return;
      }
      // Handle trailing "++" as separator '+' followed by literal key "+".
      if (i + 1 == specLen && spec[i] == '+') {
        tokPtr[ntok] = spec + i;
        tokLen[ntok] = 1U;
        ++ntok;
        break;
      }
      size_t j = i;
      while (j < specLen && spec[j] != '+') ++j;
      if (j == i) {
        out.kind  = InputCmdKind::Error;
        out.error = "empty token in key spec";
        return;
      }
      tokPtr[ntok] = spec + i;
      tokLen[ntok] = j - i;
      ++ntok;
      if (j == specLen) break;
      // spec[j] == '+'
      if (j + 1 == specLen) {
        out.kind  = InputCmdKind::Error;
        out.error = "trailing '+' in key spec";
        return;
      }
      i = j + 1;
    }
  }

  uint8_t mods = 0;
  for (unsigned t = 0; t + 1 < ntok; ++t) {
    const uint8_t m = detail::lookupModifier(tokPtr[t], tokLen[t]);
    if (!m) {
      out.kind  = InputCmdKind::Error;
      out.error = "unknown modifier (use cmd, ctrl, alt/option, shift, rcmd, rctrl, ralt, rshift)";
      return;
    }
    mods |= m;
  }

  const char  *keyTok = tokPtr[ntok - 1];
  const size_t keyLen = tokLen[ntok - 1];
  uint8_t usage = detail::lookupSpecialKey(keyTok, keyLen);
  if (usage) {
    (void)detail::pushKeyPress(out, mods, usage);
    out.kind = InputCmdKind::Key;
    return;
  }

  // Standalone modifier tap (e.g. `key shift` or `key cmd`)
  if (ntok == 1U) {
    const uint8_t soloMod = detail::lookupModifier(keyTok, keyLen);
    if (soloMod) {
      (void)detail::pushKeyPress(out, soloMod, 0);
      out.kind = InputCmdKind::Key;
      return;
    }
  }

  // Single printable ASCII character (e.g. `key a`, `key cmd+c`, `key cmd+shift+3`, `key cmd++`)
  if (keyLen == 1U) {
    bool shifted = false;
    if (detail::lookupUsAscii(uint8_t(keyTok[0]), &usage, &shifted)) {
      if (shifted) mods |= kModLShift;
      (void)detail::pushKeyPress(out, mods, usage);
      out.kind = InputCmdKind::Key;
      return;
    }
  }

  out.kind  = InputCmdKind::Error;
  out.error = "unknown key name";
}

// Portable HID keyboard dispatch & stuck-key fault state machine (zero kernel headers; shared by
// UsbInput.cpp and host unit tests).
// Guarantees:
//   - If an all-keys-up release report fails after all retry attempts (on explicit release,
//     disconnect, cancel, or post-press error recovery), the virtual keyboard transitions to a
//     FAULTED state (`faulted = true`, `sendErrors` incremented even on disconnect) and refuses
//     all subsequent typing/key/release commands until the HID device is torn down and rebuilt.
struct KeyboardDispatchOutcome {
  bool     ok          = true;
  bool     canceled    = false;
  bool     faulted     = false;
  unsigned jobSent     = 0;
  unsigned releaseSent = 0;
};

// Strictly parse a boolean boot-arg ("<name>=0" or "<name>=1" ONLY) from the raw boot-args
// string (e.g. PE_boot_args()). Rejects bare `<name>` (missing `=`), empty values, 64-bit
// overflow strings (e.g. `18446744073709551617`), hex (`0x1`), or trailing junk.
// Last occurrence wins; any malformed occurrence fails closed to false and sets `*outInvalid`.
inline bool parseStrictBoolBootArg(const char *bootArgs, const char *name, bool *outInvalid = nullptr)
{
  if (outInvalid) *outInvalid = false;
  if (!bootArgs || !name || !name[0]) return false;

  size_t nameLen = 0;
  while (name[nameLen] != '\0') ++nameLen;

  auto isWs = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };

  bool val = false;
  bool invalid = false;
  const char *p = bootArgs;
  while (*p != '\0') {
    while (*p != '\0' && isWs(*p)) ++p;
    if (*p == '\0') break;
    const char *tokStart = p;
    while (*p != '\0' && !isWs(*p)) ++p;
    const size_t tokLen = size_t(p - tokStart);

    // Match exact token `<name>` (bare, invalid) or `<name>=<val>`.
    if (tokLen < nameLen) continue;
    bool prefixMatch = true;
    for (size_t i = 0; i < nameLen; ++i) {
      if (tokStart[i] != name[i]) {
        prefixMatch = false;
        break;
      }
    }
    if (!prefixMatch) continue;
    if (tokLen == nameLen) {
      // Bare `<name>` without `=0`/`=1` is rejected (fail closed).
      val = false;
      invalid = true;
      continue;
    }
    if (tokStart[nameLen] != '=') continue;  // Different boot-arg sharing a prefix (e.g. `<name>-foo=1`).

    const size_t valLen = tokLen - (nameLen + 1U);
    const char *valStr = tokStart + nameLen + 1U;
    if (valLen == 1U && valStr[0] == '0') {
      val = false;
      invalid = false;
    } else if (valLen == 1U && valStr[0] == '1') {
      val = true;
      invalid = false;
    } else {
      val = false;
      invalid = true;
    }
  }

  if (outInvalid) *outInvalid = invalid;
  return val;
}

template <typename SendFn, typename SleepFn>
inline bool sendAllUpReleaseWithRetries(SendFn sendReport, SleepFn sleepMs, unsigned maxAttempts = 3U)
{
  const BootKeyboardReport allUp = makeAllUpReport();
  for (unsigned attempt = 0; attempt < maxAttempts; ++attempt) {
    if (sendReport(allUp)) return true;
    if (attempt + 1U < maxAttempts) sleepMs(2U);
  }
  return false;
}

// Interruptible, deadline-based pacing wait.
// `nowFn()` returns a monotonically non-decreasing timestamp; `waitUntilFn(deadline)` sleeps
// until `deadline` or a wakeup event. Spurious wakeups (e.g. a normal command being enqueued)
// resume waiting until `deadline`; `shouldAbort()` (stop, emergency release, or session cancel)
// terminates the wait immediately with `false`.
template <typename NowFn, typename WaitUntilFn, typename AbortFn>
inline bool waitInterruptibleDeadline(uint64_t duration, NowFn nowFn,
                                      WaitUntilFn waitUntilFn, AbortFn shouldAbort)
{
  if (shouldAbort()) return false;
  if (duration == 0U) return true;
  const uint64_t start = nowFn();
  const uint64_t deadline = (UINT64_MAX - start < duration) ? UINT64_MAX : (start + duration);
  while (true) {
    if (shouldAbort()) return false;
    const uint64_t now = nowFn();
    if (now >= deadline) return true;
    waitUntilFn(deadline);
  }
}

// Enforce inter-report spacing after a completed normal job before the next normal job starts,
// using an interruptible deadline wait so stop or emergency release wakes immediately while
// spurious wakeups still honor the full inter-report deadline.
template <typename WaitPaceFn>
inline bool paceAfterKeyboardJob(unsigned interReportMs, WaitPaceFn waitPaceMs)
{
  return waitPaceMs(interReportMs);
}

template <typename SendFn, typename RetrySleepFn, typename WaitPaceFn, typename StopFn, typename CancelFn>
inline KeyboardDispatchOutcome dispatchKeyboardJobReports(
    const BootKeyboardReport *reports, unsigned count, unsigned interReportMs,
    SendFn sendReport, RetrySleepFn sleepRetryMs, WaitPaceFn waitPaceMs,
    StopFn isStopping, CancelFn isCanceled)
{
  KeyboardDispatchOutcome out{};
  for (unsigned i = 0; i < count; ++i) {
    if (isStopping()) {
      out.canceled = true;
      out.ok = false;
      if (sendAllUpReleaseWithRetries(sendReport, sleepRetryMs)) {
        ++out.releaseSent;
      } else {
        out.faulted = true;
      }
      return out;
    }
    if (isCanceled()) {
      out.canceled = true;
      out.ok = false;
      if (sendAllUpReleaseWithRetries(sendReport, sleepRetryMs)) {
        ++out.releaseSent;
      } else {
        out.faulted = true;
      }
      return out;
    }
    if (!sendReport(reports[i])) {
      out.ok = false;
      if (sendAllUpReleaseWithRetries(sendReport, sleepRetryMs)) {
        ++out.releaseSent;
      } else {
        out.faulted = true;
      }
      return out;
    }
    ++out.jobSent;
    if (i + 1U < count) {
      if (!waitPaceMs(interReportMs)) {
        out.canceled = true;
        out.ok = false;
        if (sendAllUpReleaseWithRetries(sendReport, sleepRetryMs)) {
          ++out.releaseSent;
        } else {
          out.faulted = true;
        }
        return out;
      }
    }
  }
  return out;
}

// Pure gating helpers for the Y700Usb CDC console `reset` command (K5f).
// Active ONLY when y700-usb-console=1 and the kernel is not already panicking.
inline bool shouldAllowConsoleReset(uint64_t consoleMode, bool panicActive)
{
  return (consoleMode == 1ULL) && !panicActive;
}

inline bool isConsoleResetCmd(const char *cmd, size_t len)
{
  if (!cmd) return false;
  size_t start = 0;
  while (start < len && (cmd[start] == ' ' || cmd[start] == '\t')) ++start;
  size_t end = len;
  while (end > start && (cmd[end - 1] == ' ' || cmd[end - 1] == '\t')) --end;
  static constexpr char kReset[] = "reset";
  if (end - start != 5U) return false;
  for (size_t i = 0; i < 5U; ++i) {
    if (cmd[start + i] != kReset[i]) return false;
  }
  return true;
}

enum class CdcResetDrainAction : uint8_t {
  Continue = 0,  // keep polling/pumping CDC TX
  Proceed  = 1,  // continuous empty window or timeout reached; safe to proceed to PSCI reset
  Abort    = 2,  // stop requested or panic active; cancel reset
};

// Returns true ONLY when the TX ring was empty before AND after pumping AND no new bytes were
// streamed to the USB endpoint during the iteration (catches enqueue+drain in a single tick).
inline bool cdcResetTickQuiet(uint32_t usedBefore, uint32_t usedAfter,
                              uint64_t streamedBefore, uint64_t streamedAfter)
{
  return (usedBefore == 0u) && (usedAfter == 0u) && (streamedAfter == streamedBefore);
}

// Pure state machine for the CDC reset TX drain window:
// requires a continuous `quietMs` (20 ms) empty TX ring (resetting the timer whenever new TX bytes
// appear), capped at `maxMs` (150 ms), and aborts immediately on stop or kernel panic.
struct CdcResetDrainState {
  uint64_t startNs = 0;
  uint64_t emptySinceNs = 0;
  bool     started = false;

  CdcResetDrainAction step(uint64_t nowNs, bool ringEmpty, bool stopRequested, bool panicActive,
                           uint64_t quietMs = 20ULL, uint64_t maxMs = 150ULL)
  {
    if (stopRequested || panicActive) return CdcResetDrainAction::Abort;
    if (!started) {
      startNs = nowNs;
      started = true;
    }
    const uint64_t elapsedMs = (nowNs >= startNs) ? ((nowNs - startNs) / 1000000ULL) : 0ULL;
    if (elapsedMs >= maxMs) return CdcResetDrainAction::Proceed;
    if (ringEmpty) {
      if (emptySinceNs == 0ULL) {
        emptySinceNs = nowNs;
      } else if (nowNs >= emptySinceNs && ((nowNs - emptySinceNs) / 1000000ULL) >= quietMs) {
        return CdcResetDrainAction::Proceed;
      }
    } else {
      emptySinceNs = 0ULL;  // Must observe a CONTINUOUS empty interval
    }
    return CdcResetDrainAction::Continue;
  }
};

}  // namespace y700usb
