// SPDX-License-Identifier: BSD-2-Clause-Patent
// Task WF host test (tests/wifi.sh): Y700WifiLevel.h, and reference A's level 2/3 sequence (WifiBringup.h) with the Y700 board header
// against reference A's own register model (its tests/bringup_host.cpp, included with its main renamed; its own level 2/3 cases
// predate the shared PMU owner and fail as they are, so the cases here put the rails up first, as PianoWcnRails' get does).
#define main refa_bringup_main
#include "bringup_host.cpp"
#undef main
#include "Y700WifiLevel.h"
#include <set>

static void testLevel()
{
  uint32_t why = 99;
  CHECK(y700WifiLevelFrom(false, 3, &why) == 0 && why == kY700WifiOff);
  CHECK(y700WifiLevelFrom(true, 0, &why) == 0 && why == kY700WifiOff);
  // Stages 1-8; no GPU interlock since kernel/0070 (the GPU and Wi-Fi share the kernel's DRV-2, AOSS and GCC words).
  for (uint32_t n = 1; n <= 8; ++n) CHECK(y700WifiLevelFrom(true, n, &why) == n && why == kY700WifiAsked);
  for (uint32_t n : {9u, 10u, 0xffffffffu}) CHECK(y700WifiLevelFrom(true, n, &why) == 0 && why == kY700WifiAbove);
  // The allow-listed tunables: apple80211 and native-boot from y700-wifi-net (2 only), en0 from y700-wifi-en0, phy from y700-wifi-phy
  // (WF10: 0-3 as given, above 3 legacy, 3 when not given), all else the fallback.
  for (uint32_t net : {0u, 1u, 2u, 3u}) {
    CHECK(y700WifiTunable("piano-wifi-apple80211", 7, net, false, 0, false, 0) == (net == 2 ? 1u : 0u));
    CHECK(y700WifiTunable("piano-wifi-native-boot", 7, net, true, 1, true, 2) == (net == 2 ? 1u : 0u));
  }
  CHECK(y700WifiTunable("piano-wifi-en0", 1, 2, false, 0, false, 0) == 1 && y700WifiTunable("piano-wifi-en0", 0, 2, false, 0, true, 3) == 0);
  CHECK(y700WifiTunable("piano-wifi-en0", 1, 0, true, 0, false, 0) == 0 && y700WifiTunable("piano-wifi-en0", 0, 0, true, 5, false, 0) == 1);
  for (uint32_t phy : {0u, 1u, 2u, 3u, 4u}) CHECK(y700WifiTunable("piano-wifi-phy", 0, 2, true, 1, true, phy) == phy);
  for (uint32_t phy : {5u, 9u, 0xffffffffu}) CHECK(y700WifiTunable("piano-wifi-phy", 3, 2, true, 1, true, phy) == 0);
  CHECK(y700WifiTunable("piano-wifi-phy", 0, 2, true, 1, false, 0) == 3 && y700WifiTunable("piano-wifi-phy", 0, 0, false, 0, false, 1) == 3);
  for (const char *other : {"piano-wifi-phy0", "piano-wifi-ph", "piano-wifi-l8", "piano-wifi-apple80211-uc", "piano-wifi-en", "piano-wifi-en00",
                            "y700-wifi-en0", "y700-wifi-phy", ""})
    CHECK(y700WifiTunable(other, 0x37, 2, true, 1, true, 2) == 0x37);
  CHECK(y700WifiTunable(nullptr, 5, 2, true, 1, true, 2) == 5);
  // 5aaee9's GPIO 202 words: latch low, function 0 with output enable, the pull and the drive's top bit kept.
  CHECK(y700HostSolIo(0x3u) == 0x1u && y700HostSolIo(0x1u) == 0x1u);
  CHECK(y700HostSolCfg(0x1c1u) == 0x301u);   // pull-down, func 0, drive bit 8 kept -> + output enable
  CHECK(y700HostSolCfg(0x3fdu) == 0x301u);   // a stray function and drive bits 6-7 cleared
}

// The Y700 facts as the core sees them through ErhaiWifiBoard.h.
static void testBoard()
{
  CHECK(kPins[kPinWlanEn].gpio == 16 && kPins[kPinSwCtrl].gpio == 18 && kPins[kPinPerst].gpio == 102 && kPins[kPinClkReq].gpio == 103 &&
        kPins[kPinWake].gpio == 104);
  CHECK(kRailCount == 8 && kVotedRails == 6);
  const char *names[] = {"ldof3", "ldof2", "smpd4", "smpf5", "smpi7", "smpg3", "ldof1", "ldog3"};
  const uint16_t lo[] = {1800, 1200, 876, 876, 1312, 1864, 880, 1200};
  for (unsigned i = 0; i < kRailCount; ++i) CHECK(!std::strcmp(kRails[i].cmdDb, names[i]) && kRails[i].minMv == lo[i]);
  CHECK(kRails[6].order == 0 && kRails[7].order == 0);   // the PHY's LDOs: never voted
  CHECK(kAmssStockBytes == 6959168);                     // the tablet's own amss.bin (LENOVO/elden)
}

// Level 2 and 3 with the rails already up: what is written, in which windows, and to which pins.
static void testY700Ladder()
{
  Model m;
  for (unsigned i = 0; i < kRailCount; ++i) m.rail(i, kRails[i].minMv, 0x80);
  const Hw hw = hwOf(m);
  Options opt;
  PowerState p;
  fillState(p);
  CHECK(powerUp(p, hw, opt) == kErrNone);
  const size_t level2 = m.writes.size();
  std::set<uint32_t> pins;
  for (size_t i = 0; i < level2; ++i) {
    CHECK(m.writes[i].win == kWinTlmm);                  // level 2's register writes are TLMM pins only (the rails are RPMh)
    pins.insert(m.writes[i].off / kTlmmStride);
  }
  CHECK(pins == std::set<uint32_t>({16u, 102u, 103u}));
  CHECK(m.vrm.empty());                                  // nothing re-voted: the rails were up (the shared owner's job)
  LinkState l;
  CHECK(linkUp(l, p, hw, opt) == kErrNone && l.step == kStepBar);
  CHECK(l.endpointId == (uint32_t(kEndpointDevice) << 16 | kEndpointVendor) && kEndpointVendor == 0x17cb && kEndpointDevice == 0x110e);
  CHECK(l.perstLowMs >= 100);
  unsigned per[kWinCount] = {};
  for (size_t i = level2; i < m.writes.size(); ++i) ++per[m.writes[i].win];
  CHECK(per[kWinTlmm] == 3);                             // PERST# released: level, config, level
  CHECK(per[kWinPhy] == kPhySequenceCount);              // the whole QMP v7 table, once
  std::printf("level 2: %zu TLMM writes; level 3: gcc %u tcsr %u parf %u phy %u dbi %u atu %u cfg %u tlmm %u (%zu in all)\n", level2,
              per[kWinGcc], per[kWinTcsr], per[kWinParf], per[kWinPhy], per[kWinDbi], per[kWinAtu], per[kWinCfg], per[kWinTlmm],
              m.writes.size() - level2);
  // A rail that reads disabled stops level 2 before any pin moves but the safe state.
  Model off;
  for (unsigned i = 0; i < kRailCount; ++i) off.rail(i, kRails[i].minMv, i == 4 ? 0 : 0x80);
  const Hw hw2 = hwOf(off);
  PowerState p2;
  fillState(p2);
  CHECK(powerUp(p2, hw2, opt) == kErrRailVote && p2.step == -kStepRailVote);
  checkSafeOff(off);
}

// /chosen/y700-wifi as tools/wifi/wificheck.py makes it from the live tree (tests/wifi.sh writes WIFI_CHOSEN from LIVE_DTB) against the
// glue's want[] (compile.py holds the glue to this order): the core's windows, the glue's two mailbox addresses, the board's pins.
static void testChosen()
{
#ifdef WIFI_CHOSEN
  const uint64_t fromTree[16] = {WIFI_CHOSEN};
  const uint64_t want[16] = {kParf, kDbi, kAtu, kConfig, kPhy, kGcc, kTlmm, kSmmu, kRscDrv2, kCmdDb, 0x0c300000ull, 0x00406000ull,
                             ERHAI_WIFI_WLAN_EN, ERHAI_WIFI_PERST, ERHAI_WIFI_WAKE, 0};
  for (unsigned i = 0; i < 16; ++i) CHECK(fromTree[i] == want[i]);
  std::printf("chosen: /chosen/y700-wifi from the live tree equals the driver's 16 words\n");
#endif
}

int main()
{
  testChosen();
  testLevel();
  testBoard();
  testY700Ladder();
  if (failures) { std::printf("wifi_host: %d failures\n", failures); return 1; }
  std::printf("wifi_host: all passed\n");
  return 0;
}
