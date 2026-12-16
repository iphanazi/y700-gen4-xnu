// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit test for Y700PmicReset.h. The header is compiled unmodified; its register accessors land
// in a model of the SPMI PMIC arbiter v7 with one PMIC GPIO peripheral behind it. Mappings get fake
// virtual addresses, so any access outside a live mapping is caught instead of reading memory.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <array>
#include <functional>
#include <set>
#include <string>
#include <vector>

#include <Y700PmicReset.h>  // <>: the script chooses which copy

using namespace y700usb;

namespace {

// Written out here, not taken from the header, so that a wrong constant there is noticed.
constexpr uint64_t kCore = 0x0c400000, kCnfg = 0x0c42d000, kObs = 0x0c440000, kChnl = 0x0c500000;
constexpr uint32_t kPpidEntry = 0x88d00;
constexpr uint32_t kReadOp = 1u << 27, kWriteOp = 0;
constexpr std::array<uint8_t, 6> kPins = {0x40, 0x41, 0x42, 0x44, 0x45, 0x46};
constexpr std::array<uint8_t, 6> kFirmware = {0x00, 0x03, 0x04, 0x01, 0x03, 0x91};
constexpr std::array<uint8_t, 6> kReleased = {0x02, 0x01, 0x05, 0x80, 0x02, 0x80};

int failures = 0;
std::string context;
#define CHECK(cond)                                                                        \
  do {                                                                                     \
    if (!(cond)) {                                                                         \
      ++failures;                                                                          \
      printf("FAIL %s:%d: %s [%s]\n", "pmic_reset_host.cpp", __LINE__, #cond, context.c_str()); \
    }                                                                                      \
  } while (0)

struct Event {
  enum Kind { kLoad, kStore, kBarrier, kDelay, kMap, kUnmap } kind;
  uint64_t phys;
  uint32_t value;
};
struct Mapping {
  uint64_t phys, bytes;
  uint32_t options;
  uintptr_t va;
  bool live;
  IOMemoryMap object;
};
struct RegWriteRecord {
  uint8_t reg, value;
  bool operator==(const RegWriteRecord &o) const { return reg == o.reg && value == o.value; }
};
using Writes = std::vector<RegWriteRecord>;

// Command state of one channel.
struct Channel {
  uint32_t writeData = 0, readData = 0, finalStatus = 0;
  bool dataPending = false;
  uint32_t pollsLeft = 0;  // status reads that still return "busy"
};

struct Fault {
  uint32_t status = 0;     // error status to report, or 0
  bool hang = false;       // never reports done
};

struct Sim {
  // Set up by a test.
  uint32_t version = 0x70000000, features = 8;
  std::array<uint32_t, 1024> table{}, owners{};
  std::array<uint8_t, 256> pmic{};
  uint32_t apid = 5;                     // the APID whose channels may be used
  uint32_t busyPolls = 2;                // busy status reads before a command finishes
  std::set<uint32_t> failMap;            // 1-based map calls that fail
  std::set<uint32_t> failDescriptor;     // 1-based withRange calls that fail
  std::set<uint32_t> corrupt;            // 1-based PMIC writes that store a wrong byte
  std::function<Fault(uint32_t)> readFault, writeFault;  // by 1-based command number

  // Recorded.
  std::vector<Event> events;
  std::vector<Mapping *> maps;
  uint32_t mapCalls = 0, descriptorCalls = 0;
  int liveDescriptors = 0, liveMaps = 0;
  std::vector<uint8_t> reads;            // registers read through the observer
  Writes writes;                         // PMIC writes in order
  Channel observer, writer;

  ~Sim() {
    for (Mapping *m : maps) delete m;
  }
  uint64_t obsChannel() const { return kObs + 0x20ull * apid; }
  uint64_t chnlPage() const { return kChnl + 0x1000ull * apid; }

  Mapping *lookup(uintptr_t va) {
    for (Mapping *m : maps)
      if (m->live && va >= m->va && va + 4 <= m->va + m->bytes) return m;
    return nullptr;
  }
};
Sim *sim;

[[noreturn]] void fatal(const char *what, uint64_t value) {
  printf("FAIL %s 0x%llx [%s]\n", what, (unsigned long long)value, context.c_str());
  exit(1);
}

uint32_t channelStatus(Channel &c) {
  if (c.pollsLeft != 0) {
    if (c.pollsLeft != ~0u) --c.pollsLeft;
    return 0;
  }
  return c.finalStatus;
}
void startCommand(Channel &c, const Fault &fault) {
  c.pollsLeft = fault.hang ? ~0u : sim->busyPolls;
  c.finalStatus = fault.status != 0 ? fault.status : 1u;
}

}  // namespace

uint32_t y700usb::pmicio::load32(const volatile uint32_t *reg) {
  const uintptr_t va = reinterpret_cast<uintptr_t>(reg);
  Mapping *m = sim->lookup(va);
  if (m == nullptr || (va & 3) != 0) fatal("load outside a live mapping", va);
  const uint64_t phys = m->phys + (va - m->va);
  uint32_t value = 0;
  if (phys == kCore) value = sim->version;
  else if (phys == kCore + 4) value = sim->features;
  else if (phys >= kCore + 0x2000 && phys < kCore + 0x3000) value = sim->table[(phys - kCore - 0x2000) / 4];
  else if (phys >= kCnfg && phys < kCnfg + 0x1000) value = sim->owners[(phys - kCnfg) / 4];
  else if (phys == sim->obsChannel() + 0x08) value = channelStatus(sim->observer);
  else if (phys == sim->obsChannel() + 0x18) value = sim->observer.readData;
  else if (phys == sim->chnlPage() + 0x08) value = channelStatus(sim->writer);
  else fatal("unexpected load", phys);
  sim->events.push_back({Event::kLoad, phys, value});
  return value;
}

void y700usb::pmicio::store32(volatile uint32_t *reg, uint32_t value) {
  const uintptr_t va = reinterpret_cast<uintptr_t>(reg);
  Mapping *m = sim->lookup(va);
  if (m == nullptr || (va & 3) != 0) fatal("store outside a live mapping", va);
  const uint64_t phys = m->phys + (va - m->va);
  if ((m->options & kIOMapReadOnly) != 0) fatal("store to a read-only mapping", phys);
  sim->events.push_back({Event::kStore, phys, value});

  if (phys == sim->obsChannel()) {
    const uint8_t pin = uint8_t(value >> 4);
    if (value != (kReadOp | (uint32_t(pin) << 4))) fatal("bad observer command", value);
    sim->reads.push_back(pin);
    const uint32_t number = uint32_t(sim->reads.size());
    startCommand(sim->observer, sim->readFault ? sim->readFault(number) : Fault{});
    sim->observer.readData = 0xa5a5a500u | sim->pmic[pin];  // only the low byte is the result
  } else if (phys == sim->chnlPage() + 0x10) {
    sim->writer.writeData = value;
    sim->writer.dataPending = true;
  } else if (phys == sim->chnlPage()) {
    const uint8_t pin = uint8_t(value >> 4);
    if (value != (kWriteOp | (uint32_t(pin) << 4))) fatal("bad write command", value);
    if (!sim->writer.dataPending) fatal("write command without data", value);
    sim->writer.dataPending = false;
    const uint8_t byte = uint8_t(sim->writer.writeData);
    CHECK(sim->writer.writeData == byte);
    sim->writes.push_back({pin, byte});
    const uint32_t number = uint32_t(sim->writes.size());
    const Fault fault = sim->writeFault ? sim->writeFault(number) : Fault{};
    startCommand(sim->writer, fault);
    if (fault.status == 0 && !fault.hang)
      sim->pmic[pin] = sim->corrupt.count(number) != 0 ? uint8_t(byte ^ 0x10) : byte;
  } else {
    fatal("store outside the APID's command and data registers", phys);
  }
}

void y700usb::pmicio::barrier() { sim->events.push_back({Event::kBarrier, 0, 0}); }

void IODelay(unsigned microseconds) { sim->events.push_back({Event::kDelay, 0, microseconds}); }

IODeviceMemory *IODeviceMemory::withRange(IOPhysicalAddress start, IOPhysicalLength length) {
  if (sim->failDescriptor.count(++sim->descriptorCalls) != 0) return nullptr;
  ++sim->liveDescriptors;
  IODeviceMemory *memory = new IODeviceMemory;
  memory->start = start;
  memory->length = length;
  return memory;
}
IOMemoryMap *IODeviceMemory::map(IOOptionBits options) {
  if (sim->failMap.count(++sim->mapCalls) != 0) return nullptr;
  Mapping *m = new Mapping{start, length, options, 0x100000000u + 0x1000000u * sim->maps.size(), true, {}};
  m->object.id = uint32_t(sim->maps.size());
  sim->maps.push_back(m);
  ++sim->liveMaps;
  sim->events.push_back({Event::kMap, start, options});
  return &m->object;
}
void IODeviceMemory::release() {
  --sim->liveDescriptors;
  delete this;
}
IOVirtualAddress IOMemoryMap::getVirtualAddress() { return sim->maps[id]->va; }
void IOMemoryMap::release() {
  Mapping *m = sim->maps[id];
  if (!m->live) fatal("mapping released twice", m->phys);
  m->live = false;
  --sim->liveMaps;
  sim->events.push_back({Event::kUnmap, m->phys, 0});
}

namespace {

uint32_t count(Event::Kind kind) {
  uint32_t n = 0;
  for (const Event &e : sim->events) n += e.kind == kind;
  return n;
}
uint32_t countLoads(uint64_t phys) {
  uint32_t n = 0;
  for (const Event &e : sim->events) n += e.kind == Event::kLoad && e.phys == phys;
  return n;
}

// What has to hold after every call, whatever the outcome.
void checkInvariants() {
  CHECK(sim->liveMaps == 0);
  CHECK(sim->liveDescriptors == 0);
  for (const Mapping *m : sim->maps) {
    CHECK((m->options & kIOMapInhibitCache) != 0);
    CHECK((m->options & kIOMapAnywhere) != 0);
    const bool readOnly = (m->options & kIOMapReadOnly) != 0;
    if (m->phys == kCore) CHECK(m->bytes == 0x3000 && readOnly);
    else if (m->phys == kCnfg) CHECK(m->bytes == 0x4000 && readOnly);
    else if (m->phys == (sim->obsChannel() & ~0xfffull)) CHECK(m->bytes == 0x1000 && !readOnly);
    else if (m->phys == sim->chnlPage()) CHECK(m->bytes == 0x1000 && !readOnly);
    else CHECK(!"unexpected mapping");
  }
  for (size_t i = 0; i < sim->events.size(); ++i) {
    const Event &e = sim->events[i];
    if (e.kind == Event::kStore)
      CHECK(i + 1 < sim->events.size() && sim->events[i + 1].kind == Event::kBarrier);
    if (e.kind == Event::kDelay) CHECK(e.value == 1);
  }
}

PmicGpioState inspect() {
  const PmicGpioState state = inspectPtn3222Reset();
  checkInvariants();
  CHECK(sim->writes.empty());
  for (const Event &e : sim->events)
    if (e.kind == Event::kStore) CHECK(e.phys == sim->obsChannel());
  return state;
}

struct Result {
  bool ok;
  std::string reason;
  bool has(const char *text) const { return reason.find(text) != std::string::npos; }
};
Result release(const PmicGpioState &state) {
  const char *reason = nullptr;
  const bool ok = releasePtn3222Reset(state, &reason);
  checkInvariants();
  CHECK(reason != nullptr && reason[0] != '\0');
  return {ok, reason != nullptr ? reason : ""};
}

void setPins(const std::array<uint8_t, 6> &values) {
  for (size_t i = 0; i < kPins.size(); ++i) sim->pmic[kPins[i]] = values[i];
}
bool pinsAre(const std::array<uint8_t, 6> &values) {
  for (size_t i = 0; i < kPins.size(); ++i)
    if (sim->pmic[kPins[i]] != values[i]) return false;
  return true;
}
// The pin as a plausible firmware leaves it: enabled but not driving high.
void board(Sim &s) {
  sim = &s;
  s.table[s.apid] = kPpidEntry;
  s.pmic[0x04] = 0x10;
  s.pmic[0x05] = 0x13;
  setPins(kFirmware);
}
PmicGpioState probed(const std::array<uint8_t, 6> &values = kFirmware) {
  PmicGpioState st;
  st.spmiOk = st.found = st.regsRead = true;
  st.apid = sim->apid;
  st.owner = 0;
  st.type = 0x10;
  st.subtype = 0x13;
  memcpy(st.regs, values.data(), values.size());
  return st;
}

// A probe result that no longer matches the pin: the release has to take its own snapshot.
PmicGpioState outdated() { return probed({0x03, 0x00, 0x00, 0x00, 0x00, 0xff}); }

constexpr RegWriteRecord kDisable = {0x46, 0x11};
Writes programWrites() {
  Writes w = {kDisable};
  for (size_t i = 0; i < kPins.size(); ++i) w.push_back({kPins[i], kReleased[i]});
  return w;
}
Writes rollbackWrites() {
  Writes w = {kDisable};
  for (size_t i = 0; i < kPins.size(); ++i) w.push_back({kPins[i], kFirmware[i]});
  return w;
}
// The program sequence up to and including write n, then a whole rollback.
Writes failedAt(uint32_t n) {
  Writes w = programWrites();
  w.resize(n);
  for (const RegWriteRecord &r : rollbackWrites()) w.push_back(r);
  return w;
}

void testLimits() {
  for (uint32_t major = 0; major < 16; ++major) {
    context = "version " + std::to_string(major);
    Sim s;
    board(s);
    s.version = (major << 28) | 0x0fffffff;
    const PmicGpioState st = inspect();
    CHECK(st.spmiOk == (major == 7) && st.found == (major == 7) && st.regsRead == (major == 7));
    if (major != 7) CHECK(count(Event::kStore) == 0 && st.apid == ~0u && st.owner == ~0u);
  }
  for (const uint32_t channels : {0u, 1u, 2u, 1023u, 1024u, 1025u, 2047u}) {
    context = "channels " + std::to_string(channels);
    Sim s;
    s.apid = 0;
    board(s);
    s.features = 0xfffff800u | channels;
    const bool good = channels >= 1 && channels <= 1024;
    const PmicGpioState st = inspect();
    CHECK(st.spmiOk == good && st.found == good);
    uint32_t tableLoads = 0;
    for (const Event &e : s.events)
      tableLoads += e.kind == Event::kLoad && e.phys >= kCore + 0x2000 && e.phys < kCore + 0x3000;
    CHECK(tableLoads == (good ? channels : 0));
  }
}

void testLookup() {
  context = "no match";
  {
    Sim s;
    sim = &s;
    for (uint32_t i = 0; i < 8; ++i) s.table[i] = 0x88c00 + (i << 20);
    const PmicGpioState st = inspect();
    CHECK(st.spmiOk && !st.found && !st.regsRead && st.apid == ~0u && st.owner == ~0u);
    CHECK(s.mapCalls == 2 && count(Event::kStore) == 0);
  }
  context = "match beyond the channel count";
  {
    Sim s;
    s.apid = 8;
    board(s);
    const PmicGpioState st = inspect();
    CHECK(st.spmiOk && !st.found);
  }
  context = "last APID, unrelated bits set";
  {
    Sim s;
    s.apid = 1023;
    board(s);
    s.features = 1024;
    s.table[1023] = 0xfff000ffu | kPpidEntry;
    s.owners[1023] = 0xfffffff8u;
    const PmicGpioState st = inspect();
    CHECK(st.found && st.apid == 1023 && st.owner == 0 && st.regsRead);
    CHECK(s.maps.size() == 3 && s.maps[2]->phys == 0x0c447000);
    CHECK(release(st).ok && pinsAre(kReleased));
  }
  // Two matching entries, APIDs 2 and 5.
  struct Case { const char *name; uint32_t first, second; bool found; uint32_t apid, owner; };
  for (const Case &c : {Case{"EE 0 second", 3, 0, true, 5, 0}, Case{"EE 0 first", 0, 3, true, 2, 0},
                        Case{"both foreign", 3, 1, true, 2, 3}, Case{"both EE 0", 0, 0, false, 0, 0}}) {
    context = c.name;
    Sim s;
    s.apid = c.found ? c.apid : 5;
    board(s);
    s.table[2] = s.table[5] = kPpidEntry;
    s.owners[2] = c.first;
    s.owners[5] = c.second;
    const PmicGpioState st = inspect();
    CHECK(st.spmiOk && st.found == c.found && st.regsRead == c.found);
    if (c.found) CHECK(st.apid == c.apid && st.owner == c.owner);
    else CHECK(count(Event::kStore) == 0 && s.mapCalls == 2);
  }
  context = "two EE 0 entries around a foreign one";
  {
    Sim s;
    board(s);
    s.table[1] = s.table[3] = s.table[5] = kPpidEntry;
    s.owners[3] = 2;
    CHECK(!inspect().found);
  }
}

void testObserve() {
  const std::vector<uint8_t> order = {0x04, 0x05, 0x40, 0x41, 0x42, 0x44, 0x45, 0x46};
  context = "observe";
  {
    Sim s;
    board(s);
    const PmicGpioState st = inspect();
    CHECK(st.spmiOk && st.found && st.regsRead && st.apid == 5 && st.owner == 0);
    CHECK(st.type == 0x10 && st.subtype == 0x13);
    CHECK(memcmp(st.regs, kFirmware.data(), 6) == 0);
    CHECK(!st.released());
    CHECK(s.reads == order && count(Event::kStore) == 8);
    // core and cnfg are gone before the observer page is mapped.
    int live = 0;
    for (const Event &e : s.events) {
      if (e.kind == Event::kMap && e.phys == kObs) CHECK(live == 0);
      live += e.kind == Event::kMap ? 1 : e.kind == Event::kUnmap ? -1 : 0;
    }
  }
  for (uint32_t n = 1; n <= 8; ++n) {
    context = "observer read " + std::to_string(n) + " fails";
    Sim s;
    board(s);
    s.readFault = [n](uint32_t number) { return Fault{number == n ? 2u : 0u, false}; };
    const PmicGpioState st = inspect();
    CHECK(st.found && !st.regsRead && !st.released() && s.reads.size() == n);
  }
  context = "unexpected type is reported, not judged";
  {
    Sim s;
    board(s);
    s.pmic[0x04] = 0x55;
    s.pmic[0x05] = 0x66;
    const PmicGpioState st = inspect();
    CHECK(st.regsRead && st.type == 0x55 && st.subtype == 0x66);
  }
}

void testReleasedRule() {
  Sim s;
  board(s);
  for (uint32_t index = 0; index < 6; ++index)
    for (uint32_t value = 0; value < 256; ++value) {
      context = "released(): reg " + std::to_string(index) + " = " + std::to_string(value);
      PmicGpioState st = probed(kReleased);
      st.regs[index] = uint8_t(value);
      bool expected = true;
      if (index == 0) expected = (value % 8) == 1 || (value % 8) == 2;
      if (index == 3) expected = (value & 0x8f) == 0x80;
      if (index == 5) expected = value >= 0x80;
      CHECK(st.released() == expected);
    }
  context = "released(): validity";
  PmicGpioState st = probed(kReleased);
  st.regsRead = false;
  CHECK(!st.released());
  st = probed(kReleased);
  st.type = 0x11;
  CHECK(!st.released());
  st = probed(kReleased);
  st.subtype = 0x10;
  CHECK(!st.released());
  CHECK(!PmicGpioState().released());
}

void testPreconditions() {
  struct Case {
    const char *name, *text;
    bool ok;
    std::function<void(PmicGpioState &)> change;
  };
  const std::vector<Case> cases = {
    {"spmiOk false", "incomplete", false, [](PmicGpioState &s) { s.spmiOk = false; }},
    {"found false", "incomplete", false, [](PmicGpioState &s) { s.found = false; }},
    {"regsRead false", "incomplete", false, [](PmicGpioState &s) { s.regsRead = false; }},
    {"default state", "incomplete", false, [](PmicGpioState &s) { s = PmicGpioState(); }},
    {"owner 1", "EE 0", false, [](PmicGpioState &s) { s.owner = 1; }},
    {"owner 7", "EE 0", false, [](PmicGpioState &s) { s.owner = 7; }},
    {"owner before type", "EE 0", false, [](PmicGpioState &s) { s.owner = 2; s.type = 0; }},
    {"type", "type", false, [](PmicGpioState &s) { s.type = 0x11; }},
    {"subtype", "type", false, [](PmicGpioState &s) { s.subtype = 0x10; }},
    {"foreign but released", "EE 0", false,
     [](PmicGpioState &s) { s = probed(kReleased); s.owner = 3; }},
    {"already released", "already released", true, [](PmicGpioState &s) { s = probed(kReleased); }},
  };
  for (const Case &c : cases) {
    context = c.name;
    Sim s;
    board(s);
    PmicGpioState st = probed();
    c.change(st);
    const Result r = release(st);
    CHECK(r.ok == c.ok && r.has(c.text));
    CHECK(s.events.empty() && s.mapCalls == 0 && s.descriptorCalls == 0);
  }
}

void testSuccess() {
  context = "success";
  Sim s;
  board(s);
  const Result r = release(outdated());
  CHECK(r.ok && r.has("high") && r.has("verified"));
  CHECK(s.writes == programWrites());
  CHECK(pinsAre(kReleased));
  // Six snapshot reads, then one read-back of the same register per write.
  std::vector<uint8_t> reads(kPins.begin(), kPins.end());
  for (const RegWriteRecord &w : programWrites()) reads.push_back(w.reg);
  CHECK(s.reads == reads);
  // Exact store order: snapshot commands; then data, command, read-back command for each write.
  std::vector<std::pair<uint64_t, uint32_t>> expected, stores;
  for (const uint8_t reg : kPins) expected.push_back({s.obsChannel(), kReadOp | uint32_t(reg) << 4});
  for (const RegWriteRecord &w : programWrites()) {
    expected.push_back({s.chnlPage() + 0x10, w.value});
    expected.push_back({s.chnlPage(), uint32_t(w.reg) << 4});
    expected.push_back({s.obsChannel(), kReadOp | uint32_t(w.reg) << 4});
  }
  for (const Event &e : s.events)
    if (e.kind == Event::kStore) stores.push_back({e.phys, e.value});
  CHECK(stores == expected);
  CHECK(count(Event::kBarrier) == stores.size());

  context = "null reason";
  Sim again;
  board(again);
  CHECK(releasePtn3222Reset(probed(), nullptr));
  checkInvariants();
  CHECK(releasePtn3222Reset(probed(kReleased), nullptr));
  CHECK(!releasePtn3222Reset(PmicGpioState(), nullptr));

  context = "observe, release, observe";
  Sim whole;
  board(whole);
  CHECK(release(inspectPtn3222Reset()).ok);
  whole.writes.clear();
  CHECK(inspectPtn3222Reset().released());
  checkInvariants();
}

void testPolling() {
  context = "done on the last poll";
  {
    Sim s;
    board(s);
    s.busyPolls = 999;
    CHECK(inspect().regsRead);
    CHECK(countLoads(s.obsChannel() + 8) == 8 * 1000 && count(Event::kDelay) == 8 * 999);
  }
  context = "one poll too late";
  {
    Sim s;
    board(s);
    s.busyPolls = 1000;
    CHECK(!inspect().regsRead);
    CHECK(s.reads.size() == 1);
    CHECK(countLoads(s.obsChannel() + 8) == 1000 && countLoads(s.obsChannel() + 0x18) == 0);
    CHECK(count(Event::kDelay) == 999);
  }
  context = "write never completes";
  {
    Sim s;
    board(s);
    s.writeFault = [](uint32_t n) { return Fault{0, n == 3}; };
    const Result r = release(probed());
    CHECK(!r.ok && r.has("rollback verified") && s.writes == failedAt(3) && pinsAre(kFirmware));
    CHECK(countLoads(s.chnlPage() + 8) == 1000 + 9 * 3);
  }
  for (uint32_t status = 2; status < 16; ++status) {
    context = "observer status " + std::to_string(status);
    Sim s;
    board(s);
    s.busyPolls = 0;
    s.readFault = [status](uint32_t) { return Fault{status, false}; };
    CHECK(!inspect().regsRead);
    CHECK(countLoads(s.obsChannel() + 8) == 1 && countLoads(s.obsChannel() + 0x18) == 0);
    CHECK(count(Event::kDelay) == 0);

    context = "channel status " + std::to_string(status);
    Sim w;
    board(w);
    w.busyPolls = 0;
    w.writeFault = [status](uint32_t n) { return Fault{n == 1 ? status : 0u, false}; };
    const Result r = release(probed());
    CHECK(!r.ok && r.has("disabl") && r.has("rollback verified"));
    CHECK(countLoads(w.chnlPage() + 8) == 8 && count(Event::kDelay) == 0);
  }
}

void testSnapshotFailure() {
  for (uint32_t n = 1; n <= 6; ++n) {
    context = "snapshot read " + std::to_string(n);
    Sim s;
    board(s);
    s.readFault = [n](uint32_t number) { return Fault{number == n ? 8u : 0u, false}; };
    const Result r = release(probed());
    CHECK(!r.ok && r.has("snapshot") && s.writes.empty() && s.reads.size() == n);
  }
}

void testRollback() {
  for (uint32_t n = 1; n <= 7; ++n) {
    const char *step = n == 1 ? "disabl" : "mismatch";
    for (const std::string kind : {"corrupted", "refused", "read-back failed"}) {
      context = "write " + std::to_string(n) + " " + kind;
      Sim s;
      board(s);
      if (kind == "corrupted") s.corrupt = {n};
      if (kind == "refused") s.writeFault = [n](uint32_t w) { return Fault{w == n ? 4u : 0u, false}; };
      if (kind == "read-back failed")
        s.readFault = [n](uint32_t r) { return Fault{r == 6 + n ? 2u : 0u, false}; };
      const Result r = release(outdated());
      CHECK(!r.ok && r.has(step) && r.has("rollback verified") && !r.has("ROLLBACK FAILED"));
      CHECK(s.writes == failedAt(n));
      CHECK(pinsAre(kFirmware));
    }
  }
}

void testRollbackFailure() {
  for (uint32_t n = 1; n <= 7; ++n)
    for (uint32_t m = 1; m <= 7; ++m) {
      context = "write " + std::to_string(n) + " and rollback write " + std::to_string(m);
      Sim s;
      board(s);
      s.corrupt = {n, n + m};
      const Result r = release(outdated());
      CHECK(!r.ok && r.has(n == 1 ? "disabl" : "mismatch"));
      CHECK(r.has("ROLLBACK FAILED") && !r.has("rollback verified"));
      CHECK(s.writes == failedAt(n));  // every register is still visited
    }
  context = "nothing works after write 2";
  Sim s;
  board(s);
  s.writeFault = [](uint32_t n) { return Fault{n >= 2 ? 2u : 0u, false}; };
  const Result r = release(outdated());
  CHECK(!r.ok && r.has("ROLLBACK FAILED") && s.writes == failedAt(2));
}

void testMapFailures() {
  for (const bool descriptor : {false, true}) {
    for (const std::set<uint32_t> &fail : std::vector<std::set<uint32_t>>{{1}, {2}, {1, 2}, {3}}) {
      context = std::string("observe, ") + (descriptor ? "descriptor" : "map") + " failure " +
                std::to_string(*fail.begin()) + "/" + std::to_string(fail.size());
      Sim s;
      board(s);
      (descriptor ? s.failDescriptor : s.failMap) = fail;
      const PmicGpioState st = inspect();
      const bool located = fail.count(3) != 0;
      CHECK(st.spmiOk == located && st.found == located && !st.regsRead);
      if (!located) CHECK(st.apid == ~0u && st.owner == ~0u && count(Event::kLoad) == 0);
      CHECK(count(Event::kStore) == 0);
    }
    for (const std::set<uint32_t> &fail : std::vector<std::set<uint32_t>>{{1}, {2}, {1, 2}}) {
      context = std::string("release, ") + (descriptor ? "descriptor" : "map") + " failure " +
                std::to_string(*fail.begin()) + "/" + std::to_string(fail.size());
      Sim s;
      board(s);
      (descriptor ? s.failDescriptor : s.failMap) = fail;
      const Result r = release(probed());
      CHECK(!r.ok && r.has("map"));
      CHECK(count(Event::kStore) == 0 && count(Event::kLoad) == 0);
    }
  }
}

void group(const char *name, void (*test)()) {
  const int before = failures;
  test();
  printf("%s %s\n", failures == before ? "ok  " : "FAIL", name);
}

}  // namespace

// checkInvariants() runs after every call: mappings balanced and limited to the four allowed
// windows, core and cnfg read-only, a barrier after each store, a reason on each release path. The
// model itself stops the run at any access outside the APID's own registers.
int main() {
  group("arbiter version and channel count limits", testLimits);
  group("PPID lookup: no match, EE 0 preferred, two EE 0 entries refused", testLookup);
  group("observe: 8 reads in order, stops at the first failure", testObserve);
  group("released(): exactly the specified bits count", testReleasedRule);
  group("release preconditions: no hardware access, reason set", testPreconditions);
  group("release: exact store order and values, data before command, barriers", testSuccess);
  group("polling: 1000 reads at most, failure bits before done", testPolling);
  group("snapshot failure: nothing written", testSnapshotFailure);
  group("failure at each of the 7 writes: verified rollback in order", testRollback);
  group("failed rollback: ROLLBACK FAILED, all registers visited", testRollbackFailure);
  group("mapping failures: nothing stored, mappings released", testMapFailures);
  if (failures != 0) {
    printf("%d checks failed\n", failures);
    return 1;
  }
  printf("all passed\n");
  return 0;
}
