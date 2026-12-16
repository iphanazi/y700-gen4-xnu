// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task WF): which Wi-Fi stage a boot runs, from its boot arguments. Pure, so tests/wifi_host.cpp checks every case.
//   y700-wifi absent or 0  -> 0: the driver declines in probe(), nothing is mapped, read or written
//   y700-wifi=1            -> 1: the read-only survey (no store of any kind)
//   y700-wifi=2 / =3       -> 2 / 3: power / power + the PCIe0 link to a configuration read of 17cb:110e
//   y700-wifi=4 / 5 / 6    -> the ladder in one boot up to: the firmware over MHI / its QMI service / a passive scan (wifi4l: 6)
//   y700-wifi=7            -> 7: then the join (a profile from the sysctl or the root-only profile file), no data path
//   y700-wifi=8            -> 8: the join and the data path (en0, the 802.1X port, rejoin and restart: docs/wifi-plan.md 9.1)
//   y700-wifi=9 and up     -> 0: not in this build; nothing runs
// A GPU stage beside it no longer matters: since kernel/0070 Y700A830 and Y700Wifi take the same kernel-owned DRV-2, AOSS and GCC words
// (docs/wifi-plan.md 9.2), so the interlock of stages 1-6 (2..6 beside y700-gpu-stage -> 1) is gone.
#pragma once
#include <stdint.h>

enum Y700WifiWhy : uint32_t {
  kY700WifiOff = 0,         // not asked
  kY700WifiAsked = 1,       // runs what was asked
  kY700WifiAbove = 2,       // asked for a stage this build does not have
};

constexpr uint32_t kY700WifiMaxStage = 8;

constexpr uint32_t y700WifiLevelFrom(bool given, uint32_t asked, uint32_t *why)
{
  if (!given || asked == 0) return (*why = kY700WifiOff), 0u;
  if (asked > kY700WifiMaxStage) return (*why = kY700WifiAbove), 0u;
  return (*why = kY700WifiAsked), asked;
}

// The tunables the core may take at stages 7-8 (core.patch: bootArg() asks y700_wifi_tunable(), which asks this; docs/wifi-macos.md
// 6.3). Every other piano-wifi-* name answers its fallback, as at stages 1-6, so the approved writes stay the defaults'.
//   piano-wifi-apple80211, piano-wifi-native-boot -> 1 with y700-wifi-net=2 (the menu), else 0: Y700WifiNet's kext follows the same mode
//   piano-wifi-en0                                -> y700-wifi-en0 when given (0 or 1), else the core's fallback (1 at level 8), as the kext
//   piano-wifi-phy (WF10)                         -> y700-wifi-phy when given (0 legacy as up to m2i, 1 HT, 2 HT and VHT, 3 HT, VHT and HE;
//                                                    4 (WF12) HT at 20 MHz; above 4: 0), else 3: the most wanted PHY of a join, the network and the band decide
//                                                    the rest (WifiHtVht.h phyChoose); above 0 also the 5 GHz probe (core.patch y700Probe5)
constexpr bool y700WifiSame(const char *a, const char *b)
{
  for (; *a && *a == *b; ++a, ++b) {}
  return *a == *b;
}
constexpr uint32_t kY700WifiPhyDefault = 3;   // WF10: reference A's desktop line (piano-wifi-phy=3)
constexpr uint32_t y700WifiTunable(const char *name, uint32_t fallback, uint32_t net, bool en0Given, uint32_t en0, bool phyGiven,
                                   uint32_t phy)
{
  if (!name) return fallback;
  if (y700WifiSame(name, "piano-wifi-apple80211") || y700WifiSame(name, "piano-wifi-native-boot")) return net == 2 ? 1u : 0u;
  if (y700WifiSame(name, "piano-wifi-en0")) return en0Given ? (en0 ? 1u : 0u) : fallback;
  if (y700WifiSame(name, "piano-wifi-phy")) return phyGiven ? (phy <= 4 ? phy : 0u) : kY700WifiPhyDefault;
  return fallback;
}

// TLMM pin control word (WifiBringup.h pinConfig's layout): pull 1:0, function 5:2, drive 8:6, output enable 9.
// The GPIO 202 write of 5aaee9 (Tb322fcWifiBoard.cpp tb322fc_wifi_set_host_sol_low): output latch low first, then function 0 with
// output enable, the other bits kept.
constexpr uint32_t y700HostSolIo(uint32_t io) { return io & ~(1u << 1); }
constexpr uint32_t y700HostSolCfg(uint32_t cfg) { return (cfg & ~(0x3fu << 2)) | (1u << 9); }
