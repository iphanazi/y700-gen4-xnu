// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task K4): the one choke point every UFS command passes, and the lists of controller registers and UIC commands the read mode may
// use. Written for this port (the references gate inside their command builders: reference A RootCommands.h hostPrepareTransfer checks the
// final UPIU before the doorbell, tb322fc RootCommands.h hostScsiIssue admits "read-side" opcodes under NATIVE_UFS_READ_ONLY); this
// keeps reference A's place (the bytes in the descriptor as the controller will fetch them, just before the doorbell) and replaces its
// write window by a fixed read-only list. Pure functions: tests/gate_test.cpp runs them on the build machine over every type, opcode and
// direction. A refusal is a panic in the driver (Y700UfsRead.cpp), never a skipped command.
//
// Allowed, nothing else: exactly what the read mode sends.
//   NOP OUT
//   COMMAND (no data out, W flag clear) to LUN 0 with TEST UNIT READY, INQUIRY, READ CAPACITY(10), READ CAPACITY(16) (SERVICE ACTION
//     IN(16) / 0x10; sent only when READ CAPACITY(10) says the LUN is larger than 2^32 blocks) or READ(10); and, the single exception to
//     LUN 0, REPORT LUNS to its well-known LU 0x81 and nowhere else
//   QUERY REQUEST to LUN 0: STANDARD READ REQUEST, READ ATTRIBUTE of bCurrentPowerMode (IDN 0x02, index 0, selector 0) only
//   UIC: DME_PEER_GET of PA_PWRMode (attribute 0x1571, selector 0) and DME_HIBERNATE_EXIT (argument 0) only
//   and, only with the boot argument y700-ufs-wake=1, at most once per boot and only after bCurrentPowerMode read UFS-PowerDown (0x33) or
//     UFS-Sleep (0x22): START STOP UNIT to the UFS Device well-known LU 0xD0 with exactly the CDB 1B 00 00 00 10 00 (POWER CONDITION =
//     ACTIVE, START=0, LOEJ=0, IMMED=0). It changes the device's power mode and nothing on the medium: Linux ufshcd_set_dev_pwr_mode sends the
//     same CDB to the same LU on resume, reference A and tb322fc in hostBringUp when the power mode is not 0x11 (the coordinator's decision,
//     2026-12-12, after the tablet showed 0x33). The latch below enforces "once" in the gate itself.
// REQUEST SENSE and READ(16) are on the task's list of allowed commands but the read mode does not send them (sense data comes back in the
// response UPIU; LUN 0's partition table is far below 2^32 blocks), so the gate refuses them too.
//
// W1 (docs/w1-ufs-data.md 1.2-1.3): only in the store's write build (Y700_UFS_DATA_WRITES=1), and only with a DataWindow that is sealed and not
// closed, two more commands pass: WRITE(10) to LUN 0 (UTRD direction 1, flags exactly W, CDB 2A with byte 1 = 00 or 08 (FUA), 1..32 blocks,
// bytes 10..15 of the CDB zero) whose whole range lies inside the window AND inside macos_data's fixed bounds (Y700UfsDataPlace.h), and, while
// frozen, only inside the window's header and bitmap blocks; and SYNCHRONIZE CACHE(10) to LUN 0 (CDB 35 and zeros, no data). Without the build
// flag none of this is compiled and every host-to-device transfer is refused as before. Ported from onepluspad-2pro-macos@403128f:
// drivers/soc/ufs/RootCommands.h:120-153 (hostPrepareTransfer's write window), 743-793 (the WRITE(10) and SYNCHRONIZE CACHE(10) CDBs).
#ifndef Y700_UFS_GATE_H
#define Y700_UFS_GATE_H
#include <stdint.h>
#include "Y700UfsDataPlace.h"
#ifndef Y700_UFS_DATA_WRITES
#define Y700_UFS_DATA_WRITES 0
#endif
#if Y700_UFS_DATA_WRITES != 0 && Y700_UFS_DATA_WRITES != 1
#error "Y700_UFS_DATA_WRITES is 0 or 1"
#endif

namespace y700ufs {

constexpr uint32_t kBlockBytes = 4096;

// The one wake: enabled by the boot argument, armed by the read mode right before it sends it (only after bCurrentPowerMode read 0x33 or
// 0x22, only if never used), consumed by gateCommand when it lets it through. A second arming, or a START STOP UNIT while not armed, fails.
struct WakeLatch { bool enabled, armed, used; };
static inline bool wakeArm (WakeLatch &w, uint32_t powerMode)
{
  const uint32_t m = powerMode & 0xff;
  if (!w.enabled || w.used || w.armed || (m != 0x33 && m != 0x22)) return false;
  w.armed = true;
  return true;
}
static const uint8_t kWakeCdb[16] = { 0x1b, 0, 0, 0, 0x10, 0 };

static inline uint32_t gateBe32 (const uint8_t *p) { return (uint32_t (p[0]) << 24) | (uint32_t (p[1]) << 16) | (uint32_t (p[2]) << 8) | p[3]; }
static inline uint32_t gateBe16 (const uint8_t *p) { return (uint32_t (p[0]) << 8) | p[1]; }
static inline uint32_t gateLe32 (const uint8_t *p) { return uint32_t (p[0]) | (uint32_t (p[1]) << 8) | (uint32_t (p[2]) << 16) | (uint32_t (p[3]) << 24); }

// The store's write window (W1). Its state changes only under the transport lock (Y700UfsRead.cpp). first/last: the sealed window, absolute LBAs.
struct DataWindow { uint64_t first, last; bool sealed, frozen, closed; };
static inline void windowClose (DataWindow &w) { w.closed = true; }            // for good; also in the read-only build, where nothing is sealed
static inline bool windowOpen (const DataWindow &w) { return w.sealed && !w.closed; }
#if Y700_UFS_DATA_WRITES
// Once per boot, only after the Data partition check passed (partitionOk), only at macos_data's first block and only with exactly the store's
// window size or the T1 test size; never after a close; never widened.
static inline bool windowSeal (DataWindow &w, bool partitionOk, uint64_t first, uint64_t blocks)
{
  if (!partitionOk || w.sealed || w.closed || first != kDataFirst || (blocks != kStoreWindowBlocks && blocks != kWtestBlocks)) return false;
  if (blocks - 1 > kDataLast - first) return false;
  w.first = first; w.last = first + blocks - 1; w.sealed = true; w.frozen = false;
  return true;
}
static inline void windowFreeze (DataWindow &w) { w.frozen = true; }
// The write range rule, by comparisons that cannot wrap: inside the window, inside macos_data's constants, and (frozen) inside the header and
// bitmap blocks only.
static inline const char *windowAdmits (const DataWindow *w, uint64_t lba, uint32_t blocks)
{
  if (!w || !windowOpen (*w)) return "WRITE(10) without an open data window";
  if (blocks < 1 || blocks > kMaxWriteBlocks) return "WRITE(10) block count";
  if (lba < w->first || lba > w->last || uint64_t (blocks - 1) > w->last - lba) return "WRITE(10) outside the data window";
  if (lba < kDataFirst || lba > kDataLast || uint64_t (blocks - 1) > kDataLast - lba) return "WRITE(10) outside macos_data";
  if (w->frozen && (lba - w->first > kStoreBitmapBlocks || uint64_t (blocks - 1) > kStoreBitmapBlocks - (lba - w->first)))
    return "WRITE(10) to the page area while frozen";
  return nullptr;
}
#endif

// The SCSI part: cdb is the 16 bytes of the COMMAND UPIU at offset 16, toHost the R flag, bytes the expected transfer length.
static inline const char *gateCdb (const uint8_t *cdb, uint8_t lun, bool toHost, uint32_t bytes, WakeLatch *wake, bool toDevice = false,
                                   const DataWindow *win = nullptr)
{
  const bool none = !toHost && !toDevice && bytes == 0, in = toHost && bytes > 0;
#if Y700_UFS_DATA_WRITES
  if (toDevice || cdb[0] == 0x2a || cdb[0] == 0x35) {        // W1: the only two medium/cache commands, LUN 0 only
    if (lun != 0) return "WRITE(10)/SYNCHRONIZE CACHE to a LUN other than 0";
    for (unsigned i = 10; i < 16; ++i) if (cdb[i]) return "WRITE(10)/SYNCHRONIZE CACHE with bytes past the 10-byte CDB";
    if (cdb[0] == 0x35) {
      for (unsigned i = 1; i < 10; ++i) if (cdb[i]) return "SYNCHRONIZE CACHE(10) other than 35 and zeros";
      if (!none) return "SYNCHRONIZE CACHE(10) with data";
      return win && windowOpen (*win) ? nullptr : "SYNCHRONIZE CACHE(10) without an open data window";
    }
    if (cdb[0] != 0x2a || !toDevice || toHost || !bytes) return "host-to-device transfer other than WRITE(10)";
    if (cdb[1] != 0x00 && cdb[1] != 0x08) return "WRITE(10) byte 1 other than 00 or 08 (FUA)";
    if (cdb[6] || cdb[9]) return "WRITE(10) group or control byte";
    const uint32_t blocks = gateBe16 (cdb + 7);
    if (!blocks || uint64_t (blocks) * kBlockBytes != bytes) return "WRITE(10) length differs from the data";
    return windowAdmits (win, gateBe32 (cdb + 2), blocks);
  }
#else
  (void) toDevice; (void) win;
#endif
  if (cdb[0] == 0x1b || lun == 0xd0) {                        // START STOP UNIT: only the one wake (see above)
    if (lun != 0xd0) return "START STOP UNIT to a LU other than 0xD0";
    for (unsigned i = 0; i < 16; ++i) if (cdb[i] != kWakeCdb[i]) return "START STOP UNIT other than POWER CONDITION ACTIVE (1B 00 00 00 10 00), or another command to 0xD0";
    if (!none) return "START STOP UNIT with data";
    if (!wake || !wake->enabled) return "START STOP UNIT without y700-ufs-wake=1";
    if (wake->used) return "a second START STOP UNIT";
    if (!wake->armed) return "START STOP UNIT not armed (bCurrentPowerMode was not 0x33 or 0x22)";
    wake->armed = false; wake->used = true;
    return nullptr;
  }
  if (cdb[0] == 0xa0) {                                       // REPORT LUNS: only to its well-known LU, allocation length cdb[6..9]
    if (lun != 0x81) return "REPORT LUNS to a LU other than 0x81";
    return in && bytes <= gateBe32 (cdb + 6) + 3U ? nullptr : "REPORT LUNS shape";
  }
  if (lun != 0) return "SCSI command to a LUN other than 0";
  switch (cdb[0]) {
    case 0x00:                                                  // TEST UNIT READY
      return none ? nullptr : "TEST UNIT READY with data";
    case 0x12:                                                  // INQUIRY: allocation length cdb[3..4]
      return in && bytes <= gateBe16 (cdb + 3) + 3U ? nullptr : "INQUIRY shape";
    case 0x25:                                                  // READ CAPACITY(10)
      return in && bytes == 8 ? nullptr : "READ CAPACITY(10) shape";
    case 0x9e:                                                  // SERVICE ACTION IN(16): only READ CAPACITY(16)
      return (cdb[1] & 0x1f) == 0x10 && in && bytes <= gateBe32 (cdb + 10) + 3U ? nullptr : "SERVICE ACTION IN other than READ CAPACITY(16)";
    case 0x28: {                                                // READ(10): no protection bits, transfer length cdb[7..8] blocks
      const uint32_t blocks = gateBe16 (cdb + 7);
      return in && !(cdb[1] & 0xe0) && blocks && uint64_t (blocks) * kBlockBytes == bytes ? nullptr : "READ(10) shape";
    }
    default:
      return "SCSI opcode not on the read-only list";
  }
}

// The layout the read mode uses (reference A RootTransportLayout.h): response UPIU at 512 in the command descriptor, PRDT at 1024.
constexpr uint32_t kGateRspOffset = 512, kGatePrdtOffset = 1024;

// The whole command: utrd the 32-byte transfer request descriptor, ucd the command descriptor as the CPU sees it and ucdPhys its physical
// address, prdt its PRDT (at kGatePrdtOffset), dataBytes the bytes to transfer, prdtEntries the PRDT's entry count, dataPhys the one data
// buffer. The descriptor must point at exactly this command descriptor and this buffer, so that what is checked is what the controller
// fetches. nullptr: allowed.
static inline const char *gateCommand (const uint8_t *utrd, const uint8_t *ucd, uint64_t ucdPhys, const uint8_t *prdt, uint32_t dataBytes,
                                       uint32_t prdtEntries, uint64_t dataPhys, WakeLatch *wake = nullptr, const DataWindow *win = nullptr)
{
  if ((uint64_t (gateLe32 (utrd + 20)) << 32 | gateLe32 (utrd + 16)) != ucdPhys) return "UTRD names another command descriptor";
  if (gateLe32 (utrd + 24) != ((kGateRspOffset >> 2) << 16 | (512U >> 2))) return "UTRD response place differs";
  if (gateLe32 (utrd + 28) != ((kGatePrdtOffset >> 2) << 16 | prdtEntries)) return "UTRD PRDT place or length differs";
  if (prdtEntries && ((uint64_t (gateLe32 (prdt + 4)) << 32 | gateLe32 (prdt)) != dataPhys || gateLe32 (prdt + 8) || gateLe32 (prdt + 12) != dataBytes - 1))
    return "PRDT entry is not the data buffer";
  const uint32_t d0 = gateLe32 (utrd);
  const uint32_t type = d0 >> 28, direction = (d0 >> 25) & 3;
  if (type != 1) return "UTRD command type is not UFS storage";
  if (d0 & ~(0xf0000000U | (3U << 25) | (1U << 24))) return "UTRD dword 0 has other bits (crypto, command id)";
#if Y700_UFS_DATA_WRITES
  if (direction == 1 && !(ucd[0] == 0x01 && ucd[1] == 0x20)) return "UTRD direction host to device for other than a W COMMAND";
#else
  if (direction == 1) return "UTRD direction host to device";
#endif
  if (direction == 3) return "UTRD direction reserved";
  if ((direction != 0) != (dataBytes != 0)) return "UTRD direction does not match the data";
  if (prdtEntries != (dataBytes ? 1U : 0U)) return "PRDT is not one entry for the data";
  switch (ucd[0]) {
    case 0x00:                                                  // NOP OUT
      if (direction || ucd[1] || ucd[2] || gateBe16 (ucd + 10)) return "NOP OUT shape";
      return nullptr;
    case 0x01: {                                                // COMMAND
      const uint8_t flags = ucd[1];
#if Y700_UFS_DATA_WRITES
      if (flags & 0x20) {                                       // W1: W exactly, host to device, only WRITE(10) (gateCdb)
        if (flags != 0x20 || direction != 1) return "COMMAND W flag other than exactly W with direction host to device";
        if (ucd[8] || gateBe16 (ucd + 10)) return "COMMAND with extra header or data segment";
        if (gateBe32 (ucd + 12) != dataBytes) return "COMMAND transfer length differs from the PRDT";
        return gateCdb (ucd + 16, ucd[2], false, dataBytes, wake, true, win);
      }
      if (direction == 1) return "UTRD direction host to device without the W flag";
#else
      if (flags & 0x20) return "COMMAND with the W (write) flag";
#endif
#if Y700_UFS_DATA_WRITES
      if (ucd[16] == 0x35 && flags) return "SYNCHRONIZE CACHE(10) with flags";
#endif
      if (flags & ~0x43) return "COMMAND flags";
      if (((flags & 0x40) != 0) != (direction == 2)) return "COMMAND R flag does not match the direction";
      if (ucd[8] || gateBe16 (ucd + 10)) return "COMMAND with extra header or data segment";
      if (gateBe32 (ucd + 12) != dataBytes) return "COMMAND transfer length differs from the PRDT";
      return gateCdb (ucd + 16, ucd[2], direction == 2, dataBytes, wake, false, win);
    }
    case 0x16:                                                  // QUERY REQUEST
      if (direction || dataBytes) return "QUERY with data";
      if (ucd[2]) return "QUERY to a LUN other than 0";
      if (ucd[5] != 0x01) return "QUERY function is not STANDARD READ REQUEST";
      if (ucd[12] != 0x03) return "QUERY opcode is not READ ATTRIBUTE";
      if (ucd[13] != 0x02 || ucd[14] || ucd[15]) return "QUERY attribute is not bCurrentPowerMode";
      if (gateBe16 (ucd + 10)) return "QUERY with a data segment";
      return nullptr;
    default:
      return "UPIU type not on the read-only list";
  }
}

// y700-ufs-expect-gpt=LABELID,COUNT (not a gate; pure, so tested here too): exactly a 36-character GUID 8-4-4-4-12 of hex digits, a comma,
// then 1..3 decimal digits with a value of 0..128, and nothing else. On success guid gets the GUID in upper case (as the driver prints it).
static inline bool parseExpectGpt (const char *s, char guid[37], unsigned *count)
{
  for (unsigned i = 0; i < 36; ++i) {
    char c = s[i];
    if (i == 8 || i == 13 || i == 18 || i == 23) { if (c != '-') return false; }
    else if (c >= 'a' && c <= 'f') c = char (c - 32);
    else if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F'))) return false;
    guid[i] = c;
  }
  guid[36] = 0;
  if (s[36] != ',') return false;
  unsigned value = 0, digits = 0;
  for (const char *p = s + 37; *p; ++p, ++digits) {
    if (*p < '0' || *p > '9' || digits == 3) return false;
    value = value * 10 + unsigned (*p - '0');
  }
  if (!digits || value > 128) return false;
  *count = value;
  return true;
}

// UIC commands of the read mode (Y700UfsRead.cpp wakeLink), as command and argument 1: DME_PEER_GET (0x03) of PA_PWRMode (0x1571 << 16),
// DME_HIBERNATE_EXIT (0x18) with 0. linkCommand checks the pair before it writes anything; gateHcSet checks each register value.
constexpr uint32_t kUicPeerPowerMode = 0x1571U << 16;
static inline bool gateUic (uint32_t command, uint32_t argument)
{
  return (command == 0x03 && argument == kUicPeerPowerMode) || (command == 0x18 && argument == 0);
}

// IS bits the read mode clears (write one to clear): UTRCS (0) before a command; the UIC ones before and after a UIC command: UE (2),
// UPMS (4), UHXS (5), UHES (6), UCCS (10).
constexpr uint32_t kIsUe = 1U << 2, kIsUpms = 1U << 4, kIsUhxs = 1U << 5, kIsUhes = 1U << 6, kIsUccs = 1U << 10;
constexpr uint32_t kIsUic = kIsUe | kIsUpms | kIsUhxs | kIsUhes | kIsUccs, kIsClearable = 1U | kIsUic;

// Controller registers the read mode may set, and the values. The doorbell (0x58) and the UIC command registers are set only by their own
// gates; everything else (HCE, the task management list, UTRLCLR, vendor registers) is refused.
enum class HcUse { Plain, Doorbell, Uic };
static inline bool gateHcSet (unsigned offset, uint32_t value, HcUse use)
{
  switch (offset) {
    case 0x18: return use == HcUse::Plain && value == 0;                    // AHIT: auto-hibernate off
    case 0x20: return use == HcUse::Plain && !(value & ~kIsClearable);     // IS: write one to clear, only UTRCS and the UIC bits
    case 0x24: return use == HcUse::Plain && value == 0;                    // IE: all interrupts masked (the read mode polls)
    case 0x4c: return use == HcUse::Plain && value == 0;                    // UTRIACR: no completion aggregation
    case 0x50: case 0x54: return use == HcUse::Plain;                       // UTRLBA, UTRLBAU: our request list
    case 0x60: return use == HcUse::Plain && value <= 1;                    // UTRLRSR: stop or run the list
    case 0x58: return use == HcUse::Doorbell && value == 1;                 // UTRLDBR: slot 0 only
    case 0x90: return use == HcUse::Uic && (value == 0x03 || value == 0x18);            // UICCMD
    case 0x94: return use == HcUse::Uic && (value == kUicPeerPowerMode || value == 0);  // UICCMDARG1
    case 0x98: case 0x9c: return use == HcUse::Uic && value == 0;                      // UICCMDARG2, 3
    default: return false;
  }
}
}
#endif
