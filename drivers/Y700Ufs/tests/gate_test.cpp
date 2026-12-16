// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task K4): runs Y700UfsGate.h on the build machine over every UPIU type, every SCSI opcode, every UTRD direction and both values of the
// R and W flags, and checks that exactly the read-only list passes. drivers/Y700Ufs/compile.py builds and runs it; any failure stops the build.
//   c++ -std=c++17 -I drivers/Y700Ufs drivers/Y700Ufs/tests/gate_test.cpp -o gate_test && ./gate_test
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <initializer_list>
#include "Y700UfsGate.h"
using namespace y700ufs;

static int failures = 0, passed = 0;
static void expect (bool ok, const char *what, unsigned a = 0, unsigned b = 0, unsigned c = 0)
{
  if (ok) { ++passed; return; }
  ++failures;
  if (failures < 40) std::printf ("FAIL %s (%#x %#x %#x)\n", what, a, b, c);
}

struct Cmd { uint8_t utrd[32], ucd[32], prdt[16]; uint32_t bytes, entries; };
constexpr uint64_t kUcdPhys = 0x8c0001000ULL, kDataPhys = 0x8c0003000ULL;
static void put32le (uint8_t *p, uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = uint8_t (v >> (8 * i)); }
static void put32be (uint8_t *p, uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = uint8_t (v >> (24 - 8 * i)); }

// A descriptor as Y700UfsRead.cpp submit() builds it.
static Cmd make (uint8_t type, unsigned direction, uint8_t flags, uint8_t lun, const uint8_t *cdb, unsigned cdbLength, uint32_t bytes)
{
  Cmd c; std::memset (&c, 0, sizeof c);
  put32le (c.utrd, 0x10000000U | (direction << 25));
  c.entries = bytes ? 1 : 0;
  put32le (c.utrd + 16, uint32_t (kUcdPhys)); put32le (c.utrd + 20, uint32_t (kUcdPhys >> 32));
  put32le (c.utrd + 24, (512 >> 2) | ((512 >> 2) << 16));
  put32le (c.utrd + 28, c.entries | ((1024 >> 2) << 16));
  if (bytes) { put32le (c.prdt, uint32_t (kDataPhys)); put32le (c.prdt + 4, uint32_t (kDataPhys >> 32)); put32le (c.prdt + 12, bytes - 1); }
  c.ucd[0] = type; c.ucd[1] = flags; c.ucd[2] = lun;
  put32be (c.ucd + 12, bytes);
  if (cdb) std::memcpy (c.ucd + 16, cdb, cdbLength);
  c.bytes = bytes;
  return c;
}
static bool allowed (const Cmd &c) { return gateCommand (c.utrd, c.ucd, kUcdPhys, c.prdt, c.bytes, c.entries, kDataPhys) == nullptr; }

// The descriptor must point at the checked command descriptor and the one data buffer.
static void binding ()
{
  const uint8_t r10[10] = {0x28, 0, 0, 0, 0, 0, 0, 0, 1, 0};
  Cmd c = make (1, 2, 0x40, 0, r10, 10, 4096); expect (allowed (c), "binding: the real shape");
  Cmd a = c; put32le (a.utrd + 16, uint32_t (kUcdPhys + 0x1000)); expect (!allowed (a), "binding: another command descriptor");
  Cmd b = c; put32le (b.utrd + 20, 1); expect (!allowed (b), "binding: command descriptor high word");
  Cmd d = c; put32le (d.prdt, uint32_t (kDataPhys + 4096)); expect (!allowed (d), "binding: another data buffer");
  Cmd e = c; put32le (e.prdt + 12, 8191); expect (!allowed (e), "binding: PRDT longer than the command");
  Cmd f = c; put32le (f.utrd + 28, 2 | ((1024 >> 2) << 16)); expect (!allowed (f), "binding: two PRDT entries");
  Cmd g = c; put32le (g.utrd + 28, 1 | ((2048 >> 2) << 16)); expect (!allowed (g), "binding: PRDT elsewhere");
  Cmd h = c; put32le (h.utrd + 24, (512 >> 2) | ((256 >> 2) << 16)); expect (!allowed (h), "binding: response elsewhere");
}

// The commands the driver sends, in their real shapes.
static void driverCommands ()
{
  Cmd nop = make (0x00, 0, 0, 0, nullptr, 0, 0); nop.ucd[3] = 1; expect (allowed (nop), "NOP OUT");
  Cmd q = make (0x16, 0, 0, 0, nullptr, 0, 0); q.ucd[3] = 1; q.ucd[5] = 0x01; q.ucd[12] = 0x03; q.ucd[13] = 0x02; expect (allowed (q), "QUERY READ ATTRIBUTE bCurrentPowerMode");
  const uint8_t tur[6] = {0}; expect (allowed (make (1, 0, 0, 0, tur, 6, 0)), "TEST UNIT READY");
  const uint8_t inq[6] = {0x12, 0, 0, 0, 36, 0}; expect (allowed (make (1, 2, 0x40, 0, inq, 6, 36)), "INQUIRY 36");
  const uint8_t c10[10] = {0x25}; expect (allowed (make (1, 2, 0x40, 0, c10, 10, 8)), "READ CAPACITY(10)");
  const uint8_t c16[16] = {0x9e, 0x10, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 32, 0, 0}; expect (allowed (make (1, 2, 0x40, 0, c16, 16, 32)), "READ CAPACITY(16)");
  const uint8_t rl[12] = {0xa0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0}; expect (allowed (make (1, 2, 0x40, 0x81, rl, 12, 256)), "REPORT LUNS to 0x81");
  const uint8_t r10[10] = {0x28, 0, 0, 0, 0, 0, 0, 0, 2, 0}; expect (allowed (make (1, 2, 0x40, 0, r10, 10, 8192)), "READ(10) 2 blocks");
  // On the task's list but not sent by the read mode, so refused as well.
  const uint8_t r16[16] = {0x88, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 4, 0, 0}; expect (!allowed (make (1, 2, 0x40, 0, r16, 16, 16384)), "READ(16) refused");
  const uint8_t rs[6] = {0x03, 0, 0, 0, 20, 0}; expect (!allowed (make (1, 2, 0x40, 0, rs, 6, 20)), "REQUEST SENSE refused");
  expect (!allowed (make (1, 2, 0x40, 0, rl, 12, 256)), "REPORT LUNS to LUN 0 refused");
  // LUNs: every LUN for every command the read mode sends; only LUN 0, and 0x81 only for REPORT LUNS.
  for (unsigned lun = 0; lun < 256; ++lun) {
    expect (allowed (make (1, 0, 0, uint8_t (lun), tur, 6, 0)) == (lun == 0), "TEST UNIT READY LUN", lun);
    expect (allowed (make (1, 2, 0x40, uint8_t (lun), inq, 6, 36)) == (lun == 0), "INQUIRY LUN", lun);
    expect (allowed (make (1, 2, 0x40, uint8_t (lun), c10, 10, 8)) == (lun == 0), "READ CAPACITY(10) LUN", lun);
    expect (allowed (make (1, 2, 0x40, uint8_t (lun), c16, 16, 32)) == (lun == 0), "READ CAPACITY(16) LUN", lun);
    expect (allowed (make (1, 2, 0x40, uint8_t (lun), r10, 10, 8192)) == (lun == 0), "READ(10) LUN", lun);
    expect (allowed (make (1, 2, 0x40, uint8_t (lun), rl, 12, 256)) == (lun == 0x81), "REPORT LUNS LUN", lun);
    Cmd ql = q; ql.ucd[2] = uint8_t (lun); expect (allowed (ql) == (lun == 0), "QUERY LUN", lun);
    Cmd nl = nop; nl.ucd[2] = uint8_t (lun); expect (allowed (nl) == (lun == 0), "NOP OUT LUN", lun);
  }
}

// Every opcode in every direction/flag combination: only the six opcodes the read mode sends may pass, and never with direction 1 or the W flag.
static void everyOpcode ()
{
  const uint8_t ok[] = {0x00, 0x12, 0x25, 0x9e, 0xa0, 0x28};
  for (unsigned op = 0; op < 256; ++op) {
    const bool listed = std::memchr (ok, int (op), sizeof ok) != nullptr;
    for (unsigned direction = 0; direction < 4; ++direction)
      for (unsigned flags = 0; flags < 256; flags += 0x20)
        for (uint32_t bytes : {0U, 8U, 4096U, 8192U}) {
          uint8_t cdb[16] = {uint8_t (op), 0x10, 0, 0, 255, 0, 0, 0, 2, 0, 0, 0, 0, 2, 0, 0};
          if (op == 0x28) { cdb[1] = 0; cdb[7] = 0; cdb[8] = uint8_t (bytes / 4096); }
          if (op == 0x88) { cdb[1] = 0; cdb[13] = uint8_t (bytes / 4096); }
          if (op == 0xa0) { cdb[6] = 0; cdb[7] = 0; cdb[8] = 0x10; cdb[9] = 0; }
          if (op == 0x12) { cdb[3] = 0x10; cdb[4] = 0; }
          if (op == 0x9e) { cdb[10] = 0; cdb[11] = 0; cdb[12] = 0x20; cdb[13] = 0; }
          const Cmd c = make (1, direction, uint8_t (flags), 0, cdb, 16, bytes);
          const bool pass = allowed (c);
          if (direction == 1 || direction == 3 || (flags & 0x20)) expect (!pass, "direction 1/3 or W flag passed", op, direction, flags);
          if (!listed) expect (!pass, "unlisted opcode passed", op, direction, flags);
        }
  }
  // The ones that matter most, by name, in the shape most likely to pass (data in, R flag).
  const struct { uint8_t op; const char *name; } bad[] = {
    {0x2a, "WRITE(10)"}, {0x8a, "WRITE(16)"}, {0xaa, "WRITE(12)"}, {0x0a, "WRITE(6)"}, {0x2e, "WRITE AND VERIFY(10)"}, {0x41, "WRITE SAME(10)"},
    {0x93, "WRITE SAME(16)"}, {0x42, "UNMAP"}, {0x35, "SYNCHRONIZE CACHE(10)"}, {0x91, "SYNCHRONIZE CACHE(16)"}, {0x04, "FORMAT UNIT"},
    {0x1b, "START STOP UNIT"}, {0x3b, "WRITE BUFFER"}, {0x3c, "READ BUFFER"}, {0xb5, "SECURITY PROTOCOL OUT"}, {0xa2, "SECURITY PROTOCOL IN"},
    {0x15, "MODE SELECT(6)"}, {0x55, "MODE SELECT(10)"}, {0x1a, "MODE SENSE(6)"}, {0x5a, "MODE SENSE(10)"}, {0x2f, "VERIFY(10)"},
    {0x34, "PRE-FETCH(10)"}, {0x90, "PRE-FETCH(16)"}, {0x08, "READ(6)"}, {0xa8, "READ(12)"}, {0x01, "REZERO"}, {0x07, "REASSIGN BLOCKS"},
    {0x03, "REQUEST SENSE"}, {0x88, "READ(16)"},
    {0xb0, "?"}, {0xc0, "vendor"}, {0xff, "vendor"},
  };
  for (const auto &b : bad) {
    uint8_t cdb[16] = {b.op, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0};
    expect (!allowed (make (1, 2, 0x40, 0, cdb, 16, 4096)), b.name, b.op);
    expect (!allowed (make (1, 0, 0, 0, cdb, 16, 0)), b.name, b.op);
  }
  // SERVICE ACTION IN(16) other than READ CAPACITY(16).
  for (unsigned sa = 0; sa < 32; ++sa) {
    uint8_t cdb[16] = {0x9e, uint8_t (sa), 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 32, 0, 0};
    expect (allowed (make (1, 2, 0x40, 0, cdb, 16, 32)) == (sa == 0x10), "SERVICE ACTION IN service action", sa);
  }
  // A read whose length does not match the data, or with protection bits.
  uint8_t r10[10] = {0x28, 0, 0, 0, 0, 0, 0, 0, 2, 0};
  expect (!allowed (make (1, 2, 0x40, 0, r10, 10, 4096)), "READ(10) length mismatch");
  r10[1] = 0x20; expect (!allowed (make (1, 2, 0x40, 0, r10, 10, 8192)), "READ(10) RDPROTECT");
}

// UPIU types: only NOP OUT, COMMAND and QUERY REQUEST; the query only as a standard read of a descriptor, attribute or flag.
static void everyType ()
{
  for (unsigned type = 0; type < 256; ++type) {
    Cmd c = make (uint8_t (type), 0, 0, 0, nullptr, 0, 0);
    if (type == 0x16) { c.ucd[5] = 0x01; c.ucd[12] = 0x03; c.ucd[13] = 0x02; }
    const bool pass = allowed (c);
    expect (pass == (type == 0x00 || type == 0x01 || type == 0x16), "UPIU type", type);
  }
  for (unsigned function = 0; function < 256; ++function)
    for (unsigned op = 0; op < 256; ++op) {
      Cmd c = make (0x16, 0, 0, 0, nullptr, 0, 0);
      c.ucd[5] = uint8_t (function); c.ucd[12] = uint8_t (op);
      if (op == 3) c.ucd[13] = 0x02;
      expect (allowed (c) == (function == 1 && op == 3), "QUERY function/opcode", function, op);
    }
  Cmd q = make (0x16, 2, 0x40, 0, nullptr, 0, 4096); q.ucd[5] = 1; q.ucd[12] = 3; q.ucd[13] = 2; expect (!allowed (q), "QUERY with data");
  // READ ATTRIBUTE: only bCurrentPowerMode (IDN 0x02), index 0, selector 0; READ DESCRIPTOR and READ FLAG refused whatever the IDN.
  for (unsigned idn = 0; idn < 256; ++idn) {
    Cmd a = make (0x16, 0, 0, 0, nullptr, 0, 0); a.ucd[5] = 1; a.ucd[12] = 3; a.ucd[13] = uint8_t (idn);
    expect (allowed (a) == (idn == 2), "READ ATTRIBUTE IDN", idn);
    Cmd d = a; d.ucd[12] = 1; expect (!allowed (d), "READ DESCRIPTOR", idn);
    Cmd f = a; f.ucd[12] = 5; expect (!allowed (f), "READ FLAG", idn);
  }
  Cmd ix = make (0x16, 0, 0, 0, nullptr, 0, 0); ix.ucd[5] = 1; ix.ucd[12] = 3; ix.ucd[13] = 2; ix.ucd[14] = 1; expect (!allowed (ix), "READ ATTRIBUTE index 1");
  Cmd se = ix; se.ucd[14] = 0; se.ucd[15] = 1; expect (!allowed (se), "READ ATTRIBUTE selector 1");
  Cmd nop = make (0x00, 2, 0, 0, nullptr, 0, 4096); expect (!allowed (nop), "NOP OUT with data");
  Cmd dout = make (0x02, 1, 0, 0, nullptr, 0, 4096); expect (!allowed (dout), "DATA OUT");
  // Other UTRD fields: crypto enable, a command type other than UFS storage.
  const uint8_t tur[6] = {0};
  Cmd ce = make (1, 0, 0, 0, tur, 6, 0); put32le (ce.utrd, 0x10000000U | (1U << 23)); expect (!allowed (ce), "crypto enable bit");
  Cmd ct = make (1, 0, 0, 0, tur, 6, 0); put32le (ct.utrd, 0x00000000U); expect (!allowed (ct), "command type 0");
  // LUNs: RPMB (0xc4), UFS Device (0xd0), BOOT (0xb0) well-known LUs, and 0x81 for anything but REPORT LUNS.
  for (uint8_t lun : {0xc4, 0xd0, 0xb0, 0x81, 0x20}) expect (!allowed (make (1, 0, 0, lun, tur, 6, 0)), "LUN", lun);
}

static void registers ()
{
  for (unsigned off = 0; off < 0x400; off += 4)
    for (uint32_t v : {0U, 1U, 2U, 0xffffffffU})
      for (HcUse use : {HcUse::Plain, HcUse::Doorbell, HcUse::Uic}) {
        const bool pass = gateHcSet (off, v, use);
        if (off == 0x34) expect (!pass, "HCE write", off, v);
        if (off >= 0x70 && off <= 0x80) expect (!pass, "task management list write", off, v);
        if (off == 0x5c) expect (!pass, "UTRLCLR write", off, v);
        if (off == 0x58) expect (pass == (use == HcUse::Doorbell && v == 1), "doorbell", off, v, unsigned (use));
        if (off == 0x90) expect (!pass || use == HcUse::Uic, "UICCMD", off, v, unsigned (use));
        if (pass) expect (off == 0x18 || off == 0x20 || off == 0x24 || off == 0x4c || off == 0x50 || off == 0x54 || off == 0x60 || off == 0x58 ||
                          (off >= 0x90 && off <= 0x9c), "unlisted register", off, v);
      }
  for (unsigned cmd = 0; cmd < 256; ++cmd)
    for (uint32_t arg : {0U, kUicPeerPowerMode, 0x15710001U, 0x15600000U, 0x15680000U, 0xd0410000U, 0xffffffffU})
      expect (gateUic (cmd, arg) == ((cmd == 0x03 && arg == kUicPeerPowerMode) || (cmd == 0x18 && arg == 0)), "UIC command/argument", cmd, arg);
  expect (!gateUic (0x01, kUicPeerPowerMode), "DME_GET refused");
  for (unsigned bit = 0; bit < 32; ++bit)
    expect (gateHcSet (0x20, 1U << bit, HcUse::Plain) == (bit == 0 || bit == 2 || bit == 4 || bit == 5 || bit == 6 || bit == 10), "IS bit", bit);
  expect (gateHcSet (0x20, kIsClearable, HcUse::Plain) && !gateHcSet (0x20, 0x71880, HcUse::Plain), "IS: UIC bits yes, fatal bits no");
  for (unsigned v = 0; v < 256; ++v) expect (gateHcSet (0x90, v, HcUse::Uic) == (v == 0x03 || v == 0x18), "UICCMD value", v);
  for (uint32_t v : {0U, kUicPeerPowerMode, 0x15710001U, 1U, 0xffffffffU}) {
    expect (gateHcSet (0x94, v, HcUse::Uic) == (v == 0 || v == kUicPeerPowerMode), "UICCMDARG1 value", v);
    expect (gateHcSet (0x98, v, HcUse::Uic) == (v == 0), "UICCMDARG2 value", v);
    expect (gateHcSet (0x9c, v, HcUse::Uic) == (v == 0), "UICCMDARG3 value", v);
  }
}

// The one wake: START STOP UNIT 1B 00 00 00 10 00 to LU 0xD0, only with y700-ufs-wake=1, only armed after bCurrentPowerMode 0x33 or 0x22, once.
static bool wakeAllowed (const Cmd &c, WakeLatch &w) { return gateCommand (c.utrd, c.ucd, kUcdPhys, c.prdt, c.bytes, c.entries, kDataPhys, &w) == nullptr; }
static void wake ()
{
  const uint8_t ssu[6] = {0x1b, 0, 0, 0, 0x10, 0};
  const Cmd c = make (1, 0, 0, 0xd0, ssu, 6, 0);
  { WakeLatch w = {false, false, false}; expect (!wakeArm (w, 0x33) && !wakeAllowed (c, w), "wake without y700-ufs-wake=1"); }
  { WakeLatch w = {true, false, false}; expect (!wakeAllowed (c, w), "wake not armed"); }
  for (unsigned m = 0; m < 256; ++m) { WakeLatch w = {true, false, false}; expect (wakeArm (w, m) == (m == 0x33 || m == 0x22), "arming by power mode", m); }
  { WakeLatch w = {true, false, false};
    expect (wakeArm (w, 0x33) && wakeAllowed (c, w), "the one wake");
    expect (w.used && !w.armed, "the wake is consumed");
    expect (!wakeArm (w, 0x33) && !wakeAllowed (c, w), "a second wake refused"); }
  { WakeLatch w = {true, false, false}; expect (wakeArm (w, 0x22) && !wakeArm (w, 0x22), "armed twice"); expect (allowed (c) == false, "wake without a latch"); }
  // Every variant, each with a freshly armed latch: only the exact CDB to 0xD0 passes, and a refusal does not consume the latch.
  for (unsigned byte = 1; byte < 16; ++byte)
    for (unsigned v = 0; v < 256; ++v) {
      uint8_t cdb[16] = {0x1b, 0, 0, 0, 0x10, 0};
      cdb[byte] = uint8_t (v);
      WakeLatch w = {true, false, false}; wakeArm (w, 0x33);
      const bool exact = std::memcmp (cdb, kWakeCdb, 16) == 0;
      expect (wakeAllowed (make (1, 0, 0, 0xd0, cdb, 16, 0), w) == exact, "START STOP UNIT byte", byte, v);
      if (!exact) expect (w.armed && !w.used, "a refused wake leaves the latch armed", byte, v);
    }
  for (unsigned pc = 0; pc < 16; ++pc)
    for (unsigned low = 0; low < 16; ++low) {                    // byte 4: POWER CONDITION (7:4), LOEJ (1), START (0)
      uint8_t cdb[6] = {0x1b, 0, 0, 0, uint8_t (pc << 4 | low), 0};
      WakeLatch w = {true, false, false}; wakeArm (w, 0x33);
      expect (wakeAllowed (make (1, 0, 0, 0xd0, cdb, 6, 0), w) == (pc == 1 && low == 0), "POWER CONDITION/LOEJ/START", pc, low);
    }
  for (unsigned lun = 0; lun < 256; ++lun) { WakeLatch w = {true, false, false}; wakeArm (w, 0x33);
    expect (wakeAllowed (make (1, 0, 0, uint8_t (lun), ssu, 6, 0), w) == (lun == 0xd0), "START STOP UNIT LUN", lun); }
  { WakeLatch w = {true, false, false}; wakeArm (w, 0x33); expect (!wakeAllowed (make (1, 2, 0x40, 0xd0, ssu, 6, 4096), w), "START STOP UNIT with data"); }
  { WakeLatch w = {true, false, false}; wakeArm (w, 0x33); Cmd wf = make (1, 0, 0x20, 0xd0, ssu, 6, 0); expect (!wakeAllowed (wf, w), "START STOP UNIT with W flag"); }
  // Nothing else may go to 0xD0, armed or not.
  const uint8_t tur[6] = {0}, inq[6] = {0x12, 0, 0, 0, 36, 0};
  { WakeLatch w = {true, false, false}; wakeArm (w, 0x33);
    expect (!wakeAllowed (make (1, 0, 0, 0xd0, tur, 6, 0), w) && !wakeAllowed (make (1, 2, 0x40, 0xd0, inq, 6, 36), w), "other commands to 0xD0"); }
}

static void expectGpt ()
{
  char g[37]; unsigned n = 999;
  expect (parseExpectGpt ("74CB5D8F-E2DC-C4F9-3A97-F32FE53ADFAA,16", g, &n) && n == 16 && !std::strcmp (g, "74CB5D8F-E2DC-C4F9-3A97-F32FE53ADFAA"), "expect-gpt good");
  expect (parseExpectGpt ("74cb5d8f-e2dc-c4f9-3a97-f32fe53adfaa,0", g, &n) && n == 0 && !std::strcmp (g, "74CB5D8F-E2DC-C4F9-3A97-F32FE53ADFAA"), "expect-gpt lower case");
  expect (parseExpectGpt ("74CB5D8F-E2DC-C4F9-3A97-F32FE53ADFAA,128", g, &n) && n == 128, "expect-gpt 128");
  const char *bad[] = { "74CB5D8F-E2DC-C4F9-3A97-F32FE53ADFAA,3junk", "74CB5D8F-E2DC-C4F9-3A97-F32FE53ADFAA,4294967299",
    "74CB5D8F-E2DC-C4F9-3A97-F32FE53ADFAA,129", "74CB5D8F-E2DC-C4F9-3A97-F32FE53ADFAA,", "74CB5D8F-E2DC-C4F9-3A97-F32FE53ADFAA",
    "74CB5D8F-E2DC-C4F9-3A97-F32FE53ADFA,16", "74CB5D8F-E2DC-C4F9-3A97-F32FE53ADFAAA,16", "74CB5D8FXE2DC-C4F9-3A97-F32FE53ADFAA,16",
    "74CB5D8G-E2DC-C4F9-3A97-F32FE53ADFAA,16", "74CB5D8F-E2DC-C4F9-3A97-F32FE53ADFAA,-1", "74CB5D8F-E2DC-C4F9-3A97-F32FE53ADFAA, 16",
    "74CB5D8F-E2DC-C4F9-3A97-F32FE53ADFAA,0016", "", "," };
  for (const char *b : bad) expect (!parseExpectGpt (b, g, &n), "expect-gpt refused", unsigned (std::strlen (b)));
}

#if Y700_UFS_DATA_WRITES
// W1: the store's write window (docs/w1-ufs-data.md 1.3). The oracle below is written independently of windowAdmits: 64-bit sums cannot wrap
// for a 32-bit LBA and a 16-bit block count.
static bool winAllowed (const Cmd &c, const DataWindow *w) { return gateCommand (c.utrd, c.ucd, kUcdPhys, c.prdt, c.bytes, c.entries, kDataPhys, nullptr, w) == nullptr; }
static Cmd writeCmd (uint32_t lba, uint32_t blocks, uint8_t byte1 = 0, uint32_t bytes = ~0U)
{
  const uint8_t cdb[10] = {0x2a, byte1, uint8_t (lba >> 24), uint8_t (lba >> 16), uint8_t (lba >> 8), uint8_t (lba), 0, uint8_t (blocks >> 8), uint8_t (blocks), 0};
  return make (1, 1, 0x20, 0, cdb, 10, bytes == ~0U ? blocks * 4096 : bytes);
}
static void writeWindow ()
{
  DataWindow none = {}, w = {};
  expect (!windowSeal (w, false, kDataFirst, kStoreWindowBlocks), "seal before the partition check");
  expect (!windowSeal (w, true, kDataFirst + 1, kStoreWindowBlocks), "seal at another start");
  expect (!windowSeal (w, true, kRootFirst, kStoreWindowBlocks), "seal in macos_root");
  for (uint64_t b : {uint64_t (0), uint64_t (1), uint64_t (255), uint64_t (257), kStoreWindowBlocks - 1, kStoreWindowBlocks + 1, kDataLast - kDataFirst + 1, ~uint64_t (0)})
    expect (!windowSeal (w, true, kDataFirst, b), "seal of another size", unsigned (b));
  expect (!w.sealed, "nothing sealed by refused seals");
  expect (windowSeal (w, true, kDataFirst, kStoreWindowBlocks) && w.first == 22751232 && w.last == 29042880, "the store window");
  DataWindow again = w; expect (!windowSeal (again, true, kDataFirst, kStoreWindowBlocks), "a second seal");
  expect (!windowSeal (again, true, kDataFirst, kWtestBlocks), "a second seal, smaller");
  DataWindow closed = {}; windowClose (closed); expect (!windowSeal (closed, true, kDataFirst, kStoreWindowBlocks), "seal after close");
  DataWindow t1 = {}; expect (windowSeal (t1, true, kDataFirst, kWtestBlocks) && t1.last == 22751487, "the T1 window");

  // The real shapes.
  expect (winAllowed (writeCmd (22751232, 1), &w), "WRITE(10) header block");
  expect (winAllowed (writeCmd (22751232, 32, 0x08), &w), "WRITE(10) FUA 32 blocks");
  expect (winAllowed (writeCmd (29042880, 1), &w), "WRITE(10) the window's last block");
  expect (!winAllowed (writeCmd (22751232, 1), nullptr), "WRITE(10) with no window");
  expect (!winAllowed (writeCmd (22751232, 1), &none), "WRITE(10) with an unsealed window");
  // Boundaries: window, partition, backup GPT, wrap.
  const uint64_t lbas[] = {0, 1, 2, kRootFirst, kRootLast, kDataFirst - 32, kDataFirst - 1, kDataFirst, kDataFirst + 1, kDataFirst + 192, kDataFirst + 193,
    29042880 - 32, 29042880 - 31, 29042880 - 1, 29042880, 29042881, 29042881 + 31, kDataFirst + 255, kDataFirst + 256, kDataLast - 31, kDataLast, kDataLast + 1,
    kGptBackupEntries, kGptBackupHeader, 0x7fffffffULL, 0xffffffe0ULL, 0xfffffffeULL, 0xffffffffULL};
  const uint32_t counts[] = {0, 1, 2, 31, 32, 33, 64, 255, 256, 0x8000, 0xffff};
  for (const DataWindow *win : {(const DataWindow *) &w, (const DataWindow *) &t1})
    for (uint64_t lba : lbas)
      for (uint32_t n : counts) {
        if (uint64_t (n) * 4096 > 0xffffffffULL) continue;
        const bool oracle = n >= 1 && n <= 32 && lba >= win->first && lba + n - 1 <= win->last && lba + n - 1 <= kDataLast;
        expect (winAllowed (writeCmd (uint32_t (lba), n), win) == oracle, "WRITE(10) range", unsigned (lba), n, unsigned (win->last - win->first));
      }
  // Byte 1: only 00 and 08; group and control; bytes past the CDB; length mismatch.
  for (unsigned v = 0; v < 256; ++v) expect (winAllowed (writeCmd (22751300, 4, uint8_t (v)), &w) == (v == 0 || v == 8), "WRITE(10) byte 1", v);
  for (unsigned at : {6U, 9U, 10U, 11U, 15U}) { Cmd c = writeCmd (22751300, 4); c.ucd[16 + at] = 1; expect (!winAllowed (c, &w), "WRITE(10) other CDB byte", at); }
  expect (!winAllowed (writeCmd (22751300, 4, 0, 8192), &w), "WRITE(10) data shorter than the blocks");
  expect (!winAllowed (writeCmd (22751300, 2, 0, 16384), &w), "WRITE(10) data longer than the blocks");
  { Cmd c = writeCmd (22751300, 4); put32be (c.ucd + 12, 8192); expect (!winAllowed (c, &w), "WRITE(10) UPIU transfer length differs"); }
  // Flags and direction.
  for (unsigned f = 0; f < 256; ++f) { Cmd c = writeCmd (22751300, 1); c.ucd[1] = uint8_t (f); expect (winAllowed (c, &w) == (f == 0x20), "WRITE(10) flags", f); }
  for (unsigned d = 0; d < 4; ++d) { Cmd c = writeCmd (22751300, 1); put32le (c.utrd, 0x10000000U | (d << 25)); expect (winAllowed (c, &w) == (d == 1), "WRITE(10) direction", d); }
  for (unsigned lun = 0; lun < 256; ++lun) { Cmd c = writeCmd (22751300, 1); c.ucd[2] = uint8_t (lun); expect (winAllowed (c, &w) == (lun == 0), "WRITE(10) LUN", lun); }
  { const uint8_t r10[10] = {0x28, 0, 0x01, 0x5b, 0x2a, 0x00, 0, 0, 1, 0}; expect (!winAllowed (make (1, 1, 0x20, 0, r10, 10, 4096), &w), "READ(10) as a write");
    expect (!winAllowed (make (1, 1, 0x00, 0, r10, 10, 4096), &w), "direction 1 without W"); }
  // Every opcode as a write with an open window: only WRITE(10).
  for (unsigned op = 0; op < 256; ++op) {
    uint8_t cdb[16] = {uint8_t (op), 0, 0x01, 0x5b, 0x2a, 0x00, 0, 0, 1, 0};
    expect (winAllowed (make (1, 1, 0x20, 0, cdb, 16, 4096), &w) == (op == 0x2a), "opcode as a write", op);
    expect (!winAllowed (make (1, 0, 0x00, 0, cdb, 16, 0), &w) || op == 0x00 || op == 0x35, "opcode without data", op);
  }
  // Frozen: header and bitmap blocks (window blocks 0..192) only.
  DataWindow fz = w; windowFreeze (fz);
  expect (winAllowed (writeCmd (22751232, 32), &fz) && winAllowed (writeCmd (22751232 + 161, 32), &fz) && winAllowed (writeCmd (22751232 + 192, 1), &fz), "frozen: header/bitmap");
  expect (!winAllowed (writeCmd (22751232 + 193, 1), &fz) && !winAllowed (writeCmd (22751232 + 162, 32), &fz) && !winAllowed (writeCmd (29042880, 1), &fz), "frozen: page area refused");
  DataWindow cl = w; windowClose (cl);
  expect (!winAllowed (writeCmd (22751232, 1), &cl), "closed: write refused");
  // SYNCHRONIZE CACHE(10): 35 and zeros, LUN 0, no data, an open window (frozen allowed).
  const uint8_t sc[10] = {0x35};
  expect (winAllowed (make (1, 0, 0, 0, sc, 10, 0), &w) && winAllowed (make (1, 0, 0, 0, sc, 10, 0), &fz), "SYNCHRONIZE CACHE(10)");
  expect (!winAllowed (make (1, 0, 0, 0, sc, 10, 0), &cl) && !winAllowed (make (1, 0, 0, 0, sc, 10, 0), &none) && !winAllowed (make (1, 0, 0, 0, sc, 10, 0), nullptr), "SYNCHRONIZE CACHE without an open window");
  for (unsigned at = 1; at < 16; ++at)
    for (unsigned v : {1U, 2U, 0x80U, 0xffU}) { uint8_t c16[16] = {0x35}; c16[at] = uint8_t (v); expect (!winAllowed (make (1, 0, 0, 0, c16, 16, 0), &w), "SYNCHRONIZE CACHE byte", at, v); }
  for (unsigned lun = 1; lun < 256; ++lun) expect (!winAllowed (make (1, 0, 0, uint8_t (lun), sc, 10, 0), &w), "SYNCHRONIZE CACHE LUN", lun);
  expect (!winAllowed (make (1, 2, 0x40, 0, sc, 10, 4096), &w) && !winAllowed (make (1, 1, 0x20, 0, sc, 10, 4096), &w), "SYNCHRONIZE CACHE with data");
  expect (!winAllowed (make (1, 0, 0x20, 0, sc, 10, 0), &w), "SYNCHRONIZE CACHE with W");
  for (unsigned f = 1; f < 256; ++f) expect (!winAllowed (make (1, 0, uint8_t (f), 0, sc, 10, 0), &w), "SYNCHRONIZE CACHE flags", f);
  // The fixed partition bounds are a second defence: a (never sealable) window reaching past macos_data still admits nothing past it.
  DataWindow wide = {kDataFirst, kGptBackupHeader, true, false, false};
  expect (winAllowed (writeCmd (uint32_t (kDataLast), 1), &wide), "wide window: macos_data's last block");
  for (uint64_t lba : {uint64_t (kDataLast + 1), kGptBackupEntries, kGptBackupHeader}) expect (!winAllowed (writeCmd (uint32_t (lba), 1), &wide), "wide window: past macos_data", unsigned (lba));
  expect (!winAllowed (writeCmd (uint32_t (kDataLast - 3), 8), &wide), "wide window: a run crossing macos_data's end");
  DataWindow low = {kRootFirst, kDataFirst + 10, true, false, false};
  expect (!winAllowed (writeCmd (uint32_t (kDataFirst - 1), 1), &low) && !winAllowed (writeCmd (uint32_t (kRootFirst), 1), &low), "low window: before macos_data");
  // The descriptor binding, for writes.
  { Cmd c = writeCmd (22751300, 2); put32le (c.prdt, uint32_t (kDataPhys + 4096)); expect (!winAllowed (c, &w), "WRITE(10) PRDT names another buffer"); }
  { Cmd c = writeCmd (22751300, 2); put32le (c.prdt + 12, 4095); expect (!winAllowed (c, &w), "WRITE(10) PRDT shorter"); }
  { Cmd c = writeCmd (22751300, 2); put32le (c.utrd + 16, uint32_t (kUcdPhys + 0x1000)); expect (!winAllowed (c, &w), "WRITE(10) another command descriptor"); }
  { Cmd c = writeCmd (22751300, 2); put32le (c.utrd + 28, 2 | ((1024 >> 2) << 16)); expect (!winAllowed (c, &w), "WRITE(10) two PRDT entries"); }
  { Cmd c = writeCmd (22751300, 2); put32le (c.utrd, 0x10000000U | (1U << 25) | (1U << 23)); expect (!winAllowed (c, &w), "WRITE(10) crypto bit"); }
  { Cmd c = writeCmd (22751300, 2); c.ucd[8] = 1; expect (!winAllowed (c, &w), "WRITE(10) extra header segment"); }
  // Still refused with an open window: the other medium commands.
  for (uint8_t op : {0x8a, 0xaa, 0x0a, 0x2e, 0x41, 0x93, 0x42, 0x91, 0x04, 0x3b, 0xb5, 0x55, 0x15, 0x48})
    for (unsigned d : {0U, 1U, 2U}) { uint8_t cdb[16] = {op, 0, 0x01, 0x5b, 0x2a, 0x00, 0, 0, 1, 0}; const uint8_t fl = d == 1 ? 0x20 : d == 2 ? 0x40 : 0;
      expect (!winAllowed (make (1, d, fl, 0, cdb, 16, d ? 4096 : 0), &w), "other medium command with an open window", op, d); }
}
#endif

int main ()
{
  driverCommands (); everyOpcode (); everyType (); registers (); binding (); wake (); expectGpt ();
#if Y700_UFS_DATA_WRITES
  writeWindow ();
  std::printf ("(write build: Y700_UFS_DATA_WRITES=1)\n");
#endif
  std::printf ("%s gate_test: %d checks passed, %d failed\n", failures ? "FAIL" : "ok  ", passed, failures);
  return failures ? 1 : 0;
}
