// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for Y700Usb keyboard input (K5b):
// command parsing (type, key, modifier combos, release, input-status, overlong,
// illegal/control/non-ASCII chars) -> 8-byte USB HID Boot Keyboard report sequences
// (paired press/release, always ending in all-zero release).
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../drivers/Y700Usb/UsbInputParser.h"

using namespace y700usb;

static bool isAllZero(const BootKeyboardReport &r)
{
  if (r.bytes[0] != kReportIdKeyboard) return false;
  for (unsigned i = 1; i < kBootReportBytes; ++i) {
    if (r.bytes[i] != 0) return false;
  }
  return true;
}

static bool eqRep(const BootKeyboardReport &r, uint8_t mod, uint8_t k0)
{
  return r.bytes[0] == kReportIdKeyboard && r.bytes[1] == mod && r.bytes[2] == 0 &&
         r.bytes[3] == k0 && r.bytes[4] == 0 && r.bytes[5] == 0 &&
         r.bytes[6] == 0 && r.bytes[7] == 0 && r.bytes[8] == 0;
}

static void parseStr(const char *s, ParsedInputCmd &out)
{
  parseInputCommand(s, strlen(s), out);
}

int main()
{
  ParsedInputCmd cmd;

  // 1. Keyboard + Consumer report descriptor full byte-for-byte match against Ref A HidReports.h (92 bytes)
  {
    static constexpr uint8_t kRefADescriptor[92] = {
        0x05, 0x01, 0x09, 0x06, 0xa1, 0x01, 0x85, 0x05,
        0x05, 0x07, 0x19, 0xe0, 0x29, 0xe7, 0x15, 0x00,
        0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02,
        0x75, 0x08, 0x95, 0x01, 0x81, 0x01, 0x05, 0x08,
        0x19, 0x01, 0x29, 0x05, 0x75, 0x01, 0x95, 0x05,
        0x91, 0x02, 0x75, 0x03, 0x95, 0x01, 0x91, 0x01,
        0x05, 0x07, 0x19, 0x00, 0x2a, 0xff, 0x00, 0x15,
        0x00, 0x26, 0xff, 0x00, 0x75, 0x08, 0x95, 0x06,
        0x81, 0x00, 0xc0,
        0x05, 0x0c, 0x09, 0x01, 0xa1, 0x01, 0x85, 0x06,
        0x19, 0x00, 0x2a, 0xff, 0x03, 0x15, 0x00, 0x26,
        0xff, 0x03, 0x75, 0x10, 0x95, 0x02, 0x81, 0x00,
        0xc0,
    };
    assert(sizeof(kBootKeyboardDescriptor) == sizeof(kRefADescriptor));
    assert(memcmp(kBootKeyboardDescriptor, kRefADescriptor, sizeof(kRefADescriptor)) == 0);
    assert(isAllZero(makeAllUpReport()));
  }

  // 2. Non-input console commands return NotInput
  parseStr("help", cmd);
  assert(cmd.kind == InputCmdKind::NotInput && cmd.count == 0);
  parseStr("status", cmd);
  assert(cmd.kind == InputCmdKind::NotInput && cmd.count == 0);
  parseStr("replay", cmd);
  assert(cmd.kind == InputCmdKind::NotInput && cmd.count == 0);

  // 3. `type` unshifted + shifted + symbols: paired press/release ending in all-zero
  parseStr("type Hi!", cmd);
  assert(cmd.kind == InputCmdKind::Type);
  // 'H' (shifted, 4 reports) + 'i' (plain, 2 reports) + '!' (shifted, 4 reports) = 10 reports
  assert(cmd.count == 10);
  assert(eqRep(cmd.reports[0], kModLShift, 0x00));
  assert(eqRep(cmd.reports[1], kModLShift, 0x0b));  // 'h' = 0x04 + 7 = 0x0b
  assert(eqRep(cmd.reports[2], kModLShift, 0x00));
  assert(isAllZero(cmd.reports[3]));
  assert(eqRep(cmd.reports[4], 0x00, 0x0c));        // 'i' = 0x04 + 8 = 0x0c
  assert(isAllZero(cmd.reports[5]));
  assert(eqRep(cmd.reports[6], kModLShift, 0x00));
  assert(eqRep(cmd.reports[7], kModLShift, 0x1e));  // '!' = Shift + '1' (0x1e)
  assert(eqRep(cmd.reports[8], kModLShift, 0x00));
  assert(isAllZero(cmd.reports[9]));

  // 4. All 95 printable US ASCII characters (0x20..0x7e) succeed and end in all-zero release
  char allAscii[5 + 95 + 1];
  memcpy(allAscii, "type ", 5);
  for (unsigned ch = 0x20; ch <= 0x7e; ++ch) allAscii[5 + (ch - 0x20)] = char(ch);
  allAscii[5 + 95] = 0;
  parseStr(allAscii, cmd);
  assert(cmd.kind == InputCmdKind::Type && cmd.count > 0);
  assert(isAllZero(cmd.reports[cmd.count - 1]));

  // 5. Leading spaces preserved after the single separator space in `type`
  parseStr("type   a", cmd);
  assert(cmd.kind == InputCmdKind::Type);
  // 2 spaces (4 reports) + 'a' (2 reports) = 6 reports
  assert(cmd.count == 6);
  assert(eqRep(cmd.reports[0], 0, 0x2c));
  assert(isAllZero(cmd.reports[1]));
  assert(eqRep(cmd.reports[2], 0, 0x2c));
  assert(isAllZero(cmd.reports[3]));
  assert(eqRep(cmd.reports[4], 0, 0x04));
  assert(isAllZero(cmd.reports[5]));

  // 6. Special keys (case-insensitive)
  struct SpecialCase { const char *line; uint8_t usage; };
  const SpecialCase specials[] = {
      {"key return", 0x28}, {"KEY ENTER", 0x28}, {"key esc", 0x29},
      {"key backspace", 0x2a}, {"key tab", 0x2b}, {"key space", 0x2c},
      {"key right", 0x4f}, {"key left", 0x50}, {"key down", 0x51}, {"key up", 0x52},
      {"key home", 0x4a}, {"key end", 0x4d}, {"key forwarddelete", 0x4c},
      {"key f1", 0x3a}, {"key f12", 0x45},
  };
  for (const auto &sc : specials) {
    parseStr(sc.line, cmd);
    assert(cmd.kind == InputCmdKind::Key && cmd.count == 2);
    assert(eqRep(cmd.reports[0], 0x00, sc.usage));
    assert(isAllZero(cmd.reports[1]));
  }

  // 7. Modifier combos (`cmd+space`, `cmd+shift+3`, `ctrl+alt+f2`, `cmd++`, lone `+`, solo modifier)
  parseStr("key cmd+space", cmd);
  assert(cmd.kind == InputCmdKind::Key && cmd.count == 4);
  assert(eqRep(cmd.reports[0], kModLGui, 0x00));
  assert(eqRep(cmd.reports[1], kModLGui, 0x2c));
  assert(eqRep(cmd.reports[2], kModLGui, 0x00));
  assert(isAllZero(cmd.reports[3]));

  parseStr("key cmd+shift+3", cmd);
  assert(cmd.kind == InputCmdKind::Key && cmd.count == 4);
  assert(eqRep(cmd.reports[1], uint8_t(kModLGui | kModLShift), 0x20));
  assert(isAllZero(cmd.reports[3]));

  parseStr("key ctrl+alt+f2", cmd);
  assert(cmd.kind == InputCmdKind::Key && cmd.count == 4);
  assert(eqRep(cmd.reports[1], uint8_t(kModLCtrl | kModLAlt), 0x3b));
  assert(isAllZero(cmd.reports[3]));

  parseStr("key cmd++", cmd);
  assert(cmd.kind == InputCmdKind::Key && cmd.count == 4);
  assert(eqRep(cmd.reports[1], uint8_t(kModLGui | kModLShift), 0x2e));
  assert(isAllZero(cmd.reports[3]));

  parseStr("key +", cmd);
  assert(cmd.kind == InputCmdKind::Key && cmd.count == 4);
  assert(eqRep(cmd.reports[1], kModLShift, 0x2e));
  assert(isAllZero(cmd.reports[3]));

  parseStr("key cmd", cmd);
  assert(cmd.kind == InputCmdKind::Key && cmd.count == 2);
  assert(eqRep(cmd.reports[0], kModLGui, 0x00));
  assert(isAllZero(cmd.reports[1]));

  // 8. `release` and `input-status`
  parseStr("release", cmd);
  assert(cmd.kind == InputCmdKind::Release && cmd.count == 1 && isAllZero(cmd.reports[0]));
  parseStr("input-status", cmd);
  assert(cmd.kind == InputCmdKind::Status && cmd.count == 0);

  // 9. Boundary: max length 128 chars succeeds; 129 chars & >255 bytes rejected with 0 reports
  char maxType[5 + kMaxTypeChars + 1];
  memcpy(maxType, "type ", 5);
  memset(maxType + 5, 'A', kMaxTypeChars);  // worst-case shifted: 128 * 4 = 512 reports
  maxType[5 + kMaxTypeChars] = 0;
  parseStr(maxType, cmd);
  assert(cmd.kind == InputCmdKind::Type && cmd.count == kMaxReportsPerCmd);
  assert(isAllZero(cmd.reports[cmd.count - 1]));

  char overType[5 + kMaxTypeChars + 2];
  memcpy(overType, "type ", 5);
  memset(overType + 5, 'a', kMaxTypeChars + 1);
  overType[5 + kMaxTypeChars + 1] = 0;
  parseStr(overType, cmd);
  assert(cmd.kind == InputCmdKind::Error && cmd.count == 0 && cmd.error != nullptr);

  char overLine[300];
  memcpy(overLine, "type ", 5);
  memset(overLine + 5, 'x', 260);
  overLine[265] = 0;
  parseStr(overLine, cmd);
  assert(cmd.kind == InputCmdKind::Error && cmd.count == 0 && cmd.error != nullptr);

  // 10. Illegal / control / NUL / DEL / UTF-8 characters rejected with 0 reports
  const char withNul[] = {'t', 'y', 'p', 'e', ' ', 'a', '\0', 'b'};
  parseInputCommand(withNul, sizeof withNul, cmd);
  assert(cmd.kind == InputCmdKind::Error && cmd.count == 0);

  const char withCtrl[] = "type abc\x01" "def";
  parseInputCommand(withCtrl, strlen(withCtrl), cmd);
  assert(cmd.kind == InputCmdKind::Error && cmd.count == 0);

  const char withTab[] = "type a\tb";
  parseInputCommand(withTab, strlen(withTab), cmd);
  assert(cmd.kind == InputCmdKind::Error && cmd.count == 0);

  const char withDel[] = "type a\x7f" "b";
  parseInputCommand(withDel, strlen(withDel), cmd);
  assert(cmd.kind == InputCmdKind::Error && cmd.count == 0);

  const char withUtf8[] = "type \xe4\xb8\xad";  // UTF-8 "中"
  parseInputCommand(withUtf8, strlen(withUtf8), cmd);
  assert(cmd.kind == InputCmdKind::Error && cmd.count == 0);

  // 11. Malformed commands / key specs rejected with 0 reports
  const char *badCmds[] = {
      "type", "type ", "key", "key   ", "key cmd+", "key +a", "key ++",
      "key cmd+++", "key bogus+a", "key cmd+nope", "key cmd space",
      "key f0", "key f13", "release extra", "input-status extra",
  };
  for (const char *bad : badCmds) {
    parseStr(bad, cmd);
    assert(cmd.kind == InputCmdKind::Error && cmd.count == 0 && cmd.error != nullptr);
  }

  // 12. Reserved input verb detection & leading tab rejection (never fall through to echo)
  assert(isReservedInputVerb("type secret", 11));
  assert(isReservedInputVerb("   TYPE secret", 14));
  assert(isReservedInputVerb("\ttype secret", 12));
  assert(isReservedInputVerb("KEY cmd+space", 13));
  assert(isReservedInputVerb("  Release", 9));
  assert(isReservedInputVerb("INPUT-STATUS", 12));
  assert(!isReservedInputVerb("help", 4));
  assert(!isReservedInputVerb("status", 6));
  assert(!isReservedInputVerb("typewriter", 10));

  const char tabType[] = "\ttype secret";
  parseInputCommand(tabType, strlen(tabType), cmd);
  assert(cmd.kind == InputCmdKind::Error && cmd.count == 0);

  // 13. CdcLineCollector: uppercase/indented input verb disables Backspace/DEL editing
  {
    CdcLineCollector col;
    const uint8_t upperDel[] = {'T', 'Y', 'P', 'E', ' ', 'a', 'b', 0x7fu, 'Z', '\r'};
    bool done = false;
    for (uint8_t b : upperDel) done = col.feed(b);
    assert(done && !col.overflow && col.hasBadByte);
    assert(col.isInputCommandPrefix());
    assert(strcmp(col.buf, "TYPE abZ") == 0);

    col.reset();
    const uint8_t indentBs[] = {' ', ' ', 'k', 'e', 'y', ' ', 'a', 0x08u, 'b', '\n'};
    done = false;
    for (uint8_t b : indentBs) done = col.feed(b);
    assert(done && !col.overflow && col.hasBadByte);
    assert(col.isInputCommandPrefix());
    assert(strcmp(col.buf, "  key ab") == 0);

    // Embedded NUL inside `type` marks bad byte without truncating verb
    col.reset();
    const uint8_t nulLine[] = {'t', 'y', 'p', 'e', ' ', 'a', 0x00u, 'b', '\r'};
    done = false;
    for (uint8_t b : nulLine) done = col.feed(b);
    assert(done && !col.overflow && col.hasBadByte && col.isInputCommandPrefix());
    assert(strcmp(col.buf, "type ab") == 0);

    // Interactive backspace still works for ordinary non-input console commands
    col.reset();
    const uint8_t helpBs[] = {'h', 'e', 'l', 'x', 0x7fu, 'p', '\r'};
    done = false;
    for (uint8_t b : helpBs) done = col.feed(b);
    assert(done && !col.overflow && !col.hasBadByte && !col.isInputCommandPrefix());
    assert(strcmp(col.buf, "help") == 0);
  }

  // 14. CdcLineCollector raw pre-newline byte cap (cannot bypass 255-byte limit with backspaces)
  {
    CdcLineCollector col;
    for (unsigned i = 0; i < 130u; ++i) {
      assert(!col.feed('a'));
      assert(!col.feed(0x08u));
    }
    assert(col.feed('\r'));
    assert(col.overflow);
    col.reset();
    assert(!col.overflow && !col.hasBadByte && col.len == 0 && col.rawBytes == 0);
  }

  // 15. Tab-separated `type\tsecret\r` preserves reserved-verb detection and flags hasBadByte (zero echo)
  {
    CdcLineCollector col;
    const uint8_t tabSecret[] = {'t', 'y', 'p', 'e', '\t', 's', 'e', 'c', 'r', 'e', 't', '\r'};
    bool done = false;
    for (uint8_t b : tabSecret) done = col.feed(b);
    assert(done && !col.overflow && col.hasBadByte);
    assert(col.isInputCommandPrefix());
    assert(isReservedInputVerb(col.buf, col.len));
    parseInputCommand(col.buf, col.len, cmd);
    assert(cmd.kind == InputCmdKind::Error && cmd.count == 0);
  }

  // 16. Lifecycle reset (stop/start, DTR transition, gadget rebind) scrubs unfinished `type <password>`
  //     so a subsequent session's `input-status\r` cannot complete and inject the previous password.
  {
    CdcLineCollector col;
    const char partialSecret[] = "type MyS3cretPass";
    for (size_t i = 0; partialSecret[i]; ++i) {
      assert(!col.feed(uint8_t(partialSecret[i])));
    }
    assert(col.len == strlen(partialSecret) && col.isInputCommandPrefix());

    // Simulate driver stop / restart / DTR change / gadget rebind reset
    col.reset();
    assert(col.len == 0 && col.rawBytes == 0 && !col.overflow && !col.hasBadByte);
    for (size_t i = 0; i < sizeof col.buf; ++i) {
      assert(col.buf[i] == '\0');
    }

    // Next session sends `input-status\r`: must parse cleanly as Status with zero leaked bytes
    const char nextCmd[] = "input-status\r";
    bool done = false;
    for (size_t i = 0; nextCmd[i]; ++i) done = col.feed(uint8_t(nextCmd[i]));
    assert(done && !col.overflow && !col.hasBadByte);
    assert(strcmp(col.buf, "input-status") == 0);
    parseInputCommand(col.buf, col.len, cmd);
    assert(cmd.kind == InputCmdKind::Status && cmd.count == 0);
  }

  // 17. Post-press HID send failure & failed all-up release retries enter FAULTED state:
  //     (a) key press succeeds, release fails, and 3 recovery all-up retries fail -> outcome.faulted == true
  //     (b) key press succeeds, release fails, 2nd recovery retry succeeds -> recovers cleanly (not faulted)
  //     (c) disconnect/explicit all-up release failing all 3 attempts returns false -> latches fault & counts sendErrors
  {
    parseStr("key a", cmd);
    assert(cmd.kind == InputCmdKind::Key && cmd.count == 2u);  // [press 'a', release all-up]

    // (a) Press succeeds (call 1), release fails (call 2), 3 recovery all-up retries fail (calls 3..5)
    unsigned calls = 0;
    unsigned sleeps = 0;
    unsigned sleptMs = 0;
    auto sendFailAfterPress = [&](const BootKeyboardReport &r) -> bool {
      ++calls;
      if (calls == 1u) {
        assert(r.bytes[0] == kReportIdKeyboard && r.bytes[3] == 0x04u);  // Report ID 5 + key 'a' pressed
        return true;
      }
      assert(isAllZero(r));           // failed release + 3 failed recovery all-up retries
      return false;
    };
    auto sleepCb = [&](unsigned ms) { ++sleeps; sleptMs += ms; };
    auto paceOk  = [&](unsigned ms) -> bool { ++sleeps; sleptMs += ms; return true; };
    auto never   = []() { return false; };
    const KeyboardDispatchOutcome outFail = dispatchKeyboardJobReports(
        cmd.reports, cmd.count, kInterReportMs, sendFailAfterPress, sleepCb, paceOk, never, never);
    assert(!outFail.ok && !outFail.canceled && outFail.faulted);
    assert(outFail.jobSent == 1u && outFail.releaseSent == 0u);
    assert(calls == 5u);  // 1 press + 1 failed release + 3 failed recovery all-up attempts
    assert(sleptMs == kInterReportMs + 4u);  // 20 ms inter-report + 2x2 ms retry sleeps

    // (b) Press succeeds (call 1), release fails (call 2), recovery fails once (call 3) then succeeds (call 4)
    calls = 0; sleptMs = 0;
    auto sendRecoverOnSecondRetry = [&](const BootKeyboardReport &r) -> bool {
      ++calls;
      if (calls == 1u) return true;
      assert(isAllZero(r));
      return calls == 4u;
    };
    const KeyboardDispatchOutcome outRec = dispatchKeyboardJobReports(
        cmd.reports, cmd.count, kInterReportMs, sendRecoverOnSecondRetry, sleepCb, paceOk, never, never);
    assert(!outRec.ok && !outRec.canceled && !outRec.faulted);
    assert(outRec.jobSent == 1u && outRec.releaseSent == 1u);
    assert(calls == 4u && sleptMs == kInterReportMs + 2u);

    // (c) Mid-job cancel (disconnect) where all-up release fails all 3 attempts -> faulted == true
    calls = 0;
    auto sendCancelFail = [&](const BootKeyboardReport &) -> bool {
      ++calls;
      return calls == 1u;  // press succeeds; subsequent disconnect release retries all fail
    };
    auto cancelAfterPress = [&]() -> bool { return calls >= 1u; };
    const KeyboardDispatchOutcome outDiscFail = dispatchKeyboardJobReports(
        cmd.reports, cmd.count, kInterReportMs, sendCancelFail, sleepCb, paceOk, never, cancelAfterPress);
    assert(!outDiscFail.ok && outDiscFail.canceled && outDiscFail.faulted);
    assert(outDiscFail.jobSent == 1u && outDiscFail.releaseSent == 0u);
    assert(calls == 4u);  // 1 press + 3 failed disconnect release attempts

    // (d) Standalone disconnect release failing all 3 attempts returns false (triggers fault + sendErrors++)
    calls = 0;
    assert(!sendAllUpReleaseWithRetries([&](const BootKeyboardReport &r) {
      ++calls;
      assert(isAllZero(r));
      return false;
    }, sleepCb, 3U));
    assert(calls == 3u);
  }

  // 18. Exact 9-byte Report ID 5 wire bytes for `key cmd+q` and `key return` (desk2 reproducer cases)
  {
    parseStr("key cmd+q", cmd);
    assert(cmd.kind == InputCmdKind::Key && cmd.count == 4u);
    const uint8_t wantCmdQ[4][9] = {
        {0x05, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},  // Cmd down
        {0x05, 0x08, 0x00, 0x14, 0x00, 0x00, 0x00, 0x00, 0x00},  // Cmd + 'q' (0x14) down
        {0x05, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},  // 'q' up, Cmd still held
        {0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},  // all up (Report ID 5)
    };
    for (unsigned i = 0; i < 4u; ++i) {
      assert(memcmp(cmd.reports[i].bytes, wantCmdQ[i], 9u) == 0);
    }

    parseStr("key return", cmd);
    assert(cmd.kind == InputCmdKind::Key && cmd.count == 2u);
    const uint8_t wantRet[2][9] = {
        {0x05, 0x00, 0x00, 0x28, 0x00, 0x00, 0x00, 0x00, 0x00},  // Return (0x28) down
        {0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},  // all up (Report ID 5)
    };
    for (unsigned i = 0; i < 2u; ++i) {
      assert(memcmp(cmd.reports[i].bytes, wantRet[i], 9u) == 0);
    }
  }

  // 19. Strict y700-usb-input-debug boot-arg validation (rejects bare flag, overflow, hex, junk)
  {
    bool inv = false;
    assert(!parseStrictBoolBootArg("y700-usb-console=1 y700-usb-input=1", "y700-usb-input-debug", &inv) && !inv);
    assert(parseStrictBoolBootArg("y700-usb-input-debug=1", "y700-usb-input-debug", &inv) && !inv);
    assert(!parseStrictBoolBootArg("y700-usb-input-debug=0", "y700-usb-input-debug", &inv) && !inv);
    assert(!parseStrictBoolBootArg("y700-usb-input-debug", "y700-usb-input-debug", &inv) && inv);
    assert(!parseStrictBoolBootArg("y700-usb-input-debug=", "y700-usb-input-debug", &inv) && inv);
    assert(!parseStrictBoolBootArg("y700-usb-input-debug=18446744073709551617", "y700-usb-input-debug", &inv) && inv);
    assert(!parseStrictBoolBootArg("y700-usb-input-debug=0x1", "y700-usb-input-debug", &inv) && inv);
    assert(!parseStrictBoolBootArg("y700-usb-input-debug=2", "y700-usb-input-debug", &inv) && inv);
    assert(!parseStrictBoolBootArg("y700-usb-input-debug=1a", "y700-usb-input-debug", &inv) && inv);
    assert(!parseStrictBoolBootArg("foo-y700-usb-input-debug=1", "y700-usb-input-debug", &inv) && !inv);
    assert(!parseStrictBoolBootArg("y700-usb-input-debug-extra=1", "y700-usb-input-debug", &inv) && !inv);
    assert(!parseStrictBoolBootArg("y700-usb-input-debug=1 y700-usb-input-debug=0", "y700-usb-input-debug", &inv) && !inv);
    assert(!parseStrictBoolBootArg("y700-usb-input-debug=1 y700-usb-input-debug=bad", "y700-usb-input-debug", &inv) && inv);
  }

  // 20. Interruptible deadline-based 20 ms pacing within a job and across consecutive queued jobs:
  //     (a) normal pacing honors full 20 ms deadline across spurious wakeups (e.g. normal enqueue)
  //     (b) stop arriving mid-wait during inter-report sleep wakes immediately & sends all-up release
  //     (c) emergency release arriving mid-wait during inter-report sleep wakes immediately & releases
  //     (d) stop & emergency release arriving mid-wait during post-job pacing wake immediately
  {
    assert(kInterReportMs == 20U);
    parseStr("key return", cmd);
    auto okSend = [](const BootKeyboardReport &) { return true; };
    auto noSleep = [](unsigned) {};
    auto never = []() { return false; };

    // (a) Full 20 ms spacing within & between jobs, surviving spurious wakeups at +6 ms
    uint64_t nowMs = 100U;
    unsigned spuriousWakeups = 0;
    auto paceSpurious = [&](unsigned ms) -> bool {
      bool wokeOnce = false;
      return waitInterruptibleDeadline(
          ms,
          [&]() { return nowMs; },
          [&](uint64_t deadline) {
            if (!wokeOnce && nowMs + 6U < deadline) {
              wokeOnce = true;
              ++spuriousWakeups;
              nowMs += 6U;  // spurious wakeup from normal command enqueue
            } else {
              nowMs = deadline;
            }
          },
          never);
    };
    const KeyboardDispatchOutcome o1 = dispatchKeyboardJobReports(
        cmd.reports, cmd.count, kInterReportMs, okSend, noSleep, paceSpurious, never, never);
    assert(o1.ok && o1.jobSent == 2u && nowMs == 120U);
    assert(paceAfterKeyboardJob(kInterReportMs, paceSpurious) && nowMs == 140U);
    const KeyboardDispatchOutcome o2 = dispatchKeyboardJobReports(
        cmd.reports, cmd.count, kInterReportMs, okSend, noSleep, paceSpurious, never, never);
    assert(o2.ok && o2.jobSent == 2u && nowMs == 160U);
    assert(spuriousWakeups == 3U);

    // (b) Stop arriving 3 ms into inter-report wait preempts immediately (does NOT sleep 20 ms)
    nowMs = 0U;
    bool stopping = false;
    unsigned sentCount = 0;
    bool lastWasAllUp = false;
    auto recordSend = [&](const BootKeyboardReport &r) {
      ++sentCount;
      lastWasAllUp = isAllZero(r);
      return true;
    };
    auto paceStopAt3 = [&](unsigned ms) -> bool {
      return waitInterruptibleDeadline(
          ms,
          [&]() { return nowMs; },
          [&](uint64_t) {
            nowMs += 3U;      // woken by inputStop() at +3 ms
            stopping = true;
          },
          [&]() { return stopping; });
    };
    const KeyboardDispatchOutcome oStop = dispatchKeyboardJobReports(
        cmd.reports, cmd.count, kInterReportMs, recordSend, noSleep, paceStopAt3,
        [&]() { return stopping; }, never);
    assert(!oStop.ok && oStop.canceled && !oStop.faulted);
    assert(oStop.jobSent == 1u && oStop.releaseSent == 1u && sentCount == 2u && lastWasAllUp);
    assert(nowMs == 3U);

    // (c) Emergency release arriving 5 ms into inter-report wait preempts immediately
    nowMs = 0U;
    bool releaseWanted = false;
    sentCount = 0;
    lastWasAllUp = false;
    auto paceReleaseAt5 = [&](unsigned ms) -> bool {
      return waitInterruptibleDeadline(
          ms,
          [&]() { return nowMs; },
          [&](uint64_t) {
            nowMs += 5U;          // woken by emergency `release` at +5 ms
            releaseWanted = true;
          },
          [&]() { return releaseWanted; });
    };
    const KeyboardDispatchOutcome oRel = dispatchKeyboardJobReports(
        cmd.reports, cmd.count, kInterReportMs, recordSend, noSleep, paceReleaseAt5,
        never, [&]() { return releaseWanted; });
    assert(!oRel.ok && oRel.canceled && !oRel.faulted);
    assert(oRel.jobSent == 1u && oRel.releaseSent == 1u && sentCount == 2u && lastWasAllUp);
    assert(nowMs == 5U);

    // (d) Mid-wait stop (at +2 ms) and mid-wait emergency release (at +7 ms) during post-job pacing
    nowMs = 0U;
    stopping = false;
    assert(!paceAfterKeyboardJob(kInterReportMs, [&](unsigned ms) {
      return waitInterruptibleDeadline(
          ms, [&]() { return nowMs; },
          [&](uint64_t) { nowMs += 2U; stopping = true; },
          [&]() { return stopping; });
    }));
    assert(nowMs == 2U);

    nowMs = 0U;
    releaseWanted = false;
    assert(!paceAfterKeyboardJob(kInterReportMs, [&](unsigned ms) {
      return waitInterruptibleDeadline(
          ms, [&]() { return nowMs; },
          [&](uint64_t) { nowMs += 7U; releaseWanted = true; },
          [&]() { return releaseWanted; });
    }));
    assert(nowMs == 7U);

    // Pre-existing urgent release aborts immediately with 0 ms delay
    nowMs = 0U;
    assert(!paceAfterKeyboardJob(kInterReportMs, [&](unsigned ms) {
      return waitInterruptibleDeadline(
          ms, [&]() { return nowMs; },
          [&](uint64_t d) { nowMs = d; },
          []() { return true; });
    }));
    assert(nowMs == 0U);
  }

  // 21. K5f CDC console `reset` command matcher and mode/panic gating
  {
    assert(isConsoleResetCmd("reset", 5u));
    assert(isConsoleResetCmd("  reset  ", 9u));
    assert(!isConsoleResetCmd("reset now", 9u));
    assert(!isConsoleResetCmd("reset1", 6u));
    assert(!isConsoleResetCmd("RESET", 5u));
    assert(!isConsoleResetCmd("", 0u));
    assert(!isConsoleResetCmd(nullptr, 5u));

    assert(shouldAllowConsoleReset(1ULL, false));
    assert(!shouldAllowConsoleReset(0ULL, false));
    assert(!shouldAllowConsoleReset(2ULL, false));
    assert(!shouldAllowConsoleReset(3ULL, false));
    assert(!shouldAllowConsoleReset(1ULL, true));
  }

  // 22. K5f CdcResetDrainState + cdcResetTickQuiet: requires continuous 20 ms TX quiet window
  //     (including catching enqueue+drain in a single iteration), caps at 150 ms, aborts on stop/panic
  {
    constexpr uint64_t kMs = 1000000ULL;
    assert(cdcResetTickQuiet(0u, 0u, 100ULL, 100ULL));
    assert(!cdcResetTickQuiet(10u, 0u, 100ULL, 110ULL));   // non-empty before pump
    assert(!cdcResetTickQuiet(0u, 10u, 100ULL, 100ULL));   // non-empty after pump
    assert(!cdcResetTickQuiet(0u, 0u, 100ULL, 164ULL));    // enqueued AND drained in the same tick!

    // (a) Enqueue+drain in a single tick at +16 ms resets continuous-empty timer
    CdcResetDrainState d1{};
    assert(d1.step(100 * kMs, cdcResetTickQuiet(0u, 0u, 100ULL, 100ULL), false, false) == CdcResetDrainAction::Continue);
    assert(d1.step(115 * kMs, cdcResetTickQuiet(0u, 0u, 100ULL, 100ULL), false, false) == CdcResetDrainAction::Continue);
    assert(d1.step(116 * kMs, cdcResetTickQuiet(0u, 0u, 100ULL, 164ULL), false, false) == CdcResetDrainAction::Continue);  // same-tick TX!
    assert(d1.step(125 * kMs, cdcResetTickQuiet(0u, 0u, 164ULL, 164ULL), false, false) == CdcResetDrainAction::Continue);
    assert(d1.step(144 * kMs, cdcResetTickQuiet(0u, 0u, 164ULL, 164ULL), false, false) == CdcResetDrainAction::Continue);
    assert(d1.step(145 * kMs, cdcResetTickQuiet(0u, 0u, 164ULL, 164ULL), false, false) == CdcResetDrainAction::Proceed);

    // (b) Always active caps cleanly at 150 ms
    CdcResetDrainState d2{};
    assert(d2.step(200 * kMs, false, false, false) == CdcResetDrainAction::Continue);
    assert(d2.step(349 * kMs, false, false, false) == CdcResetDrainAction::Continue);
    assert(d2.step(350 * kMs, false, false, false) == CdcResetDrainAction::Proceed);

    // (c) Stop or panic aborts immediately
    CdcResetDrainState d3{};
    assert(d3.step(100 * kMs, true, true,  false) == CdcResetDrainAction::Abort);
    assert(d3.step(100 * kMs, true, false, true)  == CdcResetDrainAction::Abort);
  }

  printf("ok   tests/usb_input_host.cpp: all 22 USB keyboard parser, Ref-A 92B descriptor, strict boot-arg, 20ms pacing, collector, fault-latch & console reset drain tests passed\n");
  return 0;
}
