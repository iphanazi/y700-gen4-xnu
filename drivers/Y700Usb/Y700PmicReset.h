// SPDX-License-Identifier: BSD-2-Clause-Patent
// PM8550VE GPIO 6 (active-low reset of the PTN3222 eUSB2 repeater), reached through the SPMI PMIC
// arbiter v7.
//   inspectPtn3222Reset(): reads the pin's registers through the arbiter's observer channel.
//   releasePtn3222Reset(): opt-in; drives the pin high, verifies every write, rolls back on failure.
// Register names follow the public Linux drivers pinctrl-spmi-gpio and spmi-pmic-arb.
// The helper takes no lock: one caller thread, and only the channels of its own APID.
#pragma once
#include <stdint.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include "Y700UsbHw.h"

namespace y700usb {

// Register access. The host unit test defines Y700_PMIC_RESET_HOST_TEST and supplies these itself.
namespace pmicio {
#ifdef Y700_PMIC_RESET_HOST_TEST
uint32_t load32(const volatile uint32_t *reg);
void store32(volatile uint32_t *reg, uint32_t value);
void barrier();
#else
inline uint32_t load32(const volatile uint32_t *reg) { return *reg; }
inline void store32(volatile uint32_t *reg, uint32_t value) { *reg = value; }
inline void barrier() { __asm__ volatile("dsb sy" : : : "memory"); }
#endif
}  // namespace pmicio

namespace pmicgpio {

// PMIC GPIO peripheral registers.
constexpr uint8_t kRegType = 0x04, kRegSubtype = 0x05;
constexpr uint8_t kRegModeCtl = 0x40, kRegDigVinCtl = 0x41, kRegDigPullCtl = 0x42;
constexpr uint8_t kRegDigOutSourceCtl = 0x44, kRegDigOutCtl = 0x45, kRegEnCtl = 0x46;

constexpr uint8_t kModeMask = 0x07, kModeDigitalOut = 0x01, kModeDigitalInOut = 0x02;
constexpr uint8_t kOutSourceMask = 0x0f, kOutSourceConstant = 0x00, kOutHigh = 0x80;
constexpr uint8_t kPeriphEnable = 0x80;

// Configuration registers in snapshot, programming and restore order. EN_CTL has to stay last.
struct PinReg { uint8_t offset, releaseValue; };
constexpr uint32_t kPinRegCount = 6;
constexpr PinReg kPinRegs[kPinRegCount] = {
  {kRegModeCtl, kModeDigitalInOut},
  {kRegDigVinCtl, 0x01},                                // VIN1
  {kRegDigPullCtl, 0x05},                               // no pull
  {kRegDigOutSourceCtl, kOutSourceConstant | kOutHigh},
  {kRegDigOutCtl, 0x02},                                // CMOS, drive strength 2
  {kRegEnCtl, kPeriphEnable},
};
// Positions in kPinRegs, and so in PmicGpioState::regs.
constexpr uint32_t kIdxMode = 0, kIdxOutSource = 3, kIdxEnable = 5;
static_assert(kPinRegs[kIdxMode].offset == kRegModeCtl, "MODE_CTL index");
static_assert(kPinRegs[kIdxOutSource].offset == kRegDigOutSourceCtl, "DIG_OUT_SOURCE_CTL index");
static_assert(kPinRegs[kIdxEnable].offset == kRegEnCtl && kIdxEnable + 1 == kPinRegCount, "EN_CTL is last");

}  // namespace pmicgpio

// Result of inspectPtn3222Reset().
struct PmicGpioState {
  bool spmiOk = false;         // arbiter v7 with a plausible channel count
  bool found = false;          // one usable APID serves PPID 0x88d
  uint32_t apid = ~0u;
  uint32_t owner = ~0u;        // execution environment that owns the APID
  uint8_t type = 0, subtype = 0;
  uint8_t regs[pmicgpio::kPinRegCount] = {};  // 0x40, 0x41, 0x42, 0x44, 0x45, 0x46
  bool regsRead = false;       // type, subtype and regs are all valid

  // True when the pin is an enabled digital output that drives a constant high level.
  bool released() const {
    using namespace pmicgpio;
    if (!regsRead || type != kPmicGpioType || subtype != kPmicGpioSubtype) return false;
    const uint8_t mode = regs[kIdxMode] & kModeMask;
    const uint8_t source = regs[kIdxOutSource];
    return (mode == kModeDigitalOut || mode == kModeDigitalInOut) &&
           (source & kOutSourceMask) == kOutSourceConstant && (source & kOutHigh) != 0 &&
           (regs[kIdxEnable] & kPeriphEnable) != 0;
  }
};

namespace spmiarb {

constexpr uint32_t kCoreVersion = 0x000, kCoreFeatures = 0x004, kCoreApidTable = 0x2000;
constexpr uint32_t kArbiterVersion = 7, kMaxApids = 1024;
constexpr uint32_t kApssEe = 0;                         // this kernel's execution environment

constexpr uint32_t kChCommand = 0x00, kChStatus = 0x08, kChWriteData0 = 0x10, kChReadData0 = 0x18;
constexpr uint32_t kOpExtWriteLong = 0, kOpExtReadLong = 1;
constexpr uint32_t kStatusDone = 1u << 0;
constexpr uint32_t kStatusError = (1u << 1) | (1u << 2) | (1u << 3);  // failure, denied, dropped
constexpr uint32_t kMaxPolls = 1000, kPollDelayUs = 1;

constexpr uint64_t kObsStride = 0x20, kObsPageBytes = 0x1000;

static_assert(kCoreApidTable + 4u * kMaxApids <= kSpmiCoreBytes, "APID table inside the core map");
static_assert(4u * kMaxApids <= kSpmiCnfgBytes, "ownership table inside the cnfg map");
static_assert(kObsStride * kMaxApids <= kSpmiObsBytes, "observer channels inside their region");

// An uncached device mapping that lives as long as the object.
class DeviceWindow {
 public:
  enum Access { kReadOnly, kReadWrite };

  DeviceWindow(uint64_t physical, uint64_t bytes, Access access) {
    IODeviceMemory *memory = IODeviceMemory::withRange(physical, bytes);
    if (memory == nullptr) return;
    IOOptionBits options = kIOMapAnywhere | kIOMapInhibitCache;
    if (access == kReadOnly) options |= kIOMapReadOnly;
    map_ = memory->map(options);
    memory->release();                                  // the map keeps its own reference
    if (map_ != nullptr) base_ = static_cast<uintptr_t>(map_->getVirtualAddress());
  }
  ~DeviceWindow() {
    if (map_ != nullptr) map_->release();
  }
  DeviceWindow(const DeviceWindow &) = delete;
  DeviceWindow &operator=(const DeviceWindow &) = delete;

  bool valid() const { return base_ != 0; }
  uint32_t read(uint32_t offset) const {
    return pmicio::load32(reinterpret_cast<const volatile uint32_t *>(base_ + offset));
  }
  void write(uint32_t offset, uint32_t value) const {
    pmicio::store32(reinterpret_cast<volatile uint32_t *>(base_ + offset), value);
    pmicio::barrier();
  }

 private:
  IOMemoryMap *map_ = nullptr;
  uintptr_t base_ = 0;
};

// Single-byte command. The channel implies SID and peripheral, so only the register is encoded.
constexpr uint32_t byteCommand(uint32_t opcode, uint8_t reg) {
  return (opcode << 27) | (uint32_t(reg) << 4);
}

// Waits for the command that was just stored in the channel. Errors win over done.
inline bool waitDone(const DeviceWindow &window, uint32_t channel) {
  for (uint32_t poll = 0; poll < kMaxPolls; ++poll) {
    if (poll != 0) IODelay(kPollDelayUs);
    const uint32_t status = window.read(channel + kChStatus);
    if ((status & kStatusError) != 0) return false;
    if ((status & kStatusDone) != 0) return true;
  }
  return false;
}

// Read-only access to one APID's peripheral.
class Observer {
 public:
  explicit Observer(uint32_t apid)
      : channel_(uint32_t(kObsStride * apid % kObsPageBytes)),
        window_(kSpmiObs + kObsStride * apid - channel_, kObsPageBytes, DeviceWindow::kReadWrite) {}

  bool valid() const { return window_.valid(); }
  bool read(uint8_t reg, uint8_t &value) const {
    window_.write(channel_ + kChCommand, byteCommand(kOpExtReadLong, reg));
    if (!waitDone(window_, channel_)) return false;
    value = uint8_t(window_.read(channel_ + kChReadData0));
    return true;
  }
  bool readPinRegs(uint8_t (&values)[pmicgpio::kPinRegCount]) const {
    for (uint32_t i = 0; i < pmicgpio::kPinRegCount; ++i)
      if (!read(pmicgpio::kPinRegs[i].offset, values[i])) return false;
    return true;
  }

 private:
  uint32_t channel_;                                    // offset inside the mapped page
  DeviceWindow window_;
};

// Write access to one APID's peripheral. Each write is confirmed through the observer.
class VerifiedWriter {
 public:
  VerifiedWriter(uint32_t apid, const Observer &observer)
      : observer_(observer),
        window_(kSpmiChnl + kSpmiChnlStride * apid, kSpmiChnlStride, DeviceWindow::kReadWrite) {}

  bool valid() const { return window_.valid(); }
  bool write(uint8_t reg, uint8_t value) const {
    window_.write(kChWriteData0, value);                // the command consumes it
    window_.write(kChCommand, byteCommand(kOpExtWriteLong, reg));
    uint8_t readback = 0;
    return waitDone(window_, 0) && observer_.read(reg, readback) && readback == value;
  }

 private:
  const Observer &observer_;
  DeviceWindow window_;
};

// Finds the APID of the reset pin's peripheral. Fills spmiOk, found, apid and owner.
inline void locateResetPin(PmicGpioState &state) {
  const DeviceWindow core(kSpmiCore, kSpmiCoreBytes, DeviceWindow::kReadOnly);
  const DeviceWindow cnfg(kSpmiCnfg, kSpmiCnfgBytes, DeviceWindow::kReadOnly);
  if (!core.valid() || !cnfg.valid()) return;

  const uint32_t version = core.read(kCoreVersion) >> 28;
  const uint32_t apids = core.read(kCoreFeatures) & 0x7ffu;
  if (version != kArbiterVersion || apids == 0 || apids > kMaxApids) return;
  state.spmiOk = true;

  bool matched = false;
  uint32_t ownMatches = 0;
  for (uint32_t apid = 0; apid < apids; ++apid) {
    const uint32_t ppid = (core.read(kCoreApidTable + 4u * apid) >> 8) & 0xfffu;
    if (ppid != kPtnResetPpid) continue;
    const uint32_t owner = cnfg.read(4u * apid) & 0x7u;
    if (owner == kApssEe) ++ownMatches;
    if (!matched || owner == kApssEe) {                 // our own entry beats a foreign one
      state.apid = apid;
      state.owner = owner;
    }
    matched = true;
  }
  state.found = matched && ownMatches <= 1;             // two entries of our own are ambiguous
}

// Puts the snapshot back with the pin disabled meanwhile. Carries on after errors; true only if
// every write was verified.
inline bool restorePinRegs(const VerifiedWriter &writer, const uint8_t (&saved)[pmicgpio::kPinRegCount]) {
  using namespace pmicgpio;
  bool verified = writer.write(kRegEnCtl, uint8_t(saved[kIdxEnable] & ~kPeriphEnable));
  for (uint32_t i = 0; i < kPinRegCount; ++i)
    if (!writer.write(kPinRegs[i].offset, saved[i])) verified = false;
  return verified;
}

}  // namespace spmiarb

// Writes nothing to the PMIC, but each register read stores a command in the observer channel.
inline PmicGpioState inspectPtn3222Reset() {
  PmicGpioState state;
  spmiarb::locateResetPin(state);
  if (!state.found) return state;

  const spmiarb::Observer observer(state.apid);
  if (!observer.valid()) return state;
  state.regsRead = observer.read(pmicgpio::kRegType, state.type) &&
                   observer.read(pmicgpio::kRegSubtype, state.subtype) &&
                   observer.readPinRegs(state.regs);
  return state;
}

// Returns true when the pin is driven high. *reason is set on every path if reason is non-null.
inline bool releasePtn3222Reset(const PmicGpioState &st, const char **reason) {
  using namespace pmicgpio;
  const auto finish = [reason](bool result, const char *text) {
    if (reason != nullptr) *reason = text;
    return result;
  };

  if (!st.spmiOk || !st.found || !st.regsRead) return finish(false, "SPMI/PPID probe incomplete");
  if (st.owner != spmiarb::kApssEe) return finish(false, "APID not owned by EE 0");
  if (st.type != kPmicGpioType || st.subtype != kPmicGpioSubtype)
    return finish(false, "unexpected PMIC GPIO type/subtype");
  if (st.released()) return finish(true, "already released, nothing written");

  const spmiarb::Observer observer(st.apid);
  const spmiarb::VerifiedWriter writer(st.apid, observer);
  if (!observer.valid() || !writer.valid()) return finish(false, "mapping the SPMI channels failed");

  uint8_t saved[kPinRegCount] = {};
  if (!observer.readPinRegs(saved)) return finish(false, "register snapshot failed, nothing written");

  // Keep the pin disabled until level and direction are set.
  if (!writer.write(kRegEnCtl, uint8_t(saved[kIdxEnable] & ~kPeriphEnable)))
    return finish(false, spmiarb::restorePinRegs(writer, saved)
                             ? "disabling GPIO 6 failed, rollback verified"
                             : "disabling GPIO 6 failed, ROLLBACK FAILED");

  for (const PinReg &reg : kPinRegs)
    if (!writer.write(reg.offset, reg.releaseValue))
      return finish(false, spmiarb::restorePinRegs(writer, saved)
                               ? "programming GPIO 6: write/readback mismatch, rollback verified"
                               : "programming GPIO 6: write/readback mismatch, ROLLBACK FAILED");

  return finish(true, "GPIO 6 driven high, all six registers verified");
}

}  // namespace y700usb
