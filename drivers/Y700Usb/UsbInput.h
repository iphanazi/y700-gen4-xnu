// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700Usb virtual keyboard HID interface (y700-usb-input=1, only active when y700-usb-console=1).
// Publishes a USB HID Keyboard IOHIDDevice (VID 0x1af4, PID 0x5055 matching Ref A PianoUsbHID
// and the desktop seed's /Library/Preferences/com.apple.keyboardtype.plist "20565-6900-0"=40 ANSI)
// and dispatches parsed key report sequences off a dedicated kernel thread so handleReport/IOSleep
// never blocks DWC3 EP0 or console TX, and never touches any lock on the panic path.
#pragma once
#include <stddef.h>
#include <stdint.h>

class IOService;

namespace y700usb {

constexpr uint32_t kUsbKbdVendorId  = 0x1af4U;  // 6900 (matches Ref A PianoDwc3 & seed_settings.py)
constexpr uint32_t kUsbKbdProductId = 0x5055U;  // 20565 ("PU", matches seed "20565-6900-0": 40 ANSI)

// Start virtual keyboard HID device and async dispatch thread under `owner`.
// Must only be called when y700-usb-console=1 AND y700-usb-input=1 AND DWC3 bringup succeeded.
// When `debug` is true (y700-usb-input-debug=1), logs raw HID report hex bytes (usage codes only,
// never `type` plaintext) and IOHIDDevice::handleReport() return codes.
bool inputStart(IOService *owner, bool debug = false);

// Stop worker thread cleanly, release held keys, tear down HID device, and wait until exited.
void inputStop(IOService *owner);

// True once inputStart() succeeded and virtual keyboard is active.
bool inputActive();

// Handle one raw command line from an open CDC connection.
// Returns true if the line was a USB input command (type/key/release/input-status) and handled;
// writes an immediate single-line reply into `immediateReply` if non-empty (errors or status).
// Never call during panic_active().
bool inputHandleLine(const char *line, size_t len, bool hasBadByte,
                     char *immediateReply, size_t immediateReplyCap);

// Notify that the host closed the CDC console: schedules an immediate all-zero key release
// so no key/modifier can stay stuck if the USB cable disconnects mid-typing.
// Never call during panic_active().
void inputOnDisconnect();

// Drain asynchronous reply lines (e.g. "[Y700UsbInput] ok seq=... reports=...\n") produced by the
// HID dispatch thread so usbWorkerThread can forward them over CDC TX on its own thread.
// Never call during panic_active().
uint32_t inputDrainReply(uint8_t *dst, uint32_t cap);

}  // namespace y700usb
