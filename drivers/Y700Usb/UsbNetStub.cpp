// SPDX-License-Identifier: BSD-2-Clause-Patent
// UsbNet.h without the IOEthernetController: linked into the default build of Y700Usb (out/y700-usb/Y700Usb.json), which has no
// IONetworkingFamily library, so collections without that family (kc-touchusb, kc-gpu, ...) still link. Here init() fails and
// y700-usb-net=1 leaves the device exactly ACM-only. The network build (out/y700-usb/net/Y700Usb.json) links UsbNet.cpp instead.
#include "UsbNet.h"

namespace y700net {
bool available() { return false; }
bool init(const pianousb::ncm::NetStats *, bool) { return false; }
bool startThread(IOService *) { return false; }
unsigned txNext(uint8_t *, unsigned) { return 0; }
unsigned rxSpace() { return 0; }
bool rxFrame(const uint8_t *, unsigned) { return false; }
void rxDone() {}
void link(bool, uint32_t) {}
void status(char *line, unsigned size)
{
  if (line && size) line[0] = 0;
}
}  // namespace y700net
