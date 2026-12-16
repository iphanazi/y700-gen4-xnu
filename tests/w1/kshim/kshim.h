// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task W1): the kernel interfaces drivers/Y700Ufs/Y700UfsStore.cpp uses, faked for the host test tests/w1/store_host_test.cpp: locks,
// memory, the log, boot arguments, time, threads, thread calls, and just enough of IOService/IOBlockStorageDevice/OSSymbol. Not a kernel.
#pragma once
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <unistd.h>

typedef int IOReturn;
typedef int32_t SInt32;
typedef int kern_return_t;
typedef int wait_result_t;
constexpr IOReturn kIOReturnSuccess = 0, kIOReturnError = 0x2bc, kIOReturnNoMemory = 0x2bd, kIOReturnBadArgument = 0x2c2, kIOReturnNotFound = 0x2f0,
                   kIOReturnUnsupported = 0x2c7, kIOReturnNotReady = 0x2d8, kIOReturnIOError = 0x2ca, kIOReturnNotWritable = 0x2e2, kIOReturnTimeout = 0x2d6;
constexpr kern_return_t KERN_SUCCESS = 0;
constexpr uint64_t NSEC_PER_SEC = 1000000000ULL;
constexpr uint32_t kMillisecondScale = 1000000, kMicrosecondScale = 1000;

struct IOLock { std::mutex m; };
inline IOLock *IOLockAlloc () { return new IOLock; }
inline void IOLockLock (IOLock *l) { l->m.lock (); }
inline void IOLockUnlock (IOLock *l) { l->m.unlock (); }
inline void *IOMallocData (size_t n) { return std::malloc (n); }
inline void IOFreeData (void *p, size_t) { std::free (p); }
inline void bzero (void *p, size_t n) { std::memset (p, 0, n); }
extern std::string gShimLog;
extern std::mutex gShimLogLock;
inline void IOLog (const char *f, ...)
{
  char b[1024]; va_list ap; va_start (ap, f); vsnprintf (b, sizeof b, f, ap); va_end (ap);
  std::lock_guard<std::mutex> g (gShimLogLock); gShimLog += b; if (getenv ("SHIM_LOG")) fputs (b, stdout);
}
[[noreturn]] inline void panic (const char *f, ...)
{
  char b[512]; va_list ap; va_start (ap, f); vsnprintf (b, sizeof b, f, ap); va_end (ap);
  printf ("PANIC %s\n", b); fflush (stdout); _exit (3);
}
inline bool OSCompareAndSwap (SInt32 o, SInt32 n, volatile SInt32 *p) { return __atomic_compare_exchange_n (p, &o, n, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); }

extern std::map<std::string, std::string> gShimArgs;
inline bool PE_parse_boot_arg_str (const char *name, char *out, int size)
{
  auto it = gShimArgs.find (name); if (it == gShimArgs.end ()) return false;
  snprintf (out, size_t (size), "%s", it->second.c_str ()); return true;
}
inline bool PE_parse_boot_argn (const char *name, void *out, int size)
{
  auto it = gShimArgs.find (name); if (it == gShimArgs.end ()) return false;
  const unsigned long long v = strtoull (it->second.empty () ? "1" : it->second.c_str (), nullptr, 0);
  if (size == 8) { uint64_t x = v; memcpy (out, &x, 8); } else { uint32_t x = uint32_t (v); memcpy (out, &x, 4); }
  return true;
}

inline uint64_t mach_absolute_time () { return uint64_t (std::chrono::duration_cast<std::chrono::nanoseconds> (std::chrono::steady_clock::now ().time_since_epoch ()).count ()); }
inline void clock_interval_to_deadline (uint32_t n, uint32_t scale, uint64_t *d) { *d = mach_absolute_time () + uint64_t (n) * scale; }
inline void nanoseconds_to_absolutetime (uint64_t ns, uint64_t *a) { *a = ns; }
inline void IOSleep (unsigned ms) { std::this_thread::sleep_for (std::chrono::milliseconds (ms)); }

typedef void *thread_t;
typedef void *thread_call_param_t;
typedef void (*thread_call_func_t) (thread_call_param_t, thread_call_param_t);
struct ShimCall { thread_call_func_t f; uint64_t at; bool armed; };
typedef ShimCall *thread_call_t;
extern ShimCall *gShimLastCall;
inline thread_call_t thread_call_allocate (thread_call_func_t f, thread_call_param_t) { gShimLastCall = new ShimCall { f, 0, false }; return gShimLastCall; }
inline bool thread_call_enter_delayed (thread_call_t c, uint64_t at) { c->at = at; c->armed = true; return false; }
inline kern_return_t kernel_thread_start (void (*f) (void *, wait_result_t), void *arg, thread_t *t)
{
  std::thread ([f, arg] { f (arg, 0); }).detach (); *t = nullptr; return KERN_SUCCESS;
}
inline void thread_deallocate (thread_t) {}
inline thread_t current_thread () { return nullptr; }
inline void thread_terminate (thread_t) {}

struct OSSymbol { std::string s; bool isEqualTo (const char *t) const { return s == t; } };
struct OSDictionary { std::string name; void release () { delete this; } };
// PEHaltRestart's types (IOKit/IOPlatformExpert.h, in its order)
enum { kPEHaltCPU, kPERestartCPU, kPEHangCPU, kPEUPSDelayHaltCPU, kPEPanicRestartCPU, kPEPanicSync, kPEPagingOff, kPEPanicBegin, kPEPanicEnd, kPEPanicRestartCPUNoCallouts };
class IOService;
extern std::vector<IOService *> gShimRegistered;            // registerService's services, in order (W3: the halt/restart action is found here)
class IOService {
public:
  std::map<std::string, unsigned long long> props; IOService *provider = nullptr;
  bool setProperty (const char *k, unsigned long long v, unsigned) { props[k] = v; return true; }
  bool attach (IOService *p) { provider = p; return p != nullptr; }
  void registerService (unsigned = 0) { gShimRegistered.push_back (this); }
  virtual ~IOService () {}
  virtual bool init () { return true; }
  void release () {}
  virtual IOReturn callPlatformFunction (const OSSymbol *, bool, void *, void *, void *, void *) { return kIOReturnUnsupported; }
  static OSDictionary *serviceMatching (const char *n) { return new OSDictionary { n }; }
  static IOService *copyMatchingService (OSDictionary *);
  static void publishResource (const char *, IOService *);
  static IOService *getResourceService ();
  void *getProperty (const char *);
};
class IOBlockStorageDevice : public IOService {
public:
  virtual IOReturn doSynchronize (uint64_t, uint64_t, uint32_t) { return kIOReturnSuccess; }
};
extern std::map<std::string, IOService *> gShimResources, gShimServices;
inline IOService *IOService::copyMatchingService (OSDictionary *d) { auto it = gShimServices.find (d->name); return it == gShimServices.end () ? nullptr : it->second; }
inline void IOService::publishResource (const char *n, IOService *s) { gShimResources[n] = s; }
inline IOService *IOService::getResourceService () { static IOService r; return &r; }
inline void *IOService::getProperty (const char *n) { return gShimResources.count (n) ? this : nullptr; }
#define OSDynamicCast(T, x) dynamic_cast<T *> (x)
#define OSDeclareDefaultStructors(C)
#define OSDefineMetaClassAndStructors(C, B)
#define OSTypeAlloc(C) (new C)

// W3: the VFS calls of the quiesce's file-system sync (Y700UfsStore.cpp fsSync). The test sets the mounts and sees every call in gShimVfsCalls.
#ifndef F_FULLFSYNC
#define F_FULLFSYNC 51
#endif
constexpr int MNT_WAIT = 1, VFS_RETURNED = 0;
struct vfsstatfs { char f_fstypename[16]; char f_mntonname[1024]; };
struct ShimMount { vfsstatfs st; bool ro; };
typedef ShimMount *mount_t;
struct ShimVnode { std::string path; };
typedef ShimVnode *vnode_t;
typedef void *vfs_context_t;
extern std::vector<ShimMount> gShimMounts;
extern std::vector<std::string> gShimVfsCalls;              // "lookup PATH", "fsync PATH", "fullfsync PATH", "put PATH", in order
extern std::mutex gShimVfsLock;
extern std::function<int (const std::string &)> gShimFsyncHook;   // the fsync's result (and its time); unset: 0 at once
inline void shimVfs (const std::string &c) { std::lock_guard<std::mutex> g (gShimVfsLock); gShimVfsCalls.push_back (c); }
inline int vfs_iterate (int, int (*f) (mount_t, void *), void *a) { for (auto &m : gShimMounts) f (&m, a); return 0; }
inline vfsstatfs *vfs_statfs (mount_t m) { return &m->st; }
inline int vfs_isrdonly (mount_t m) { return m->ro; }
inline vfs_context_t vfs_context_current () { return nullptr; }
inline int vnode_lookup (const char *p, int, vnode_t *vp, vfs_context_t) { shimVfs (std::string ("lookup ") + p); *vp = new ShimVnode { p }; return 0; }
inline int VNOP_FSYNC (vnode_t v, int w, vfs_context_t) { shimVfs ("fsync " + v->path + (w == MNT_WAIT ? " wait" : "")); return gShimFsyncHook ? gShimFsyncHook (v->path) : 0; }
inline int VNOP_IOCTL (vnode_t v, unsigned long c, void *, int, vfs_context_t) { shimVfs ((c == F_FULLFSYNC ? "fullfsync " : "ioctl ") + v->path); return 0; }
inline int vnode_put (vnode_t v) { shimVfs ("put " + v->path); delete v; return 0; }

// W3: the priority power messages (IOKit/IOMessage.h, pwr_mgt/RootDomain.h registerPrioritySleepWakeInterest) and the clock conversion
typedef uint32_t UInt32;
typedef size_t vm_size_t;
struct IONotifier { void *target; };
constexpr UInt32 kIOMessageSystemWillPowerOff = 0xe0000250, kIOMessageSystemWillRestart = 0xe0000310;
typedef IOReturn (*IOServiceInterestHandler) (void *, void *, UInt32, IOService *, void *, vm_size_t);
extern IOServiceInterestHandler gShimPriorityHandler; extern void *gShimPriorityTarget;
inline IONotifier *registerPrioritySleepWakeInterest (IOServiceInterestHandler h, void *self, void *) { gShimPriorityHandler = h; gShimPriorityTarget = self; return new IONotifier { self }; }
inline void absolutetime_to_nanoseconds (uint64_t a, uint64_t *ns) { *ns = a; }
