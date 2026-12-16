// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task U5): the PMIC registers of the OTG session, what may be read and the complete list of what may be written (docs/usb-otg-plan.md).
// Portable. Facts: the Type-C block's bits UniXNU-native@db63836a:package/PianoUsbHost/UsbHostHw.h:229-255 (that package is GPL: facts only); the
// blocks and the family layout UniXNU-native@db63836a:package/PianoPower/ChargerFix.h, docs/drivers/charging-policy.md section 20.1; P1's log on this
// tablet (0x2b44 = 02, the APIDs' owner EE 0). The three DCDC registers (+0x40, +0x52, +0x53) are the PM8150B generation's OTG registers as the author
// remembers Linux's qcom_usb_vbus-regulator.c; NOT checked against its source and NOT known to exist on PMIH0108. docs/usb-otg-plan.md step A0 checks
// them in Linux before anything writes them.
#ifndef Y700_USB_OTG_POLICY_H
#define Y700_USB_OTG_POLICY_H
#include <stdint.h>

namespace y700otg {
constexpr uint16_t kDcdc = 0x2700, kUsbin = 0x2900, kDcin = 0x2a00, kTypec = 0x2b00, kMisc = 0x2c00, kPdphy = 0x2d00;
constexpr uint8_t kId = 0x04, kStatus = 0x06, kRt = 0x10, kMode = 0x44, kOtgCmd = 0x40, kOtgLimit = 0x52, kOtgCfg = 0x53;

constexpr uint8_t kSinkOnly = 0x02, kSourceOnly = 0x04;                 // TYPEC +0x44
constexpr uint8_t kOtgEnable = 0x01, kLimitMask = 0x07, kOtgByHardware = 0x02;
constexpr uint8_t kPowerPath = 0x0b, kPathBit = 0x10, kRpMask = 0x0e;    // DCDC +0x0b: the input in use; TYPEC +0x06: a source's Rp
constexpr uint8_t kRtPlug = 0x10;                                       // USBIN, DCIN +0x10: something powers the input (P1: 11 with a charger)
constexpr uint8_t kRtOtgFaults = 0x07;                                  // DCDC +0x10: OTG failed, over-current off, over-current hiccup (family)
constexpr uint8_t kRdOpen = 0x08, kRdRa = 0x04;                         // TYPEC +0x08
constexpr uint8_t kV5 = 0x20, kV0 = 0x40;                               // TYPEC +0x0a
constexpr uint8_t kAttached = 0x01, kDebounced = 0x08, kVbusError = 0x10, kVbusSeen = 0x20, kSourcing = 0x40;      // TYPEC +0x0b

enum : uint32_t { kLevelLook = 1, kLevelRole = 2, kLevelPower = 3 };
// What the registers held before the session: the only other values that may be written back.
// `code`: the booster's current limit for this session (family table, not checked: 0 = 500 mA, 1 = 1000 mA, 2 = 1500 mA). 1 by default: a bus-powered
// hub chip (about 100 mA) and a stick (up to about 300 mA, more while it starts) with room to spare, and less than half of what a port may give.
struct Saved { bool valid; uint8_t limit, cfg, code; };
constexpr uint8_t kMaxCode = 2, kDefaultCode = 1;

inline bool otgReadable (uint16_t p, uint8_t reg, unsigned n)
{
  if (!n || n > 8 || unsigned (reg) + n > 256) return false;
  if (p == kPdphy) return reg == kId && n == 2;
  if (p != kDcdc && p != kUsbin && p != kDcin && p != kTypec && p != kMisc) return false;
  return (reg == kId && n == 2) || (reg >= kStatus && reg + n <= 0x11) || (reg >= 0x40 && reg + n <= 0x80);
}

// The whole write list. `before` is the register as read just before. True: not made.
inline bool otgWriteRefused (uint32_t level, const Saved &s, uint16_t p, uint8_t reg, uint8_t before, uint8_t value)
{
  if (level < kLevelRole || level > kLevelPower) return true;
  if (p == kTypec && reg == kMode) return !(value == kSinkOnly || (value == kSourceOnly && before == kSinkOnly));
  if (level < kLevelPower || p != kDcdc || !s.valid) return true;
  if (reg == kOtgCmd) return !(value == 0 || (value == kOtgEnable && before == 0));
  if (reg == kOtgLimit) return !(value == s.limit || (s.code <= kMaxCode && value == uint8_t ((s.limit & ~kLimitMask) | s.code)));
  if (reg == kOtgCfg) return !(value == s.cfg || value == uint8_t (s.cfg & ~kOtgByHardware));
  return true;
}

constexpr uint32_t otgReadCommand (uint8_t reg, unsigned bytes) { return 1u << 27 | uint32_t (reg) << 4 | (bytes - 1); }
constexpr uint32_t otgWriteCommand (uint8_t reg) { return uint32_t (reg) << 4; }       // opcode 0, extended register write long, one byte
}
#endif
