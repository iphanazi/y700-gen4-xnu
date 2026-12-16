// SPDX-License-Identifier: BSD-2-Clause-Patent
// tests/wifi_dp_host.cpp (task WF3, docs/wifi-plan.md section 11): the data path's transmit side as core.patch leaves it (WifiDp.h),
// in a model of the chip's registers and the DMA window (the same model as reference A's PianoWifi/tests/dp_host.cpp; its code is
// not used). Built twice by tests/wifi.sh: against the patched header (the checks) and against reference A's own (with --dump only),
// and the two --dump outputs must differ in exactly the bank value and the cookie field (WF3; the radio and the PMAC are pdev 0 / PMAC 0 as
// reference A's and Linux's, WF5, docs/wifi-plan.md section 13) and the idle ring's place and cookies (WF7): no register is new, none is gone.
// WF5: every transmit buffer's bus address is 128-byte aligned (ath12k 38055789d151: WCN7850's transmit IOVA; ours are 2048).
//   checks:  the station bank 0x204 written once, to bank 0's register; a frame's descriptor word for word (cookie = buffer + 1);
//            completions read back with cookies from 1 (cookie 0 and cookie 1024 refused, the buffer stays in flight); every buffer
//            in flight and back again through a reverse-order wrap; WF7: the idle link list with cookies that are never 0, programmed second.
//   --dump:  every register write of dpPlan + dpProgram + dpTxSetupPeer and the first descriptor's eight words, one per line.
#include "WifiDp.h"
#ifndef WIFI_DP_REFERENCE
#include "Y700WifiShadow.h"   // WF6
#include "WifiWlfw.h"          // WF6: the WLAN configuration with the list
#endif
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <vector>

using namespace pianowifi;
static int failures;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static void put(uint8_t *at, uint32_t v) { for (unsigned i = 0; i < 4; ++i) at[i] = uint8_t(v >> (8 * i)); }
static uint32_t get(const uint8_t *at) { uint32_t v = 0; for (unsigned i = 0; i < 4; ++i) v |= uint32_t(at[i]) << (8 * i); return v; }

struct Chip {
  std::map<uint32_t, uint32_t> regs;
  std::vector<std::pair<uint32_t, uint32_t>> writes;
  std::vector<uint32_t> reads;
};
static uint32_t chipRead(void *ctx, uint32_t a)
{
  auto &c = *static_cast<Chip *>(ctx);
  c.reads.push_back(a);
  auto it = c.regs.find(a);
  return it == c.regs.end() ? 0 : it->second;
}
static void chipWrite(void *ctx, uint32_t a, uint32_t v)
{
  auto &c = *static_cast<Chip *>(ctx);
  c.regs[a] = v;
  c.writes.push_back({a, v});
}

#ifndef WIFI_DP_REFERENCE
// WF6 (--shadow): PianoWifi.cpp's chipIoPointer once the firmware took the list: a listed register at its shadow register (BAR0
// 0x8fc + 4 i, recorded under that address), any other through the window as before.
static void chipPointer(void *ctx, uint32_t a, uint32_t v)
{
  const int i = y700ShadowIndex(a);
  chipWrite(ctx, i < 0 ? a : y700ShadowAt(i), v);
}
// Every pointer register our data path and copy engine update is in Linux's list (none falls back to the window).
static_assert(y700ShadowIndex(kDpTcl1R2) == 12 && y700ShadowIndex(kDpIdleLinkR2) == 19, "TCL 0 and the idle ring");
static_assert(y700ShadowIndex(kDpReo2Sw1R2 + 4) == 0 && y700ShadowIndex(kDpReo2Sw0R2 + 4) == 8, "REO2SW1 (Linux's REO_DST#0), REO2SW0");
static_assert(y700ShadowIndex(kDpWbm2Sw0R2 + 4) == 21 && y700ShadowIndex(kDpWbm2Sw0R2 + 3 * kDpWbm2SwR2Stride + 4) == 24, "WBM2SW0, WBM2SW3");
constexpr bool ceListed()
{
  for (const CeHostPipe &p : kCeHostPipes) {
    const uint32_t src = kUnitCe0Src + p.pipe * kCeUnitStride, dst = kUnitCe0Dst + p.pipe * kCeUnitStride;
    if (p.srcEntries && y700ShadowIndex(src + kCeR2Hp) < 0) return false;
    if (p.dstEntries && (y700ShadowIndex(dst + kCeR2Hp) < 0 || y700ShadowIndex(dst + kCeStatusR2Hp + 4) < 0)) return false;
  }
  return true;
}
static_assert(ceListed(), "every copy engine ring we update is in Linux's shadow list");
#endif

static std::vector<uint8_t> eapol(uint32_t length)
{
  std::vector<uint8_t> f(length, 0x5a);
  const uint8_t ap[6] = {0x3c, 0x52, 0xa1, 0x10, 0x20, 0x30}, own[6] = {0x02, 0x50, 0x49, 0x41, 0x4e, 0x04};
  std::memcpy(f.data(), ap, 6);
  std::memcpy(f.data() + 6, own, 6);
  f[12] = 0x88;
  f[13] = 0x8e;
  return f;
}

// One completion on WBM2SW0 naming `bus` with `cookie`, released by the TQM, acknowledged.
[[maybe_unused]] static void completion(Dp &dp, uint32_t &head, uint64_t bus, uint32_t cookie)
{
  uint8_t *e = dp.txComp.va + head * dp.txComp.words * 4;
  put(e, uint32_t(bus));
  put(e + 4, (uint32_t(bus >> 32) & 0xffu) | kDpRbmSw0 << 8 | cookie << 12);
  put(e + 8, kDpRelSrcTqm);
  head = (head + 1) % dp.txComp.entries;
  *dp.txComp.theirs = head * dp.txComp.words;
}

int main(int argc, char **argv)
{
  const bool dump = argc > 1 && !std::strcmp(argv[1], "--dump");
  bool shadow = false;
  for (int i = 1; i < argc; ++i) shadow = shadow || !std::strcmp(argv[i], "--shadow");   // WF6
#ifdef WIFI_DP_REFERENCE
  if (shadow) return 2;
#endif
  const uint32_t bytes = 32u << 20;
  uint8_t *window = static_cast<uint8_t *>(std::aligned_alloc(1u << 20, bytes));
  std::memset(window, 0, bytes);
  Arena arena;
  arenaInit(arena, window, 0x1'2340'0000ull, bytes);
  HttRx rx;
  CHECK(httPlan(rx, arena, true));
  httFill(rx);
  static Dp dp;
  CHECK(dpPlan(dp, arena, &rx));
  Chip chip;
  ChipIo io{&chip, chipRead, chipWrite};
#ifndef WIFI_DP_REFERENCE
  if (shadow) io.pointer = chipPointer;   // WF6
#endif
  chip.regs[kDpReoMiscCtrl] = 0xffffffffu;
  chip.regs[kDpReoGenEnable] = 0x1;
  dpProgram(dp, io);
  CHECK(dp.programmed);
  const size_t programWrites = chip.writes.size();
#ifndef WIFI_DP_REFERENCE
  // WF6: the set-up writes every head and tail directly (0); the only update of the programming is the idle ring's head, 32767
  // entries of 2 words: Linux's SHADOW[19] 0x948 = 0xfffe with --shadow, the register itself without.
  {
    const uint32_t idleAt = shadow ? 0x948u : kDpIdleLinkR2;
    size_t n = 0;
    for (auto &w : chip.writes) n += w.first == idleAt && w.second == 0xfffeu;
    CHECK(n == 1);
    for (auto &w : chip.writes) CHECK(!(w.first >= kY700ShadowBase && w.first < kY700ShadowBase + 4 * kY700ShadowCount) || (shadow && w.first == 0x948u));
    CHECK(std::count(chip.writes.begin(), chip.writes.end(), std::make_pair(kDpIdleLinkR2, 0u)) == 1);   // its set-up, direct
  }
#endif
  (void)programWrites;
  HttPeerMap peer;
  peer.hasSearch = true;
  peer.hwPeerId = 22;
  peer.astHash = 0x5;
  dpTxSetupPeer(dp, io, 0, kDpPdevSingle, &peer);   // as the core calls it (WF5)
  [[maybe_unused]] const size_t readsBefore = chip.reads.size();
  CHECK(dp.txReady);
  const std::vector<uint8_t> m2 = eapol(135);
  CHECK(dpSend(dp, io, m2.data(), uint32_t(m2.size())));
  if (dump) {
    for (auto &w : chip.writes) std::printf("write %08x %08x\n", w.first, w.second);
    for (unsigned i = 0; i < 8; ++i) std::printf("desc %u %08x\n", i, i == 0 ? 0u : get(dp.tcl.va + 4 * i));   // word 0: the buffer's low address (arena-relative, the same in both builds)
    for (unsigned i = 0; i < 4; ++i) std::printf("idle %u %08x\n", i, get(dp.idle.va + i * dp.idle.words * 4 + 4));
    std::printf("idle last %08x\n", get(dp.idle.va + (dp.linkDescs - 1) * dp.idle.words * 4 + 4));
    return 0;
  }
#ifdef WIFI_DP_REFERENCE   // reference A's header: --dump only
  std::printf("built against reference A's WifiDp.h: --dump only\n");
  return 1;
#else
  // the bank: one write, bank 0's register, 0x204 (Ethernet, index lookup; no AddrX/AddrY, no vdev-ID check)
  CHECK(chip.writes.size() == programWrites + 2);   // the bank, then the TCL head
  CHECK(chip.writes[programWrites].first == kDpTclBankConfig && chip.writes[programWrites].second == 0x204u);
  CHECK(kDpBankStationY700 == 0x204u && (kDpBankStationY700 & (kDpBankAddrY | kDpBankVdevCheck | (1u << 10))) == 0);
  for (size_t i = 0; i < programWrites; ++i) CHECK(chip.writes[i].first != kDpTclBankConfig);
  // the descriptor, word for word: cookie 1 for buffer 0; bank 0; vdev-based metadata vdev 0 radio 0; 135 bytes; TID 0 overwritten,
  // vdev 0; the peer map's hardware peer and hash
  {
    const uint8_t *e = dp.tcl.va;
    CHECK(get(e) == uint32_t(dp.tx[0].bus));
    CHECK(get(e + 4) == ((uint32_t(dp.tx[0].bus >> 32) & 0xffu) | 5u << 8 | 1u << 12));
    CHECK(get(e + 8) == 0);
    CHECK(get(e + 12) == 1u << 16);   // vdev-based, vdev 0, radio 0
    CHECK(get(e + 16) == 135);
    CHECK(get(e + 20) == 1u);         // TID 0 overwritten, PMAC 0, vdev 0
    CHECK(get(e + 24) == (22u | 0x5u << 20));
    CHECK(get(e + 28) == 0);
    CHECK(chip.regs[shadow ? 0x92cu : kDpTcl1R2] == 8 && dp.tx[0].busy && dp.st.txEapol == 1);   // WF6: Linux's SHADOW[12]
    CHECK(chip.reads.size() == readsBefore);   // a post reads no register
  }
  // completions: cookie 0 (never given) and cookie 1024 (out of range) refused; cookie 1 frees buffer 0
  {
    uint32_t head = dp.txComp.ours;
    completion(dp, head, dp.tx[0].bus, 0);
    completion(dp, head, dp.tx[0].bus, kDpTxBuffers + 1);
    auto none = [](uint32_t, const uint8_t *, uint32_t) {};
    CHECK(dpPoll(dp, io, none) == 2 && dp.st.txBadCookie == 2 && dp.tx[0].busy);
    completion(dp, head, dp.tx[0].bus + 4096, 1);   // the right cookie, a wrong address
    CHECK(dpPoll(dp, io, none) == 1 && dp.st.txBadCookie == 3 && dp.tx[0].busy);
    completion(dp, head, dp.tx[0].bus, 1);
    CHECK(dpPoll(dp, io, none) == 1 && dp.st.txBadCookie == 3 && !dp.tx[0].busy && dp.st.txAcked == 4);
    // every buffer in flight, each descriptor naming buffer + 1; then all back in reverse order
    uint32_t sent = 0;
    std::vector<uint32_t> cookieOfBuffer(kDpTxBuffers, 0);
    while (true) {
      *dp.tcl.theirs = dp.tcl.ours * dp.tcl.words;
      const uint32_t slot = dp.tcl.ours, buffer = dp.freeTx;
      if (!dpSend(dp, io, m2.data(), uint32_t(m2.size()))) break;
      const uint32_t cookie = get(dp.tcl.va + slot * dp.tcl.words * 4 + 4) >> 12;
      CHECK(buffer < kDpTxBuffers && cookie == buffer + 1);
      if (buffer < kDpTxBuffers) cookieOfBuffer[buffer] = cookie;
      ++sent;
    }
    CHECK(sent == kDpTxBuffers);
    for (uint32_t i = kDpTxBuffers; i != 0; --i) completion(dp, head, dp.tx[i - 1].bus, cookieOfBuffer[i - 1]);
    CHECK(dpPoll(dp, io, none) == kDpTxBuffers);
    bool allFree = true;
    for (const DpTxBuf &b : dp.tx) allFree = allFree && !b.busy;
    CHECK(allFree && dp.st.txBadCookie == 3);
  }
  // WF5: the transmit buffers' bus addresses: 128-byte aligned (and 2048: one arena slot each)
  {
    bool aligned = true;
    for (const DpTxBuf &b : dp.tx) aligned = aligned && (b.bus & 0x7ffu) == 0;
    CHECK(aligned);
  }
  // WF7 (docs/wifi-plan.md section 15): the idle link list with the cookies (i / 32 + 0x400) << 9 | i % 32, each read back to its
  // index; reference A's index cookies (below 0x80000) and cookies with bits 8:5 set are not ours
  {
    bool all = true;
    for (uint32_t i = 0; i < dp.linkDescs; ++i) {
      const uint32_t cookie = get(dp.idle.va + i * dp.idle.words * 4 + 4) >> 12;
      uint32_t back = ~0u;
      all = all && cookie == dpdetail::y700LinkCookie(i) && cookie && dpdetail::y700LinkIndex(cookie, back) && back == i &&
            get(dp.idle.va + i * dp.idle.words * 4) == uint32_t(dp.linkBus + uint64_t(i) * kDpLinkDescBytes);
    }
    CHECK(all);
    uint32_t back = 0;
    for (uint32_t c = 0; c < 0x80000u; c += 97) CHECK(!dpdetail::y700LinkIndex(c, back));
    for (uint32_t bits = 1; bits < 16; ++bits) CHECK(!dpdetail::y700LinkIndex(0x80000u | bits << 5, back));
    CHECK(dpdetail::y700LinkCookie(0) == 0x80000u && dpdetail::y700LinkCookie(31) == 0x8001fu && dpdetail::y700LinkCookie(32) == 0x80200u);
  }
  // WF7: the blocks' order: block 0's two reads, then the idle ring (its 8 set-up writes and its head), then TCL ring 1 and the rest
  {
    auto firstWrite = [&](uint32_t a) {
      for (size_t i = 0; i < programWrites; ++i) if (chip.writes[i].first == a) return i;
      return size_t(~0u);
    };
    const size_t idle = firstWrite(kDpIdleLinkR0), tcl = firstWrite(kDpTcl1R0);
    CHECK(idle == 0 && tcl == 9 && chip.writes[8].second == 0xfffeu && dp.y700IdleDone && dp.blocksDone == kDpBlocks);
    CHECK(chip.reads.size() >= 2 && chip.reads[0] == kDpReoGenEnable && chip.reads[1] == kDpIdleLinkR0 + kRingMisc);
  }
  std::free(window);
  if (failures) { std::printf("wifi_dp_host: %d failure(s)\n", failures); return 1; }
  // WF6: the QMI WLAN configuration (wlfwBuildCfg, as level 5 step 516 sends it): TLV 0x17 = 36, then Linux's registers in order
  {
    uint32_t list[kShadowRegisters] = {};
    const unsigned n = y700ShadowList(list, kShadowRegisters);
    CHECK(n == 36 && list[0] == 0xa3b04cu && list[19] == 0xa370b8u && list[35] == 0x1b88400u);
    uint8_t buf[2048];
    QmiWriter w;
    qmiBegin(w, buf, sizeof buf, 0, 1, kWlfwWlanCfg);
    wlfwBuildCfg(w, list, n);
    CHECK(!w.overflow);
    bool found = false;
    for (uint32_t at = 7; at + 3 <= w.length;) {   // the QMI header is 7 bytes, then type, 16-bit length, value
      const uint32_t type = buf[at], len = buf[at + 1] | buf[at + 2] << 8;
      if (type == 0x17) {
        found = len == 1 + 4 * 36 && buf[at + 3] == 36;
        for (unsigned i = 0; found && i < 36; ++i) found = get(buf + at + 4 + 4 * i) == kY700Shadow[i];
      }
      at += 3 + len;
    }
    CHECK(found);
    QmiWriter none;
    qmiBegin(none, buf, sizeof buf, 0, 1, kWlfwWlanCfg);
    wlfwBuildCfg(none, list, 0);
    CHECK(none.length < w.length - 4 * 36);   // y700-wifi-shadow=0: no TLV 0x17
  }
  if (shadow) {   // WF6: every tail we gave back went to a shadow register too (WBM2SW0's: 0x950)
    CHECK(chip.regs.count(0x950u) == 1 && chip.regs.count(kDpWbm2Sw0R2 + 4) == 1 && chip.regs[kDpWbm2Sw0R2 + 4] == 0);
  }
  std::printf("wifi_dp_host%s: all passed (bank 0x204 once, descriptor word for word with radio and PMAC 0, cookies 1..%u, completions "
              "read back, buffers 128-byte aligned)\n", shadow ? " --shadow (idle head 0xfffe at 0x948, TCL head at 0x92c)" : "",
              kDpTxBuffers);
  return 0;
#endif
}
