// SPDX-License-Identifier: BSD-2-Clause-Patent
// Ported from onepluspad-2pro-macos@403128f:drivers/soc/usb/PianoDwc3/UsbNet.h
// Between Y700Usb.cpp (the USB worker thread and the gadget core) and UsbNet.cpp (the IOEthernetController; IONetworkingFamily's
// headers stay in that file): the frame queues both ways, the link state, the counters. y700-usb-net=1 only. Kernel only.
// UsbNetStub.cpp is the same interface without a controller: the build of Y700Usb that has no IONetworkingFamily library links it,
// and there init() fails, so y700-usb-net=1 leaves the device ACM-only.
#pragma once
#include <stdint.h>
#include "Ncm.h"

class IOService;

namespace y700net {

// The network side's own counts (the NTB counts are the gadget core's ncm::NetStats). Frames are never logged, only counted.
struct Counters {
  uint64_t sent, sentBytes, sendDrops, sendRefused;            // from macOS to the host: queued; queue full or link down; bad length
  uint64_t txStalls, txRestarts;                              // family queue backpressure and service requests
  uint64_t received, receivedBytes, receiveDrops, notUp;       // from the host to macOS: delivered; no mbuf; interface not up
};

// True only in the build that has the controller (UsbNet.cpp).
bool available();
// From Y700Usb::start, before the USB thread: the queues and the lock (false: no memory or no controller, no network function).
bool init(const pianousb::ncm::NetStats *gadget, bool txFlow);
// A thread that waits for IOBSD, publishes the controller under owner, then hands received frames and link changes to macOS.
bool startThread(IOService *owner);

// The USB worker thread, never blocking for long: copies under a short lock.
unsigned txNext(uint8_t *dst, unsigned room);           // the next frame for the host (padded to 60 bytes), 0 for none
unsigned rxSpace();
bool rxFrame(const uint8_t *src, unsigned length);      // false: dropped (no room, or the interface is not up)
void rxDone();
void link(bool up, uint32_t bitsPerSecond);

// The console's `status` command: one line.
void status(char *line, unsigned size);

}  // namespace y700net
