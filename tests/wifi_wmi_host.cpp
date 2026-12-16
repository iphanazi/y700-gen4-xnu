// SPDX-License-Identifier: BSD-2-Clause-Patent
// tests/wifi_wmi_host.cpp (WF7, docs/wifi-plan.md section 15): prints the commands of reference A's builders, one 32-bit word a line. tests/wifi.sh
// builds it twice, with the patched core's headers and with reference A's own, and compares: only the initialisation's flags2 may differ.
#include "WifiLink.h"
#include <cstdio>
#include <cstring>

using namespace pianowifi;

static uint8_t buffer[2048];

static uint32_t word(uint32_t at)
{
  uint32_t v;
  std::memcpy(&v, buffer + at, 4);   // both sides are little-endian
  return v;
}

// The words of one command. In the resource configuration they are counted from its own start, as docs/wifi-plan.md names them.
static void print(const char *name, uint32_t bytes, bool wmi = true)
{
  uint32_t config = 0;
  for (uint32_t at = kWmiCmdHeaderBytes; wmi && at + 4 <= bytes; at += 4 + (word(at) & kWmiTlvLenMask))
    if (word(at) >> kWmiTlvTagShift == kWmiTagResourceConfig) config = at + 4;
  std::printf("%s: %u bytes\n", name, bytes);
  for (uint32_t at = 0; at + 4 <= bytes; at += 4) {
    const bool inside = config && at >= config && at < config + 4 * kWmiResourceConfigWords;
    std::printf("%s %s %u %08x\n", name, inside ? "resource configuration word" : "word", (at - (inside ? config : 0)) / 4, word(at));
  }
  std::memset(buffer, 0xee, sizeof buffer);
}

int main()
{
  const uint8_t own[6] = {2, 0, 0, 0, 0, 1}, ap[6] = {2, 0, 0, 0, 0, 2};
  std::memset(buffer, 0xee, sizeof buffer);
  WmiWriter w;
  print("init", wmiBuildInit(w, buffer, sizeof buffer, 3));
  print("create", wmiBuildVdevCreate(w, buffer, sizeof buffer, 0, own, kWmiPdevIdSoc, 2));
  VdevStart start;
  start.freq = 5180;
  start.beaconIntervalTu = 100;
  start.dtimPeriod = 1;
  start.txStreams = start.rxStreams = 2;
  start.maxPowerDbm = 20;
  print("start", assocBuildVdevStart(w, buffer, sizeof buffer, start));
  print("up", assocBuildVdevUp(w, buffer, sizeof buffer, 0, 1, ap));
  print("assoc", assocBuildPeerAssoc(w, buffer, sizeof buffer, PeerAssoc{}));
  HttRing ring;
  ring.planned = true;
  ring.bus = 0x123456000ull;
  ring.headBus = 0x123450000ull;
  ring.tailBus = 0x123450004ull;
  ring.entries = 256;
  ring.entryWords = 4;
  ring.htt = 2;
  ring.kind = kHttSwToHw;
  print("ring", httBuildSrngSetup(buffer, sizeof buffer, ring), false);
  return 0;
}
