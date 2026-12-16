// SPDX-License-Identifier: BSD-2-Clause-Patent
// Task WF host test (tests/wifi_fw_host.cpp): the few IOKit/libkern pieces drivers/Y700Wifi/Y700WifiFirmware.cpp uses, as plain C++.
#pragma once
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>
typedef int IOReturn;
enum : int { kIOReturnSuccess = 0, kIOReturnNoMemory = 0x2bd, kIOReturnNoResources = 0x2be, kIOReturnBadArgument = 0x2c2,
             kIOReturnExclusiveAccess = 0x2c5, kIOReturnUnsupported = 0x2c7, kIOReturnNotReady = 0x2d8, kIOReturnBadMedia = 0x2ec };
extern int gStubLive;   // OSObjects alive
struct OSObject {
  int refs = 1;
  OSObject() { ++gStubLive; }
  virtual ~OSObject() { --gStubLive; }
  void retain() { ++refs; }
  void release() { if (--refs == 0) delete this; }
  virtual bool isEqualTo(const OSObject *o) const { return o == this; }
};
struct OSData : OSObject {
  std::vector<uint8_t> b;
  static OSData *withCapacity(uint32_t n) { auto *d = new OSData; d->b.reserve(n); return d; }
  static OSData *withBytes(const void *p, uint32_t n) { auto *d = new OSData; d->b.assign((const uint8_t *)p, (const uint8_t *)p + n); return d; }
  static OSData *withBytesNoCopy(void *p, uint32_t n) { return withBytes(p, n); }
  bool appendBytes(const OSData *o) { b.insert(b.end(), o->b.begin(), o->b.end()); return true; }
  uint32_t getLength() const { return uint32_t(b.size()); }
  const void *getBytesNoCopy() const { return b.data(); }
  bool isEqualTo(const OSObject *o) const override { auto *d = dynamic_cast<const OSData *>(o); return d && d->b == b; }
};
struct OSDictionary : OSObject {
  std::map<std::string, OSObject *> m;
  ~OSDictionary() override { for (auto &kv : m) kv.second->release(); }
  static OSDictionary *withCapacity(unsigned) { return new OSDictionary; }
  static OSDictionary *withDictionary(const OSDictionary *o) { auto *d = new OSDictionary; for (auto &kv : o->m) { kv.second->retain(); d->m[kv.first] = kv.second; } return d; }
  bool setObject(const char *k, OSObject *v) { v->retain(); auto it = m.find(k); if (it != m.end()) it->second->release(); m[k] = v; return true; }
  OSObject *getObject(const char *k) const { auto it = m.find(k); return it == m.end() ? nullptr : it->second; }
  unsigned getCount() const { return unsigned(m.size()); }
};
#define OSDynamicCast(T, x) dynamic_cast<T *>(static_cast<OSObject *>(x))
struct IOService {
  std::map<std::string, OSObject *> props;
  OSObject *getProperty(const char *k) { auto it = props.find(k); return it == props.end() ? nullptr : it->second; }
  static IOService *getResourceService();
};
inline void IOLog(const char *f, ...) { va_list a; va_start(a, f); if (getenv("WIFI_FW_VERBOSE")) vprintf(f, a); va_end(a); }
inline void IODelay(unsigned) {}
