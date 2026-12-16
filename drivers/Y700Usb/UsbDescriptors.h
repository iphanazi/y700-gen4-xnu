// SPDX-License-Identifier: BSD-2-Clause-Patent
// Ported from onepluspad-2pro-macos@403128f:drivers/soc/usb/PianoDwc3/UsbDescriptors.h
// USB 2.0 descriptors for the Y700 Gen 4 (TB322FC / elden) CDC-ACM live kernel console.
// Default identity: pid.codes experimental VID:PID 1209:7004 (matching UNIXNU_elden_TAY),
// overridable via y700-usb-pid=<n>.
#pragma once
#include <stdint.h>
#include <stddef.h>

namespace pianousb {

constexpr unsigned kPorts = 3, kPortConsole = 0, kPortPipe = 1, kPortInput = 2;
constexpr uint16_t kVendor = 0x1209, kProduct = 0x7004, kRelease = 0x0100;
constexpr const char *kStrings[] = {
    nullptr,
    "Y700 macOS",
    "Y700 USB Console",
    "Y700XNU",
    "Y700 kernel console",
    "Y700 port 1",
    "Y700 port 2",
    "Y700 network",
    "025937303003",
};
constexpr unsigned kStringCount = sizeof kStrings / sizeof kStrings[0], kStringCountAcm = 7;
constexpr uint8_t kStrNet = 7, kStrNetMac = 8;
constexpr uint8_t kNetDeviceMac[6] = {0x02, 0x59, 0x37, 0x30, 0x30, 0x02};
constexpr uint8_t kNetHostMac[6]   = {0x02, 0x59, 0x37, 0x30, 0x30, 0x03};

constexpr uint8_t notifyEp(unsigned p) { return uint8_t(1 + 2 * p); }
constexpr uint8_t bulkEp(unsigned p) { return uint8_t(2 + 2 * p); }
constexpr unsigned physOf(uint8_t ep, bool in) { return ep * 2u + (in ? 1u : 0u); }
constexpr uint16_t kNotifyMps = 16;
constexpr uint8_t kNotifyIntervalHs = 9, kNotifyIntervalFs = 32;
constexpr unsigned kNetSlot = kPorts;
constexpr uint8_t kNetNotifyEp = notifyEp(kNetSlot), kNetBulkEp = bulkEp(kNetSlot);
constexpr uint16_t kNetMaxSegment = 1514;
constexpr unsigned kNetFunctionBytes = 85;

struct DescWriter {
  uint8_t *out;
  unsigned cap, len;
  void b(uint8_t v) { if (len < cap) out[len] = v; ++len; }
  void w(uint16_t v) { b(uint8_t(v)); b(uint8_t(v >> 8)); }
};

inline unsigned deviceDescriptor(uint8_t *out, unsigned cap, uint16_t product)
{
  DescWriter d{out, cap, 0};
  d.b(18); d.b(1); d.w(0x0200);
  d.b(0xef); d.b(0x02); d.b(0x01);
  d.b(64);
  d.w(kVendor); d.w(product); d.w(kRelease);
  d.b(1); d.b(2); d.b(3); d.b(1);
  return d.len;
}

inline unsigned qualifierDescriptor(uint8_t *out, unsigned cap)
{
  DescWriter d{out, cap, 0};
  d.b(10); d.b(6); d.w(0x0200); d.b(0xef); d.b(0x02); d.b(0x01); d.b(64); d.b(1); d.b(0);
  return d.len;
}

inline unsigned configDescriptor(uint8_t *out, unsigned cap, uint8_t type, bool highSpeed, unsigned ports = 1, bool net = false)
{
  const uint16_t mps = highSpeed ? 512 : 64;
  DescWriter d{out, cap, 0};
  d.b(9); d.b(type); d.w(0);
  d.b(uint8_t(2 * ports + (net ? 2 : 0))); d.b(1); d.b(0); d.b(0xc0); d.b(50);
  for (unsigned p = 0; p < ports; ++p) {
    const uint8_t comm = uint8_t(2 * p), data = uint8_t(comm + 1), name = uint8_t(4 + p);
    d.b(8); d.b(11); d.b(comm); d.b(2); d.b(0x02); d.b(0x02); d.b(0x00); d.b(name);
    d.b(9); d.b(4); d.b(comm); d.b(0); d.b(1); d.b(0x02); d.b(0x02); d.b(0x00); d.b(name);
    d.b(5); d.b(0x24); d.b(0x00); d.w(0x0120);
    d.b(5); d.b(0x24); d.b(0x01); d.b(0x00); d.b(data);
    d.b(4); d.b(0x24); d.b(0x02); d.b(0x02);
    d.b(5); d.b(0x24); d.b(0x06); d.b(comm); d.b(data);
    d.b(7); d.b(5); d.b(uint8_t(0x80 | notifyEp(p))); d.b(0x03); d.w(kNotifyMps);
    d.b(highSpeed ? kNotifyIntervalHs : kNotifyIntervalFs);
    d.b(9); d.b(4); d.b(data); d.b(0); d.b(2); d.b(0x0a); d.b(0x00); d.b(0x00); d.b(name);
    d.b(7); d.b(5); d.b(bulkEp(p)); d.b(0x02); d.w(mps); d.b(0);
    d.b(7); d.b(5); d.b(uint8_t(0x80 | bulkEp(p))); d.b(0x02); d.w(mps); d.b(0);
  }
  if (net) {
    const uint8_t comm = uint8_t(2 * ports), data = uint8_t(comm + 1);
    d.b(8); d.b(11); d.b(comm); d.b(2); d.b(0x02); d.b(0x0d); d.b(0x00); d.b(kStrNet);
    d.b(9); d.b(4); d.b(comm); d.b(0); d.b(1); d.b(0x02); d.b(0x0d); d.b(0x00); d.b(kStrNet);
    d.b(5); d.b(0x24); d.b(0x00); d.w(0x0120);
    d.b(5); d.b(0x24); d.b(0x06); d.b(comm); d.b(data);
    d.b(13); d.b(0x24); d.b(0x0f); d.b(kStrNetMac); d.w(0); d.w(0); d.w(kNetMaxSegment); d.w(0); d.b(0);
    d.b(6); d.b(0x24); d.b(0x1a); d.w(0x0100); d.b(0x01);
    d.b(7); d.b(5); d.b(uint8_t(0x80 | kNetNotifyEp)); d.b(0x03); d.w(kNotifyMps);
    d.b(highSpeed ? kNotifyIntervalHs : kNotifyIntervalFs);
    d.b(9); d.b(4); d.b(data); d.b(0); d.b(0); d.b(0x0a); d.b(0x00); d.b(0x01); d.b(kStrNet);
    d.b(9); d.b(4); d.b(data); d.b(1); d.b(2); d.b(0x0a); d.b(0x00); d.b(0x01); d.b(kStrNet);
    d.b(7); d.b(5); d.b(kNetBulkEp); d.b(0x02); d.w(mps); d.b(0);
    d.b(7); d.b(5); d.b(uint8_t(0x80 | kNetBulkEp)); d.b(0x02); d.w(mps); d.b(0);
  }
  if (cap >= 4) { out[2] = uint8_t(d.len); out[3] = uint8_t(d.len >> 8); }
  return d.len;
}

inline unsigned stringDescriptor(uint8_t *out, unsigned cap, unsigned index, unsigned count = kStringCountAcm)
{
  DescWriter d{out, cap, 0};
  if (index == 0) { d.b(4); d.b(3); d.w(0x0409); return d.len; }
  if (index >= count || index >= kStringCount) return 0;
  const char *s = kStrings[index];
  unsigned n = 0;
  while (s[n]) ++n;
  d.b(uint8_t(2 + 2 * n)); d.b(3);
  for (unsigned i = 0; i < n; ++i) d.w(uint8_t(s[i]));
  return d.len;
}

}  // namespace pianousb
