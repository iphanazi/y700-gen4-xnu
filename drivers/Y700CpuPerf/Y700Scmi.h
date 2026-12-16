// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task C1): the SCMI performance protocol (0x13) over the CPUCP mailbox, polled, one message at a time, for Y700CpuPerf.
// Ported from reference A, yzddmr6/onepluspad-2pro-macos@403128f:drivers/soc/thermal/Scmi.h (itself from
// lenzhang/UniXNU-xiaomipad8pro@2438556, LICENSE), cut down to what a fixed level needs:
//   kept:      the shared-memory transport (Channel::call), the message header, PROTOCOL_VERSION / PROTOCOL_ATTRIBUTES (queryProtocol),
//              PERFORMANCE_DOMAIN_ATTRIBUTES + PERFORMANCE_DESCRIBE_LEVELS (describeDomain, parseLevels, addLevel), PERFORMANCE_LEVEL_GET,
//              PERFORMANCE_LEVEL_SET, fastestAtMost;
//   left out:  PROTOCOL_MESSAGE_ATTRIBUTES, PERFORMANCE_DESCRIBE_FASTCHANNEL and the fast channels (they would add MMIO windows the
//              firmware names at run time), PERFORMANCE_LIMITS_SET/GET, notifications, slowestAtLeast.
//   added:     Gate, the single choke point: Channel::call asks it before the first store to the channel, and a message it does not
//              admit is never written. It admits exactly the messages of the write list (docs/cpu-dvfs.md section 4).
// Pure C++ (no kernel headers), so that tests/scmi_test.cpp runs it against a model of the firmware on the build machine.
#ifndef Y700_SCMI_H
#define Y700_SCMI_H
#include <stddef.h>
#include <stdint.h>

namespace y700scmi {

// The tx channel (arm,scmi-shmem, 0x200 bytes): DEN0056 shared memory layout.
constexpr uint32_t kShmemBytes = 0x200;
constexpr uint32_t kChanStatus = 0x04, kChanFlags = 0x10, kLength = 0x14, kHeader = 0x18, kPayload = 0x1c;
constexpr uint32_t kStatusFree = 1u << 0, kStatusError = 1u << 1;
constexpr unsigned kPayloadWords = (kShmemBytes - kPayload) / 4;   // 121
constexpr unsigned kMaxInWords = 2;                                // no message of the list has more

constexpr uint8_t kProtocolPerf = 0x13;
enum : uint8_t {
  kVersion = 0x0,
  kAttributes = 0x1,
  kDomainAttributes = 0x3,
  kDescribeLevels = 0x4,
  kLevelSet = 0x7,
  kLevelGet = 0x8,
};
// PERFORMANCE_DOMAIN_ATTRIBUTES attributes
constexpr uint32_t kDomSetLevel = 1u << 30, kDomLevelIndexing = 1u << 25;

enum : int32_t {
  kErrBusy = -100,        // the channel never came free
  kErrTimeout = -101,     // no answer in replyWaitUs
  kErrChannel = -102,     // the channel's error bit
  kErrWrongAnswer = -103, // the answer's header is not our message's
  kErrShort = -104,       // fewer return words than the message has
  kErrNoChannel = -105,
  kErrGate = -106,        // Gate refused the message: nothing was written
  kErrDead = -107,        // an earlier transport failure: the channel is not used again this boot
};

inline const char *statusName(int32_t s)
{
  switch (s) {
    case 0: return "success";
    case -1: return "not supported";
    case -2: return "invalid parameters";
    case -3: return "denied";
    case -4: return "not found";
    case -5: return "out of range";
    case -6: return "busy";
    case -7: return "comms error";
    case -8: return "generic error";
    case -9: return "hardware error";
    case -10: return "protocol error";
    case kErrBusy: return "channel never free";
    case kErrTimeout: return "no answer";
    case kErrChannel: return "channel error";
    case kErrWrongAnswer: return "answer to another message";
    case kErrShort: return "short answer";
    case kErrNoChannel: return "no channel";
    case kErrGate: return "refused by the gate";
    case kErrDead: return "channel given up";
  }
  return "unknown status";
}

inline uint32_t header(uint8_t message, uint8_t protocol, uint32_t token)
{
  return uint32_t(message) | uint32_t(protocol) << 10 | (token & 0x3ff) << 18;
}

// ------------------------------------------------------------------------------------------------------------- the gate
constexpr unsigned kDomains = 2;          // domain 0 = cpu0-5 (MPIDR Aff2 0), domain 1 = cpu6-7 (Aff2 1): /cpus/cpu@*/power-domains "perf"
constexpr unsigned kMaxLevels = 32;

// What may be sent. Discovery messages (version, attributes, domain attributes, describe levels, level get) for domains 0 and 1 with
// exactly their word counts; LEVEL_SET only after allowSet(), only for domain 0 or 1, and only with a key that allowSet() listed for that
// domain (the boot level, the boost level and the levels between, every one at or below the build's ceiling: Y700CpuPerfHw.h).
struct Gate {
  bool setOpen = false;
  uint8_t keyCount[kDomains] = {};
  uint32_t keys[kDomains][kMaxLevels] = {};

  void allowSet(unsigned domain, const uint32_t *k, unsigned n)
  {
    if (domain >= kDomains) return;
    if (n > kMaxLevels) n = kMaxLevels;
    for (unsigned i = 0; i < n; ++i) keys[domain][i] = k[i];
    keyCount[domain] = uint8_t(n);
    setOpen = true;
  }
  bool admits(uint8_t protocol, uint8_t message, const uint32_t *in, unsigned words) const
  {
    if (protocol != kProtocolPerf || words > kMaxInWords || (words && !in)) return false;
    switch (message) {
      case kVersion:
      case kAttributes: return words == 0;
      case kDomainAttributes:
      case kLevelGet: return words == 1 && in[0] < kDomains;
      case kDescribeLevels: return words == 2 && in[0] < kDomains && in[1] < kMaxLevels;
      case kLevelSet:
        if (!setOpen || words != 2 || in[0] >= kDomains) return false;
        for (unsigned i = 0; i < keyCount[in[0]]; ++i)
          if (keys[in[0]][i] == in[1]) return true;
        return false;
      default: return false;
    }
  }
};

// ------------------------------------------------------------------------------------------------------------- transport
// The kext's access to the channel (offsets within the tx section) and the doorbell; timing from the caller.
struct Io {
  void *context;
  uint32_t (*read)(void *context, uint32_t offset);
  void (*write)(void *context, uint32_t offset, uint32_t value);
  void (*ring)(void *context);                 // the doorbell (after a barrier)
  uint64_t (*nowUs)(void *context);
  void (*pause)(void *context, uint32_t us);   // short wait while polling
};

class Channel {
 public:
  Io io{};
  Gate gate{};
  uint32_t freeWaitUs = 10000, replyWaitUs = 100000;   // reference A: 50 ms; the tablet answered in up to about 40 ms (2026-12-13), so 100
  uint32_t messages = 0, failures = 0, maxUs = 0, refused = 0, resyncs = 0;
  int32_t lastError = 0;                       // a transport failure: sticky until resync()

  bool ready() const { return io.read && io.write && io.ring && io.nowUs && io.pause; }

  // One command of protocol 0x13: in[0..inWords); on return *outWords (at most what it was) return words after the status in out.
  // The SCMI status, or one of kErr*.
  int32_t call(uint8_t message, const uint32_t *in, unsigned inWords, uint32_t *out, unsigned *outWords)
  {
    unsigned room = outWords ? *outWords : 0;
    if (outWords) *outWords = 0;
    if (!ready()) return kErrNoChannel;
    if (lastError) return kErrDead;
    if (!gate.admits(kProtocolPerf, message, in, inWords)) { ++refused; return kErrGate; }   // before any store
    const uint64_t start = io.nowUs(io.context);
    const uint32_t h = header(message, kProtocolPerf, token_++);
    int32_t result = 0;
    if (!waitFree(start, freeWaitUs)) {
      result = kErrBusy;
    } else {
      io.write(io.context, kChanStatus, 0);   // ours now: not free, no error
      io.write(io.context, kChanFlags, 0);    // polled: no completion interrupt
      io.write(io.context, kLength, 4 + 4 * inWords);
      io.write(io.context, kHeader, h);
      for (unsigned i = 0; i < inWords; ++i) io.write(io.context, kPayload + 4 * i, in[i]);
      io.ring(io.context);
      if (!waitFree(io.nowUs(io.context), replyWaitUs)) {
        result = kErrTimeout;
      } else if (io.read(io.context, kChanStatus) & kStatusError) {
        result = kErrChannel;
      } else if (io.read(io.context, kHeader) != h) {
        result = kErrWrongAnswer;
      } else {
        const uint32_t length = io.read(io.context, kLength);   // header + status + return words: 8 .. 488, whole words
        if (length < 8 || length > kShmemBytes - kHeader || length % 4) {
          result = kErrShort;
        } else {
          unsigned got = (length - 8) / 4;
          if (got > room) got = room;
          for (unsigned i = 0; i < got; ++i) out[i] = io.read(io.context, kPayload + 4 + 4 * i);
          if (outWords) *outWords = got;
          result = int32_t(io.read(io.context, kPayload));
        }
      }
    }
    const uint64_t us = io.nowUs(io.context) - start;
    ++messages;
    if (us > maxUs) maxUs = uint32_t(us);
    if (result != 0) ++failures;
    if (result <= kErrBusy && result >= kErrWrongAnswer) lastError = result;
    return result;
  }

  // After a transport failure: when the channel shows free again within waitUs (the firmware finished or dropped the message), use it
  // again; at most kMaxResyncs times a boot. Only the driver's restore path calls it.
  static constexpr uint32_t kMaxResyncs = 10;
  bool resync(uint32_t waitUs)
  {
    if (!lastError) return true;
    if (!ready() || resyncs >= kMaxResyncs) return false;
    if (!waitFree(io.nowUs(io.context), waitUs)) return false;
    ++resyncs;
    lastError = 0;
    return true;
  }

 private:
  bool waitFree(uint64_t from, uint32_t limitUs)
  {
    for (;;) {
      if (io.read(io.context, kChanStatus) & kStatusFree) return true;
      if (io.nowUs(io.context) - from >= limitUs) return false;
      io.pause(io.context, 10);
    }
  }
  uint32_t token_ = 0;
};

// ------------------------------------------------------------------------------------------------------------- perf domains
struct Level {
  uint32_t key;        // what LEVEL_SET takes and LEVEL_GET returns (the index in indexing mode, else the value)
  uint32_t value;      // performance level value
  uint32_t khz;        // indicative frequency (v4), else value scaled by sustained kHz / sustained level, else value
  uint32_t latencyUs;  // attributes [15:0]
};

struct Domain {
  char name[17];
  uint32_t attributes, rateLimitUs, sustainedKhz, sustainedLevel;
  bool indexing, canSet;
  bool exactKhz;           // every level came with its indicative frequency (v4): only then may a ceiling in kHz be applied
  uint8_t count;           // levels, slowest first
  Level levels[kMaxLevels];
  uint8_t sustained;       // index of the fastest level at or under the sustained frequency
};

struct Protocol {
  uint32_t version;        // major [31:16], minor [15:0]
  uint32_t domains;
};

inline int32_t queryProtocol(Channel &ch, Protocol &p)
{
  uint32_t out[4];
  unsigned n = 1;
  p = {};
  int32_t r = ch.call(kVersion, nullptr, 0, out, &n);
  if (r) return r;
  if (n < 1) return kErrShort;
  p.version = out[0];
  n = 4;
  r = ch.call(kAttributes, nullptr, 0, out, &n);
  if (r) return r;
  if (n < 1) return kErrShort;
  p.domains = out[0] & 0xffff;
  return 0;
}

// Insert one level, keeping them slowest first.
inline void addLevel(Domain &d, const Level &l)
{
  if (d.count >= kMaxLevels) return;
  unsigned j = d.count++;
  for (; j > 0 && d.levels[j - 1].khz > l.khz; --j) d.levels[j] = d.levels[j - 1];
  d.levels[j] = l;
}

// The levels of one DESCRIBE_LEVELS answer (out[0] = number of levels: returned [11:0], remaining [31:16]; then the entries).
// Returns the number of entries taken, or -1 when the answer is malformed. remaining is set from the answer.
inline int parseLevels(Domain &d, uint32_t version, const uint32_t *out, unsigned words, uint32_t &remaining)
{
  remaining = 0;
  if (words < 1) return -1;
  const unsigned entry = version >= 0x40000 ? 5 : 3;
  const unsigned returned = out[0] & 0xfff;
  remaining = out[0] >> 16;
  if (1 + returned * entry > words) return -1;
  if (returned > kMaxLevels - d.count) return -1;   // more levels than kept: malformed here, never silently dropped
  if (d.count == 0) d.exactKhz = entry == 5;
  for (unsigned i = 0; i < returned; ++i) {
    const uint32_t *e = out + 1 + i * entry;
    Level l{};
    l.value = e[0];
    l.latencyUs = e[2] & 0xffff;
    if (entry == 5 && e[3]) l.khz = e[3];
    else {
      d.exactKhz = false;
      const uint64_t k = d.sustainedLevel && d.sustainedKhz ? uint64_t(e[0]) * d.sustainedKhz / d.sustainedLevel : e[0];
      l.khz = k > 0xffffffffu ? 0xffffffffu : uint32_t(k);
    }
    l.key = (entry == 5 && d.indexing) ? e[4] : e[0];
    addLevel(d, l);
  }
  return int(returned);
}

inline int32_t describeDomain(Channel &ch, uint32_t version, uint32_t domain, Domain &d)
{
  d = {};
  uint32_t out[kPayloadWords];
  unsigned n = 8;
  int32_t r = ch.call(kDomainAttributes, &domain, 1, out, &n);
  if (r) return r;
  if (n < 4) return kErrShort;
  d.attributes = out[0];
  d.rateLimitUs = out[1] & 0xfffff;
  d.sustainedKhz = out[2];
  d.sustainedLevel = out[3];
  d.indexing = version >= 0x40000 && (d.attributes & kDomLevelIndexing);
  d.canSet = (d.attributes & kDomSetLevel) != 0;
  if (n >= 8)
    for (unsigned i = 0; i < 16; ++i) d.name[i] = char((out[4 + i / 4] >> (8 * (i % 4))) & 0xff);
  d.name[16] = 0;
  for (unsigned i = 0; i < 16; ++i)
    if (d.name[i] && (d.name[i] < 0x20 || d.name[i] > 0x7e)) d.name[i] = '?';   // printable for the log
  for (uint32_t index = 0;;) {                   // every page, complete: a malformed page or more than kMaxLevels levels is an error
    const uint32_t in[2] = {domain, index};
    n = kPayloadWords - 1;
    r = ch.call(kDescribeLevels, in, 2, out, &n);
    if (r) return r;
    uint32_t remaining = 0;
    const int got = parseLevels(d, version, out, n, remaining);
    if (got <= 0) return kErrShort;
    index += uint32_t(got);
    if (!remaining) break;
    if (index + remaining > kMaxLevels) return kErrShort;
  }
  if (!d.count) return kErrShort;
  for (unsigned i = 0; i < d.count; ++i)
    for (unsigned j = i + 1; j < d.count; ++j)
      if (d.levels[i].key == d.levels[j].key || d.levels[i].khz == d.levels[j].khz) return kErrShort;   // keys and frequencies unique
  d.sustained = uint8_t(d.count - 1);
  if (d.sustainedKhz) {
    d.sustained = 0;
    for (unsigned i = 0; i < d.count; ++i)
      if (d.levels[i].khz <= d.sustainedKhz) d.sustained = uint8_t(i);
  }
  return 0;
}

// The index of a level key; -1 when the domain has no such level.
inline int indexOfKey(const Domain &d, uint32_t key)
{
  for (unsigned i = 0; i < d.count; ++i)
    if (d.levels[i].key == key) return int(i);
  return -1;
}

inline int32_t levelGet(Channel &ch, const Domain &d, uint32_t domain, int &index)
{
  uint32_t out[1];
  unsigned n = 1;
  index = -1;
  const int32_t r = ch.call(kLevelGet, &domain, 1, out, &n);
  if (r) return r;
  if (n < 1) return kErrShort;
  index = indexOfKey(d, out[0]);
  return 0;
}

inline int32_t levelSet(Channel &ch, const Domain &d, uint32_t domain, unsigned index)
{
  if (index >= d.count) return -2;
  const uint32_t in[2] = {domain, d.levels[index].key};
  unsigned n = 0;
  return ch.call(kLevelSet, in, 2, nullptr, &n);
}

// The fastest level at or under khz; -1 when even the slowest is faster (reference A returns 0 there, which could be above khz).
inline int fastestAtMost(const Domain &d, uint32_t khz)
{
  int found = -1;
  for (unsigned i = 0; i < d.count; ++i)
    if (d.levels[i].khz <= khz) found = int(i);
  return found;
}

}  // namespace y700scmi

#endif
