// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef Y700_USB_OTG_H
#define Y700_USB_OTG_H
#include "Y700UsbOtgPolicy.h"
// Y700UsbOtgSpmi.cpp, the only file that reaches the hardware (beside P1's read-only Y700PowerProbeRead.cpp).
bool otgSpmiOpen (uint32_t level);                              // the arbiter's map, then the channel pages; write pages of two peripherals, by level
bool otgSpmiRead (uint16_t periph, uint8_t reg, unsigned bytes, uint64_t *value);
bool otgSpmiWrite (const y700otg::Saved &saved, uint16_t periph, uint8_t reg, uint8_t value);
struct OtgCounts { uint32_t writes, refused, failed; };
OtgCounts otgSpmiCounts ();
#endif
