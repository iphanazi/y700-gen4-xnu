// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700WifiDump.h (task WF5, docs/wifi-plan.md section 13): the readable text of the WLAN firmware's crash dump beyond its one-line
// failure reason, for the log. Reads the host's own copy of the dump (the segments reference A's WifiRddm.h gives the chip before its
// boot) through the caller's copy(to, from, bytes); never writes the segments, a register or the chip.
//
// Why. desk-wifi-join-m1c's dumps (build host tablet-logs, 2026-12-14) end at +0x47d7c4 in 9 segments of 512 KiB: the PHYA, PHYB and
// AUX M3 regions and their *_DBG_DUMP files (+0x47d7c4..+0x5237c4) never arrived. WF5's core gives the chip 12 segments
// (Y700WifiRddm.h: 6 MiB, the whole layout and 0xdc83c bytes to spare), and this prints what those files say.
//
// What is printed, in this order (the most useful first; each string at most kRddmStringBytes characters, white space folded,
// the chip's serial number masked as WifiRddm.h does, a string already printed not printed again):
//   1-3. PHYA_DBG_DUMP, PHYB_DBG_DUMP, AUX_DBG_DUMP: every readable string, in order (the radio controllers' own debug text);
//   4.   Q6-SRAM around the failure reason (the SFR's device address inside Q6-SRAM, 16 KiB each side): the strings that read like an
//        error or carry filled-in values first, then the rest in order (no format strings);
//   5-7. PHYA-M3, PHYB-M3, AUX-M3: the same rule;
//   8.   all of Q6-SRAM: only strings with one of WifiRddm.h's error words (a filled-in value ranks them higher), the strongest first.
// "Readable": a run of at least kY700DumpMinRun printable bytes with at least 4 letters, a third of it letters and 4 different
// characters (so code bytes and fill patterns are left out). A string repeated (here or in an earlier plan) takes no place.
// Privacy (the core's rule: no network's name, key or address in the log; Codex WF5 rounds 1-2 P0): a string that names a secret
// (ssid, psk, pass, pmk, key= or key: with any spacing, secret, credential, token) is dropped whole; anything that reads as a MAC
// address (aa:bb:cc:dd:ee:ff, aa-bb-..., aabb.ccdd.eeff) or a run of 12 or more hex digits is masked; network names are masked by the
// caller's clean() before a string is compared or kept (y700MaskName: the profile's and the scan list's). The passphrase is never on
// the tablet (the profile holds the PMK, which only the supplicant in user space reads; the firmware gets binary keys). The text is
// the firmware's own memory, so this lowers the risk of an address or a name in the log, it cannot prove absence. Each file has
// its own cap (y700DumpPlanSpecs), and the whole report has `budget` lines: kY700DumpLines for a boot's first crash,
// kY700DumpLaterLines after it (the restarts' crashes are alike; the console must not drown). Every file gets one summary line
// (how much was read, how many strings, how many shown) beside that.
#pragma once
#include <stdint.h>
#include "WifiRddm.h"
#include "Y700WifiRddm.h"

namespace pianowifi {

constexpr uint32_t kY700DumpLines = 96, kY700DumpLaterLines = 12, kY700DumpMinRun = 10, kY700DumpPlans = 8;
constexpr uint32_t kY700DumpSfrWindow = 16 * 1024;
enum Y700DumpMode : uint32_t { kY700DumpAll = 0, kY700DumpRanked = 1, kY700DumpStrong = 2 };
struct Y700DumpPlanSpec {
  const char *label, *file;   // the file's description in the dump's header
  uint32_t mode, cap;
};
// The plans in print order (see the head of this file).
inline const Y700DumpPlanSpec *y700DumpPlanSpecs()
{
  static const Y700DumpPlanSpec specs[kY700DumpPlans] = {
      {"PHYA_DBG_DUMP", "PHYA_DBG_DUMP", kY700DumpAll, 12},   {"PHYB_DBG_DUMP", "PHYB_DBG_DUMP", kY700DumpAll, 12},
      {"AUX_DBG_DUMP", "AUX_DBG_DUMP", kY700DumpAll, 8},      {"Q6-SRAM near the SFR", "Q6-SRAM", kY700DumpRanked, 12},
      {"PHYA-M3", "PHYA-M3", kY700DumpRanked, 8},             {"PHYB-M3", "PHYB-M3", kY700DumpRanked, 8},
      {"AUX-M3", "AUX-M3", kY700DumpRanked, 6},               {"Q6-SRAM", "Q6-SRAM", kY700DumpStrong, 24},
  };
  return specs;
}

struct Y700DumpLine {
  uint64_t at = 0;              // the string's offset inside its file
  uint32_t plan = 0, score = 0;
  char text[kRddmStringBytes + 1] = {};
};
struct Y700DumpPlan {
  int32_t file = -1;            // the header's entry, -1 when the dump has none of that description
  uint64_t from = 0, bytes = 0; // the part read (dump offsets), inside the segments
  uint32_t strings = 0, shown = 0, duplicates = 0, dropped = 0;   // dropped: named a secret
};
struct Y700DumpText {
  Y700DumpPlan plan[kY700DumpPlans];
  Y700DumpLine line[kY700DumpLines];
  uint32_t lines = 0, budget = 0;
  uint64_t read = 0;            // bytes copied out of the segments
  Y700DumpLine pick[24], filler[24];   // one plan's choice (here, not on the ladder's small kernel stack)
};

namespace y700dumpdetail {
using rddmdetail::printable;
inline bool same(const char *a, const char *b)
{
  while (*a && *a == *b) ++a, ++b;
  return *a == *b;
}
inline bool letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
inline bool hexDigit(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
// A run worth reading: 4 letters at least, a third of it letters, 4 different characters.
inline bool wordy(const char *s, uint32_t n)
{
  uint32_t letters = 0, distinct = 0;
  bool seen[128] = {};
  for (uint32_t i = 0; i < n; ++i) {
    const uint8_t c = uint8_t(s[i]) & 0x7fu;
    if (letter(char(c))) ++letters;
    if (!seen[c]) seen[c] = true, ++distinct;
  }
  return letters >= 4 && letters * 3 >= n && distinct >= 4;
}
// A filled-in value: "=" or ": " followed by a digit, or "0x" followed by a hex digit (a format string has '%' instead).
inline bool filled(const char *s)
{
  for (const char *t = s; *t; ++t) {
    if ((t[0] == '=' && t[1] >= '0' && t[1] <= '9') || (t[0] == ':' && t[1] == ' ' && t[2] >= '0' && t[2] <= '9')) return true;
    if (t[0] == '0' && (t[1] == 'x' || t[1] == 'X') && hexDigit(t[2])) return true;
  }
  return false;
}
inline bool format(const char *s)
{
  for (const char *t = s; *t; ++t)
    if (*t == '%') return true;
  return false;
}
// How useful a string is: 0 a format string or plain text, else WifiRddm.h's error words (2 strong, 1 weak) times 2, plus 1 for a
// filled-in value.
inline uint32_t score(const char *s)
{
  if (format(s)) return 0;
  return rddmdetail::errorScore(s) * 2u + (filled(s) ? 1u : 0u);
}
inline char lower(char c) { return c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : c; }
inline bool has(const char *s, const char *word)
{
  for (const char *t = s; *t; ++t) {
    const char *a = t, *b = word;
    while (*a && *b && lower(*a) == *b) ++a, ++b;
    if (!*b) return true;
  }
  return false;
}
// `word` (lower case) in `s` with any white space between its letters skipped (so "key = x" reads "key="), over the whole string
// (no buffer: the failure reason is 200 characters, Codex WF5 round 3).
inline bool hasSqueezed(const char *s, const char *word)
{
  auto blank = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
  for (const char *t = s; *t; ++t) {
    if (blank(*t)) continue;
    const char *a = t, *b = word;
    while (*a && *b) {
      if (blank(*a)) {
        ++a;
        continue;
      }
      if (lower(*a) != *b) break;
      ++a, ++b;
    }
    if (!*b) return true;
  }
  return false;
}
// A string that names a secret is never printed: the words below, white space inside them ignored.
inline bool secretWord(const char *s)
{
  static const char *const words[] = {"ssid", "psk", "pass", "pmk", "key=", "key:", "secret", "credential", "token"};
  for (const char *w : words)
    if (hasSqueezed(s, w)) return true;
  return false;
}
// `n` hex digits at s[at] (all of them there).
inline bool hexRun(const char *s, uint32_t at, uint32_t n)
{
  for (uint32_t k = 0; k < n; ++k)
    if (!s[at + k] || !hexDigit(s[at + k])) return false;
  return true;
}
// Addresses and keys masked in place, at every position (no skipping, Codex WF5 round 2): six hex pairs joined by ':' or '-'
// (aa:bb:cc:dd:ee:ff), three hex quads joined by '.' (aabb.ccdd.eeff), and runs of 12 or more hex digits.
inline void scrub(char *s)
{
  for (uint32_t i = 0; s[i]; ++i) {
    bool mac = true;
    for (uint32_t g = 0; g < 6 && mac; ++g) {
      mac = hexRun(s, i + 3 * g, 2);
      if (mac && g < 5) mac = s[i + 3 * g + 2] == ':' || s[i + 3 * g + 2] == '-';
    }
    if (mac) {
      for (uint32_t k = 0; k < 17; ++k)
        if (s[i + k] != ':' && s[i + k] != '-') s[i + k] = '-';
      continue;
    }
    bool dotted = true;
    for (uint32_t g = 0; g < 3 && dotted; ++g) {
      dotted = hexRun(s, i + 5 * g, 4);
      if (dotted && g < 2) dotted = s[i + 5 * g + 4] == '.';
    }
    if (dotted) {
      for (uint32_t k = 0; k < 14; ++k)
        if (s[i + k] != '.') s[i + k] = '-';
      continue;
    }
    uint32_t n = 0;
    while (s[i + n] && hexDigit(s[i + n])) ++n;
    if (n >= 12)
      for (uint32_t k = 0; k < n; ++k) s[i + k] = '-';
  }
}
inline int32_t fileOf(const RddmReport &rep, const char *description)
{
  for (uint32_t i = 0; i < rep.files && i < kRddmMaxFiles; ++i)
    if (same(rep.file[i].description, description)) return int32_t(i);
  return -1;
}

// Every printable run of at least kY700DumpMinRun bytes in [from, from + bytes) of the dump: sink(offset, text, kept) with the first
// kRddmStringBytes characters NUL-terminated. Returns the bytes read.
template <class Copy, class Sink>
inline uint64_t runs(const Rddm &r, uint64_t from, uint64_t bytes, uint8_t *scratch, Copy copy, Sink sink)
{
  char run[kRddmStringBytes + 1];
  uint32_t length = 0, kept = 0;
  uint64_t runAt = 0, done = 0;
  auto end = [&]() {
    if (length >= kY700DumpMinRun) {
      run[kept] = 0;
      sink(runAt, run, kept);
    }
    length = kept = 0;
  };
  while (done < bytes) {
    const uint32_t want = bytes - done < kRddmScratchBytes ? uint32_t(bytes - done) : kRddmScratchBytes;
    const uint32_t got = rddmRead(r, from + done, scratch, want, copy);
    if (!got) break;
    for (uint32_t i = 0; i < got; ++i) {
      if (printable(scratch[i])) {
        if (!length) runAt = from + done + i;
        if (kept < kRddmStringBytes) run[kept++] = char(scratch[i]);
        ++length;
      } else {
        end();
      }
    }
    done += got;
  }
  end();
  return done;
}
}  // namespace y700dumpdetail

// The report: `rep` is rddmDecode's (the header's files), `budget` the most lines (kY700DumpLines or kY700DumpLaterLines).
// Nothing is printed here; the caller prints out.plan[] and out.line[].
// `clean(text)` is the caller's own masking (the network names), applied to every string before it is compared or kept.
template <class Copy, class Clean>
inline void y700DumpText(const Rddm &r, const RddmReport &rep, uint8_t *scratch, Copy copy, uint32_t serial, uint32_t budget,
                         Y700DumpText &out, Clean clean)
{
  using namespace y700dumpdetail;
  static_assert(__is_trivially_copyable(Y700DumpText), "cleared bytewise");
  __builtin_memset(static_cast<void *>(&out), 0, sizeof out);
  out.budget = budget < kY700DumpLines ? budget : kY700DumpLines;
  for (auto &p : out.plan) p.file = -1;
  if (!r.segments || !scratch || !rep.header) return;
  const uint64_t total = uint64_t(r.segments) * r.segBytes;
  const Y700DumpPlanSpec *specs = y700DumpPlanSpecs();
  // the failure reason's device address, for plan 4's window
  const int32_t sfr = rep.reasonFile;
  for (uint32_t k = 0; k < kY700DumpPlans; ++k) {
    const Y700DumpPlanSpec &spec = specs[k];
    Y700DumpPlan &p = out.plan[k];
    p.file = fileOf(rep, spec.file);
    if (p.file < 0) continue;
    const RddmFile &f = rep.file[p.file];
    if (f.offset >= total) continue;
    p.from = f.offset;
    p.bytes = f.size < total - f.offset ? f.size : total - f.offset;
    if (k == 3) {   // Q6-SRAM near the SFR: only when the SFR's device address lies inside Q6-SRAM's
      const bool inside = sfr >= 0 && rep.file[sfr].base >= f.base && rep.file[sfr].base - f.base < f.size;
      if (!inside) {
        p.bytes = 0;
        continue;
      }
      const uint64_t at = rep.file[sfr].base - f.base, lo = at > kY700DumpSfrWindow ? at - kY700DumpSfrWindow : 0;
      const uint64_t hi = at + kY700DumpSfrWindow < f.size ? at + kY700DumpSfrWindow : f.size;
      p.from = f.offset + lo;
      p.bytes = p.from < total ? (hi - lo < total - p.from ? hi - lo : total - p.from) : 0;
    }
    if (!p.bytes) continue;
    // the picks: All keeps the first `cap` in order; Ranked and Strong keep the `cap` best (score, then order), Ranked filling up
    // with unscored, non-format strings in order, Strong never
    Y700DumpLine *const pick = out.pick, *const filler = out.filler;
    uint32_t picks = 0, fill = 0;
    const uint32_t cap = spec.cap < 24 ? spec.cap : 24;
    out.read += runs(r, p.from, p.bytes, scratch, copy, [&](uint64_t at, const char *run, uint32_t kept) {
      if (!wordy(run, kept)) return;
      ++p.strings;
      Y700DumpLine l;
      l.at = at - f.offset;
      l.plan = k;
      rddmdetail::text(reinterpret_cast<const uint8_t *>(run), kept, l.text, sizeof l.text);
      if (secretWord(l.text)) {
        ++p.dropped;
        return;
      }
      rddmMask(l.text, serial);
      scrub(l.text);
      clean(l.text);
      if (!l.text[0]) return;
      // a repeat (already printed, or already picked in this plan) takes no place (Codex WF5 round 1 P2)
      bool dup = false;
      for (uint32_t j = 0; j < out.lines && !dup; ++j) dup = same(out.line[j].text, l.text);
      for (uint32_t j = 0; j < picks && !dup; ++j) dup = same(pick[j].text, l.text);
      for (uint32_t j = 0; j < fill && !dup; ++j) dup = same(filler[j].text, l.text);
      if (dup) {
        ++p.duplicates;
        return;
      }
      if (spec.mode == kY700DumpAll) {
        if (picks < cap) pick[picks++] = l;
        return;
      }
      l.score = score(l.text);
      if (l.score == 0 || (spec.mode == kY700DumpStrong && l.score < 2)) {
        if (spec.mode == kY700DumpRanked && !format(l.text) && fill < cap) filler[fill++] = l;
        return;
      }
      if (picks < cap) {
        pick[picks++] = l;
        return;
      }
      uint32_t worst = 0;   // the lowest score, the latest among equals
      for (uint32_t i = 1; i < picks; ++i)
        if (pick[i].score <= pick[worst].score) worst = i;
      if (l.score > pick[worst].score) pick[worst] = l;
    });
    if (spec.mode != kY700DumpAll)   // the best first, then in order (insertion sort: at most 24)
      for (uint32_t i = 1; i < picks; ++i)
        for (uint32_t j = i; j > 0 && (pick[j].score > pick[j - 1].score ||
                                       (pick[j].score == pick[j - 1].score && pick[j].at < pick[j - 1].at)); --j) {
          const Y700DumpLine t = pick[j];
          pick[j] = pick[j - 1];
          pick[j - 1] = t;
        }
    for (uint32_t i = 0; i < fill && picks < cap; ++i) pick[picks++] = filler[i];
    for (uint32_t i = 0; i < picks && out.lines < out.budget; ++i) {
      bool dup = false;   // a guard only: every pick and filler was checked against the printed lines when taken
      for (uint32_t j = 0; j < out.lines && !dup; ++j) dup = same(out.line[j].text, pick[i].text);
      if (dup) continue;
      out.line[out.lines++] = pick[i];
      ++p.shown;
    }
  }
}

// A network's name out of one string (the firmware keeps the access points it heard in its memory): every occurrence of `name`
// (`length` bytes) is overwritten with '-', compared as the text was made (white space runs as one space, as rddmdetail::text
// folds them; the name's ends trimmed). A name of 1 or 2 bytes only where it stands alone (no letter or digit beside it), else
// every short name would mask common letters. The caller passes the profile's name and each name of the scan list (the core's own
// rule: names and addresses are never logged). Returns how many were masked.
inline uint32_t y700MaskName(char *t, const uint8_t *name, uint32_t length)
{
  using y700dumpdetail::letter;
  if (!t || !name || !length) return 0;
  uint8_t folded[kRddmStringBytes + 1];
  uint32_t n = 0;
  bool space = true;
  for (uint32_t i = 0; i < length && n < kRddmStringBytes; ++i) {
    const uint8_t c = name[i] == '\t' || name[i] == '\r' || name[i] == '\n' ? uint8_t(' ') : name[i];
    if (c == ' ' && space) continue;
    folded[n++] = c;
    space = c == ' ';
  }
  while (n && folded[n - 1] == ' ') --n;
  if (!n) return 0;
  auto word = [&](char c) { return letter(c) || (c >= '0' && c <= '9'); };
  uint32_t masked = 0;
  for (uint32_t at = 0; t[at]; ++at) {
    uint32_t k = 0;
    while (k < n && t[at + k] && uint8_t(t[at + k]) == folded[k]) ++k;
    if (k != n) continue;
    if (n < 3 && ((at && word(t[at - 1])) || word(t[at + n]))) continue;
    for (uint32_t j = 0; j < n; ++j) t[at + j] = '-';
    ++masked;
  }
  return masked;
}
inline uint32_t y700DumpMask(Y700DumpText &out, const uint8_t *name, uint32_t length)
{
  uint32_t masked = 0;
  for (uint32_t i = 0; i < out.lines; ++i) masked += y700MaskName(out.line[i].text, name, length);
  return masked;
}

// The same privacy rule for reference A's own crash text (its failure reason, its first-segment strings, the header's file names and
// descriptions, WifiRddm.h): a string naming a secret is replaced (and says so), addresses and long hex runs are masked; the
// caller masks the network names (y700MaskName) as for the dump's text.
// `room`: the buffer's size (the replacement is cut to it: a file name holds 20 characters, Codex WF5 round 3).
inline void y700DumpScrub(char *text, uint32_t room)
{
  if (!text || !room) return;
  if (y700dumpdetail::secretWord(text)) {
    const char said[] = "(withheld: it names a secret)";
    uint32_t i = 0;
    for (; i + 1 < room && said[i]; ++i) text[i] = said[i];
    text[i] = 0;
    return;
  }
  y700dumpdetail::scrub(text);
}

}  // namespace pianowifi
