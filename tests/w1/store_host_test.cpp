// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task W1, docs/w1-ufs-data.md 5.1): drivers/Y700Ufs/Y700UfsStore.cpp itself, compiled for the build machine against tests/w1/kshim (faked
// kernel interfaces) and reference A's PersistOverlay.h, driven over an in-memory LUN 0 with the tablet's GPT. Every scenario runs in its own
// process (the provider's state is once per boot). The fake transport checks every command with y700storeGateAsUfs (the gate itself; a refusal
// panics and fails the scenario), records it, and asserts that no command is sent while the window is closed and none outside the window.
// tests/w1/store-host.sh builds it twice: the write build (all scenarios) and the read-only build (the "ro" scenarios).
#include "../../drivers/Y700Ufs/Y700UfsStore.cpp"
#include <sys/wait.h>
#include <unistd.h>
#include <vector>
#include <set>

std::string gShimLog; std::mutex gShimLogLock; std::map<std::string, std::string> gShimArgs; ShimCall *gShimLastCall;
std::map<std::string, IOService *> gShimResources, gShimServices; std::vector<IOService *> gShimRegistered; IOService gShimProvider;
std::vector<ShimMount> gShimMounts; std::vector<std::string> gShimVfsCalls; std::mutex gShimVfsLock; std::function<int (const std::string &)> gShimFsyncHook;
IOServiceInterestHandler gShimPriorityHandler; void *gShimPriorityTarget;
extern "C" {
unsigned y700_store_mode (void); int y700_store_ready (void); int y700_store_open (uint64_t, uint64_t *, const char **);
int y700_store_read (uint64_t, uint32_t, void *); int y700_store_write (uint64_t, uint32_t, const void *);
int y700_store_write_cached (uint64_t, uint32_t, const void *); int y700_store_sync (void);
}

namespace t {
constexpr uint32_t B = 4096;
std::map<uint64_t, std::vector<uint8_t>> disk;           // the medium (absent: zeros)
std::mutex diskLock;
struct Cmd { char op; uint64_t lba; uint32_t n; bool fua; };
std::vector<Cmd> cmds;
long failWriteAt = -1, failSyncAt = -1, writes = 0, syncs = 0, hangSyncMs = 0;
std::function<void (uint64_t, uint32_t, uint8_t *)> readHook;
int failures = 0;
#define CHECK(c) do { if (!(c)) { printf ("  FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++t::failures; } } while (0)

void put (uint64_t lba, const uint8_t *p) { std::lock_guard<std::mutex> g (diskLock); disk[lba].assign (p, p + B); }
void get (uint64_t lba, uint8_t *p) { std::lock_guard<std::mutex> g (diskLock); auto it = disk.find (lba); if (it == disk.end ()) memset (p, 0, B); else memcpy (p, it->second.data (), B); }
void cdb10 (uint8_t *c, uint8_t op, uint8_t b1, uint64_t lba, uint32_t n) { memset (c, 0, 10); c[0] = op; c[1] = b1; c[2] = uint8_t (lba >> 24); c[3] = uint8_t (lba >> 16); c[4] = uint8_t (lba >> 8); c[5] = uint8_t (lba); c[7] = uint8_t (n >> 8); c[8] = uint8_t (n); }
IOReturn tread (void *, uint64_t lba, uint32_t n, void *dst)
{
  for (uint32_t done = 0; done < n; done += 32) {
    const uint32_t k = n - done < 32 ? n - done : 32; uint8_t c[10]; cdb10 (c, 0x28, 0, lba + done, k);
    y700storeGateAsUfs (2, 0x40, c, 10, k * B);
  }
  for (uint32_t i = 0; i < n; ++i) { get (lba + i, static_cast<uint8_t *> (dst) + uint64_t (i) * B); if (readHook) readHook (lba + i, 1, static_cast<uint8_t *> (dst) + uint64_t (i) * B); }
  cmds.push_back ({ 'r', lba, n, false });
  return kIOReturnSuccess;
}
IOReturn twrite (void *, uint64_t lba, uint32_t n, const void *src, bool fua)
{
  uint8_t c[10]; cdb10 (c, 0x2a, fua ? 8 : 0, lba, n);
  y700storeGateAsUfs (1, 0x20, c, 10, n * B);              // the gate, with the provider's window (panics on a refusal)
  const DataWindow *w = y700storeWindow ();
  if (w->closed || !w->sealed) { printf ("  FAIL a write sent with the window closed or unsealed (lba %llu)\n", (unsigned long long) lba); ++failures; }
  if (lba < w->first || lba + n - 1 > w->last) { printf ("  FAIL a write outside the window (lba %llu)\n", (unsigned long long) lba); ++failures; }
  cmds.push_back ({ 'w', lba, n, fua });
  if (writes++ == failWriteAt) return kIOReturnIOError;
  for (uint32_t i = 0; i < n; ++i) put (lba + i, static_cast<const uint8_t *> (src) + uint64_t (i) * B);
  return kIOReturnSuccess;
}
IOReturn tsync (void *)
{
  const uint8_t c[10] = { 0x35 }; y700storeGateAsUfs (0, 0, c, 10, 0);
  const DataWindow *w = y700storeWindow ();
  if (w->closed) { printf ("  FAIL a sync sent with the window closed\n"); ++failures; }
  cmds.push_back ({ 's', 0, 0, false });
  if (hangSyncMs) IOSleep (unsigned (hangSyncMs));            // W3: a UFS that does not answer (the lock stays held meanwhile)
  return syncs++ == failSyncAt ? kIOReturnIOError : kIOReturnSuccess;
}

// The tablet's GPT (as tests/gpt_test.cpp builds it) on the fake disk.
void gpt ()
{
  static const struct { const char *name, *type; uint64_t f, l, a; } T[18] = {
    {"proinfo","1DFD76D9-7E4F-434B-9DC6-28F9C983CD91",6,773,0},{"lenovolock","CBFB84FE-2179-43E2-BCAF-49C5CD50F79B",774,901,0},
    {"lenovocust","AF02CEE5-F4E0-48EA-8009-0147B8979F92",902,77701,0},{"lenovoraw","5594C694-C871-4B5F-90B1-690A6F68E0F7",77702,81797,0},
    {"ssd","2C86E742-745E-4FDD-BFD8-B6A7AC638772",81798,81799,0},{"persist","6C95E238-E343-4BA8-B489-8681ED22AD0B",81800,89991,0},
    {"misc","82ACC91F-357C-4A68-9C8F-689E1B1A23A1",89992,90247,0},{"keystore","DE7D4029-0F5B-41C8-AE7E-F6C023A02B33",90248,90375,0},
    {"frp","91B72D4D-71E0-4CBF-9B8E-236381CFF17A",90376,90503,0},{"super","89A12DE1-5E41-4CB3-8B4C-B1441EB5DA38",90504,5857671,0},
    {"vbmeta_system_a","1344859D-3A6A-4C14-A316-9E696B3A5400",5857672,5857687,0x1004000000000000ULL},
    {"vbmeta_system_b","FE3AB853-5B66-4D4A-BF85-8D90AF1C2C4A",5857688,5857703,0x1000000000000000ULL},
    {"metadata","988A98C9-2910-4123-AAEC-1CF6B1BC28F9",5857704,5874087,0},{"rawdump","66C9B323-F7FC-48B6-BF96-6F32E335A428",5874088,5939623,0},
    {"pstoredump","71D24153-E4E2-4275-815C-08E10959803B",5939624,5972391,0},{"userdata","1B81E7E6-F50D-419B-A739-2AEEF8DA3335",5972392,10166695,0},
    {"macos_root",kApfsType,kRootFirst,kRootLast,0},{"macos_data",kApfsType,kDataFirst,kDataLast,0}};
  std::vector<uint8_t> e (B, 0), h (B, 0), bh (B, 0);
  for (unsigned i = 0; i < 18; ++i) {
    uint8_t *x = e.data () + i * 128; guidBytes (T[i].type, x);
    if (i == kRootIndex) guidBytes (kRootGuid, x + 16); else if (i == kDataIndex) guidBytes (kDataGuid, x + 16); else for (unsigned k = 0; k < 16; ++k) x[16 + k] = uint8_t (0x40 + i + k);
    persist::put64 (x + 32, T[i].f); persist::put64 (x + 40, T[i].l); persist::put64 (x + 48, T[i].a);
    for (unsigned k = 0; T[i].name[k]; ++k) x[56 + 2 * k] = uint8_t (T[i].name[k]);
  }
  auto hdr = [&](std::vector<uint8_t> &v, uint64_t my, uint64_t other, uint64_t ent) {
    memcpy (v.data (), "EFI PART", 8); persist::put32 (&v[8], 0x00010000); persist::put32 (&v[12], 92); persist::put64 (&v[24], my); persist::put64 (&v[32], other);
    persist::put64 (&v[40], kGptUsableFirst); persist::put64 (&v[48], kGptUsableLast); guidBytes (kDiskGuid, &v[56]); persist::put64 (&v[72], ent);
    persist::put32 (&v[80], 32); persist::put32 (&v[84], 128); persist::put32 (&v[88], placeCrc32 (e.data (), B)); persist::put32 (&v[16], placeCrc32 (v.data (), 92, true));
  };
  hdr (h, 1, kGptBackupHeader, 2); hdr (bh, kGptBackupHeader, 1, kGptBackupEntries);
  put (1, h.data ()); put (2, e.data ()); put (kGptBackupEntries, e.data ()); put (kGptBackupHeader, bh.data ());
}
void args (std::initializer_list<std::pair<const char *, const char *>> a)
{
  gShimArgs = { {"y700-ufs-data", "0DAA0B20-CF3C-4661-B2D8-AD6C53337EC8,22751232,123871226"}, {"data-store-lba", "22751232"}, {"piano-reset-after", "420"} };
  for (auto &p : a) { if (p.second) gShimArgs[p.first] = p.second; else gShimArgs.erase (p.first); }
}
IOLock *lock;
void attach (bool publish = true, IOService *provider = &gShimProvider)
{
  gpt ();
  lock = IOLockAlloc ();
  y700storePublishTable (provider);                         // as Y700Ufs::start does first
#if Y700_UFS_DATA_WRITES
  y700storeAttach ({ "fake LUN0", lock, kLun0LastLba, nullptr, tread, twrite, tsync });
#else
  y700storeAttach ({ "fake LUN0", lock, kLun0LastLba, nullptr, tread });
#endif
  if (publish) y700storePublished ();
}
const char *why;
bool open () { uint64_t first = 0; return y700_store_open (kStoreWindowBlocks, &first, &why) == 1 && first == kDataFirst; }
size_t writesSince (size_t from) { size_t n = 0; for (size_t i = from; i < cmds.size (); ++i) n += cmds[i].op == 'w'; return n; }
std::vector<uint8_t> blk (uint8_t v = 0) { return std::vector<uint8_t> (B, v); }
std::vector<uint8_t> header (uint64_t gen = 1, uint32_t flags = 0, uint64_t bound = 0)
{
  std::vector<uint8_t> b (B); uint8_t seed[32]; for (int i = 0; i < 32; ++i) seed[i] = uint8_t (i * 7);
  persist::encodeHeader (b.data (), kStorePages, seed, gen, flags, 0, bound); return b;
}
// NativeRamBlock's Fresh set-up through the store interface (PersistOverlay.h:247-255): zero bitmap blocks (FUA), a flush, the header, a flush.
bool freshSetup ()
{
  std::vector<uint8_t> z = blk ();
  for (uint64_t b = 1; b <= kStoreBitmapBlocks; ++b) if (!y700_store_write (b, 1, z.data ())) return false;
  if (!y700_store_sync ()) return false;
  std::vector<uint8_t> h = header (1, persist::kBound, kDataFirst);
  return y700_store_write (0, 1, h.data ()) && y700_store_sync ();
}
}
using namespace t;

// ---- scenarios -------------------------------------------------------------------------------------------------------------------------------
#if Y700_UFS_DATA_WRITES
void sBlankNeedsInit () { args ({{"data-persist", "2"}}); attach (); CHECK (!open ()); CHECK (strstr (why, "y700-ufs-store-init=1")); CHECK (writesSince (0) == 0); }
void sNotReadyBeforePublish () { args ({{"data-persist", "2"}, {"y700-ufs-store-init", "1"}}); attach (false); CHECK (y700_store_ready () == 0); CHECK (!open ()); CHECK (writesSince (0) == 0); }
void sInitFresh ()
{
  args ({{"data-persist", "2"}, {"y700-ufs-store-init", "1"}}); attach (); CHECK (open ());
  CHECK (freshSetup ());
  std::vector<uint8_t> h = header (2);
  size_t at = cmds.size (); CHECK (!y700_store_write (0, 1, h.data ())); CHECK (writesSince (at) == 0);   // a second header write: refused
  CHECK (y700storeWindow ()->closed);
  std::vector<uint8_t> p = blk (0x5a); CHECK (!y700_store_write_cached (500, 1, p.data ()));              // and nothing after it
}
void sResumeRules ()
{
  args ({{"data-persist", "2"}}); std::vector<uint8_t> h = header (3, persist::kBound, kDataFirst); put (kDataFirst, h.data ());
  std::vector<uint8_t> bm = blk (); bm[0] = 0x0f; put (kDataFirst + 1, bm.data ());
  attach (); CHECK (open ());
  std::vector<uint8_t> r (B); CHECK (y700_store_read (0, 1, r.data ()) && !memcmp (r.data (), h.data (), B));        // the header as read at the open
  std::vector<uint8_t> more = bm; more[0] = 0xff; more[100] = 1; CHECK (y700_store_write (1, 1, more.data ()));      // bits only gained: fine
  std::vector<uint8_t> pages (B * 64, 0x33); CHECK (y700_store_write_cached (193, 64, pages.data ()));             // 64 pages: two commands
  CHECK (y700_store_sync ());
  size_t at = cmds.size (); std::vector<uint8_t> h2 = header (4); CHECK (!y700_store_write (0, 1, h2.data ())); CHECK (writesSince (at) == 0);
}
void sBitmapClear ()
{
  args ({{"data-persist", "2"}}); std::vector<uint8_t> h = header (); put (kDataFirst, h.data ()); std::vector<uint8_t> bm = blk (); bm[7] = 0x80; put (kDataFirst + 5, bm.data ());
  attach (); CHECK (open ());
  size_t at = cmds.size (); std::vector<uint8_t> z = blk (); CHECK (!y700_store_write (5, 1, z.data ())); CHECK (writesSince (at) == 0); CHECK (y700storeWindow ()->closed);
}
void sSecondReadDiffers ()
{
  args ({{"data-persist", "2"}}); std::vector<uint8_t> h = header (); put (kDataFirst, h.data ()); attach (); CHECK (open ());
  readHook = [](uint64_t lba, uint32_t, uint8_t *p) { if (lba == kDataFirst) memset (p, 0, B); };          // the second read: blank
  std::vector<uint8_t> r (B); CHECK (!y700_store_read (0, 1, r.data ())); CHECK (y700storeWindow ()->closed);
  std::vector<uint8_t> z = blk (); CHECK (!y700_store_write (1, 1, z.data ()));
  readHook = nullptr;
}
void sDamagedAndErase ()
{
  { std::vector<uint8_t> h = header (); h[30] ^= 1; put (kDataFirst, h.data ()); }
  args ({{"data-persist", "2"}}); attach (); CHECK (!open ()); CHECK (writesSince (0) == 0);
}
void sEraseOrder ()
{
  { std::vector<uint8_t> h = header (); h[30] ^= 1; put (kDataFirst, h.data ()); std::vector<uint8_t> bm = blk (0xff); put (kDataFirst + 9, bm.data ()); }
  args ({{"data-persist", "2"}, {"y700-ufs-store-erase", "1"}}); attach (); CHECK (open ());
  std::vector<Cmd> w; for (auto &c : cmds) if (c.op != 'r') w.push_back (c);
  CHECK (w.size () >= 3 && w[0].op == 'w' && w[0].lba == kDataFirst && w[0].n == 1 && w[0].fua && w[1].op == 's' && w[2].op == 'w' && w[2].lba == kDataFirst + 1);
  std::vector<uint8_t> r (B); get (kDataFirst + 9, r.data ()); CHECK (allZero (r.data (), B)); get (kDataFirst, r.data ()); CHECK (allZero (r.data (), B));
  CHECK (freshSetup ());                                    // after the erase NativeRamBlock makes the store
}
void sInterruptedErase ()
{
  { std::vector<uint8_t> bm = blk (); bm[3] = 1; put (kDataFirst + 2, bm.data ()); }
  args ({{"data-persist", "2"}, {"y700-ufs-store-init", "1"}}); attach (); CHECK (!open ()); CHECK (writesSince (0) == 0);
}
void sBoundElsewhere ()
{
  std::vector<uint8_t> h = header (1, persist::kBound, kDataFirst + 8); put (kDataFirst, h.data ());
  args ({{"data-persist", "2"}}); attach (); CHECK (!open ()); CHECK (writesSince (0) == 0);
}
void sDamagedExtension ()
{
  std::vector<uint8_t> h = header (1, persist::kBound, kDataFirst); h[100] ^= 1; put (kDataFirst, h.data ());
  args ({{"data-persist", "2"}}); attach (); CHECK (!open ()); CHECK (writesSince (0) == 0);
}
void sDestructiveArgs ()
{
  std::vector<uint8_t> h = header (); put (kDataFirst, h.data ());
  args ({{"data-persist", "2"}, {"data-store-replace", "1"}}); attach (); CHECK (!open ()); CHECK (writesSince (0) == 0);
}
void sFailedWriteCloses ()
{
  std::vector<uint8_t> h = header (); put (kDataFirst, h.data ()); args ({{"data-persist", "2"}}); attach (); CHECK (open ());
  failWriteAt = writes; std::vector<uint8_t> p (B * 40, 1); CHECK (!y700_store_write_cached (300, 40, p.data ()));
  size_t at = cmds.size (); CHECK (!y700_store_write_cached (400, 1, p.data ())); CHECK (!y700_store_sync ()); CHECK (writesSince (at) == 0);
}
void sFailedSyncCloses ()
{
  std::vector<uint8_t> h = header (); put (kDataFirst, h.data ()); args ({{"data-persist", "2"}}); attach (); CHECK (open ());
  failSyncAt = syncs; CHECK (!y700_store_sync ()); std::vector<uint8_t> p = blk (1); size_t at = cmds.size (); CHECK (!y700_store_write_cached (400, 1, p.data ())); CHECK (writesSince (at) == 0);
}
void sGone ()
{
  std::vector<uint8_t> h = header (); put (kDataFirst, h.data ()); args ({{"data-persist", "2"}}); attach (); CHECK (open ());
  y700storeGone ("test"); CHECK (y700_store_ready () == -1);
  std::vector<uint8_t> p = blk (1); size_t at = cmds.size (); CHECK (!y700_store_write_cached (400, 1, p.data ())); CHECK (!y700_store_read (400, 1, p.data ())); CHECK (cmds.size () == at);
}
// The quiesce through the platform function, with a NativeRamBlock whose flush writes a dirty bitmap block and a page (as a racing writer).
struct FakeDisk : IOBlockStorageDevice {
  int pageResult = -1, bitmapResult = -1;
  IOReturn doSynchronize (uint64_t, uint64_t, uint32_t) override
  {
    shimVfs ("flush");                                       // W3: where NativeRamBlock's flush comes among the file systems' calls
    std::vector<uint8_t> p = blk (2); pageResult = y700_store_write_cached (1000, 1, p.data ());
    std::vector<uint8_t> bm = blk (); bm[0] = 1; bitmapResult = y700_store_write_cached (1, 1, bm.data ());
    return y700_store_sync () ? kIOReturnSuccess : kIOReturnIOError;
  }
};
// W3: the mounts the file-system sync sees: only writable APFS ones are synced
void mounts ()
{
  auto m = [] (const char *type, const char *on, bool ro) { ShimMount x {}; snprintf (x.st.f_fstypename, 16, "%s", type); snprintf (x.st.f_mntonname, 1024, "%s", on); x.ro = ro; return x; };
  gShimMounts = { m ("apfs", "/", true), m ("devfs", "/dev", false), m ("apfs", "/System/Volumes/Data", false), m ("apfs", "/System/Volumes/VM", false) };
}
std::string vfsCalls () { std::lock_guard<std::mutex> g (gShimVfsLock); std::string r; for (auto &c : gShimVfsCalls) r += c + ";"; return r; }
void sQuiesce ()
{
  std::vector<uint8_t> h = header (); put (kDataFirst, h.data ()); args ({{"data-persist", "2"}}); attach (); CHECK (open ()); mounts ();
  FakeDisk *d = new FakeDisk; gShimServices["NativeRamBlock"] = d;
  CHECK (gShimResources.count ("y700-ufs-quiesce")); CHECK (gShimLastCall && gShimLastCall->armed && gShimLastCall->at == 360ULL * NSEC_PER_SEC);
  OSSymbol s { "y700-ufs-quiesce" }; gShimResources["y700-ufs-quiesce"]->callPlatformFunction (&s, false, reinterpret_cast<void *> (uintptr_t (5000)), nullptr, nullptr, nullptr);
  CHECK (d->pageResult == 1 && d->bitmapResult == 1);       // W3: Data stays writable through the flush (no freeze, no EIO for APFS)
  CHECK (y700storeWindow ()->closed); CHECK (strstr (gShimLog.c_str (), "quiesced (CDC reset): flush ok, window closed"));
  CHECK (strstr (gShimLog.c_str (), "flush rounds: 3"));    // a page came in during each flush: three rounds, then closed anyway
  // the file systems first (writable APFS only, fsync MNT_WAIT then F_FULLFSYNC on each root), then NativeRamBlock's flush
  CHECK (vfsCalls ().rfind ("lookup /System/Volumes/Data;fsync /System/Volumes/Data wait;fullfsync /System/Volumes/Data;put /System/Volumes/Data;"
                             "lookup /System/Volumes/VM;fsync /System/Volumes/VM wait;fullfsync /System/Volumes/VM;put /System/Volumes/VM;flush;", 0) == 0);
  CHECK (strstr (gShimLog.c_str (), "file systems synced: 2 of 2 writable APFS mounts")); CHECK (strstr (gShimLog.c_str (), "late Data writes are refused"));
  std::vector<uint8_t> p = blk (1); size_t at = cmds.size (); CHECK (!y700_store_write_cached (400, 1, p.data ())); CHECK (writesSince (at) == 0);
  gShimLastCall->f (nullptr, nullptr);                       // the timed one later: nothing more
  CHECK (writesSince (at) == 0);
}
void sQuiesceBeforeSeal ()
{
  std::vector<uint8_t> h = header (); put (kDataFirst, h.data ()); args ({{"data-persist", "2"}}); attach ();
  CHECK (gShimResources.count ("y700-ufs-quiesce"));        // published at attach, before NativeRamBlock can open
  OSSymbol s { "y700-ufs-quiesce" };                        // a CDC reset before the open, through the platform function itself
  gShimResources["y700-ufs-quiesce"]->callPlatformFunction (&s, false, reinterpret_cast<void *> (uintptr_t (2000)), nullptr, nullptr, nullptr);
  CHECK (!open ()); CHECK (strstr (why, "quiesce")); CHECK (writesSince (0) == 0);
}
void sTimedBeforeSeal ()
{
  std::vector<uint8_t> h = header (); put (kDataFirst, h.data ()); args ({{"data-persist", "2"}}); attach ();
  CHECK (gShimLastCall && gShimLastCall->armed); gShimLastCall->f (nullptr, nullptr);   // the timed quiesce fires before the open
  CHECK (!open ()); CHECK (writesSince (0) == 0);
}
void sCdcBeforeAttach ()
{
  std::vector<uint8_t> h = header (); put (kDataFirst, h.data ()); args ({{"data-persist", "2"}});
  y700storePublishTable (&gShimProvider);
  CHECK (gShimResources.count ("y700-ufs-quiesce"));        // a CDC reset before the transport exists
  OSSymbol s { "y700-ufs-quiesce" }; gShimResources["y700-ufs-quiesce"]->callPlatformFunction (&s, false, reinterpret_cast<void *> (uintptr_t (2000)), nullptr, nullptr, nullptr);
  attach (); CHECK (!open ()); CHECK (writesSince (0) == 0);
}
void sUsbResetMarker ()                                     // the CDC reset came before this driver published its quiesce: only the marker is there
{
  std::vector<uint8_t> h = header (); put (kDataFirst, h.data ()); args ({{"data-persist", "2"}}); attach ();
  IOService::publishResource ("y700-reset-requested", nullptr); CHECK (!open ()); CHECK (writesSince (0) == 0);
}
void sShortReset () { std::vector<uint8_t> h = header (); put (kDataFirst, h.data ()); args ({{"data-persist", "2"}, {"piano-reset-after", "100"}}); attach (); CHECK (!open ()); CHECK (writesSince (0) == 0); }
void sQuiesceRace ()
{
  std::vector<uint8_t> h = header (); put (kDataFirst, h.data ()); args ({{"data-persist", "2"}}); attach (); CHECK (open ());
  struct D : IOBlockStorageDevice { IOReturn doSynchronize (uint64_t, uint64_t, uint32_t) override { return y700_store_sync () ? kIOReturnSuccess : kIOReturnIOError; } };
  gShimServices["NativeRamBlock"] = new D;
  std::atomic<bool> stop { false }; std::vector<std::thread> th;
  for (int k = 0; k < 4; ++k) th.emplace_back ([k, &stop] { std::vector<uint8_t> p (B * 8, uint8_t (k)); for (uint64_t i = 0; !stop; ++i) y700_store_write_cached (200 + (i * 8 + k * 100000) % 6000000, 8, p.data ()); });
  IOSleep (30);
  OSSymbol s { "y700-ufs-quiesce" }; gShimResources["y700-ufs-quiesce"]->callPlatformFunction (&s, false, reinterpret_cast<void *> (uintptr_t (5000)), nullptr, nullptr, nullptr);
  const size_t after = cmds.size (); IOSleep (30); stop = true; for (auto &x : th) x.join ();
  CHECK (y700storeWindow ()->closed); CHECK (cmds.size () == after);   // twrite/tsync also fail the test if one is sent while closed
}
// W3: the shutdown quiesce, IOKit's halt/restart action: registered below the provider at the start, called by IOCPURunPlatformHaltRestartActions
// as IOServicePlatformAction does (p1 the priority, p2 PEHaltRestart's type).
IOService *haltAction ()
{
  for (IOService *s : gShimRegistered) if (s->props.count ("IOPlatformHaltRestartAction") && s->provider == &gShimProvider) return s;
  return nullptr;
}
IOReturn halt (uintptr_t type)
{
  IOService *a = haltAction (); if (!a) return kIOReturnNotFound;
  OSSymbol s { "IOPlatformHaltRestartAction" };
  return a->callPlatformFunction (&s, false, reinterpret_cast<void *> (uintptr_t (a->props["IOPlatformHaltRestartAction"])), reinterpret_cast<void *> (type), nullptr, nullptr);
}
void sHaltPowerOff ()
{
  std::vector<uint8_t> h = header (); put (kDataFirst, h.data ()); args ({{"data-persist", "2"}}); attach (); CHECK (open ()); mounts ();
  CHECK (haltAction () && haltAction ()->props["IOPlatformHaltRestartAction"] == 1000); CHECK (strstr (gShimLog.c_str (), "and at every power-off and restart"));
  FakeDisk *d = new FakeDisk; gShimServices["NativeRamBlock"] = d;
  for (uintptr_t ty : { uintptr_t (kPEPagingOff), uintptr_t (kPEHangCPU), uintptr_t (kPEPanicSync), uintptr_t (kPEPanicRestartCPU) }) CHECK (halt (ty) == kIOReturnSuccess);
  CHECK (!y700storeWindow ()->closed && !y700storeWindow ()->frozen); CHECK (!strstr (gShimLog.c_str (), "quiesced ("));   // other types: nothing
  std::vector<uint8_t> p = blk (1); CHECK (y700_store_write_cached (400, 1, p.data ()));                                  // Data still writable
  CHECK (halt (kPEHaltCPU) == kIOReturnSuccess);
  CHECK (d->pageResult == 1 && d->bitmapResult == 1); CHECK (y700storeWindow ()->closed);
  CHECK (strstr (gShimLog.c_str (), "quiesced (shutdown: power-off): flush ok, window closed"));
  CHECK (vfsCalls ().find ("lookup") == std::string::npos); // reboot(2) synced and unmounted before PEHaltRestart: no file-system calls here
  size_t at = cmds.size (); CHECK (!y700_store_write_cached (401, 1, p.data ())); CHECK (!y700_store_sync ()); CHECK (cmds.size () == at);
}
void sHaltRestartAfterCdc ()
{
  std::vector<uint8_t> h = header (); put (kDataFirst, h.data ()); args ({{"data-persist", "2"}}); attach (); CHECK (open ());
  gShimServices["NativeRamBlock"] = new FakeDisk;
  OSSymbol s { "y700-ufs-quiesce" }; gShimResources["y700-ufs-quiesce"]->callPlatformFunction (&s, false, reinterpret_cast<void *> (uintptr_t (5000)), nullptr, nullptr, nullptr);
  size_t at = cmds.size (); CHECK (halt (kPERestartCPU) == kIOReturnSuccess); CHECK (cmds.size () == at);   // Y700Usb's halt_all_cpus(TRUE) after its quiesce
  CHECK (strstr (gShimLog.c_str (), "quiesced (shutdown: restart, earlier: CDC reset): flush ok, window closed"));
}
void sHaltBeforeOpen ()                                       // a power-off before NativeRamBlock opened the store: no seal afterwards
{
  std::vector<uint8_t> h = header (); put (kDataFirst, h.data ()); args ({{"data-persist", "2"}}); attach ();
  CHECK (halt (kPEUPSDelayHaltCPU) == kIOReturnSuccess); CHECK (strstr (gShimLog.c_str (), "quiesced (shutdown: power-off): no window open"));
  CHECK (!open ()); CHECK (writesSince (0) == 0);
}
void sHaltNotRegistered ()                                    // no provider: no shutdown quiesce, so the store does not open
{
  std::vector<uint8_t> h = header (); put (kDataFirst, h.data ()); args ({{"data-persist", "2"}}); attach (true, nullptr);
  CHECK (!haltAction ()); CHECK (!open ()); CHECK (strstr (why, "quiesce is not armed")); CHECK (writesSince (0) == 0);
  CHECK (strstr (gShimLog.c_str (), "shutdown quiesce could not be registered"));
}
void sHaltUfsHangs ()                                         // the UFS does not answer: given up after 10 s (no priority message seen), the halt goes on
{
  std::vector<uint8_t> h = header (); put (kDataFirst, h.data ()); args ({{"data-persist", "2"}}); attach (); CHECK (open ());
  gShimServices["NativeRamBlock"] = new FakeDisk; hangSyncMs = 40000;
  const uint64_t t0 = mach_absolute_time (); CHECK (halt (kPERestartCPU) == kIOReturnSuccess); const uint64_t ms = (mach_absolute_time () - t0) / 1000000;
  CHECK (ms >= 9900 && ms < 11500); CHECK (strstr (gShimLog.c_str (), "quiesce INCOMPLETE (shutdown: restart): not finished in 10000 ms: unclean reset"));   // no priority message seen: 10 s
}
// W3: the timed quiesce: file systems, flush, close; late writes and flushes are held (not failed) until the reset, nothing is sent.
void sTimedHold ()
{
  std::vector<uint8_t> h = header (); put (kDataFirst, h.data ()); args ({{"data-persist", "2"}}); attach (); CHECK (open ()); mounts ();
  struct D : IOBlockStorageDevice { IOReturn doSynchronize (uint64_t, uint64_t, uint32_t) override { shimVfs ("flush"); return y700_store_sync () ? kIOReturnSuccess : kIOReturnIOError; } };
  gShimServices["NativeRamBlock"] = new D;
  CHECK (gShimLastCall && gShimLastCall->armed); gShimLastCall->f (nullptr, nullptr);
  CHECK (y700storeWindow ()->closed); CHECK (strstr (gShimLog.c_str (), "quiesced (timed reset in 60 s): flush ok, window closed (writes"));
  CHECK (!strstr (gShimLog.c_str (), "flush rounds")); CHECK (strstr (gShimLog.c_str (), "late Data writes are held until the timed reset"));
  CHECK (vfsCalls ().find ("fullfsync /System/Volumes/Data;put /System/Volumes/Data;lookup /System/Volumes/VM") != std::string::npos);
  const size_t at = cmds.size (); std::atomic<int> back { 0 };
  std::thread ([&back] { std::vector<uint8_t> p = blk (3); y700_store_write_cached (500, 1, p.data ()); back++; }).detach ();
  std::thread ([&back] { y700_store_sync (); back++; }).detach ();
  IOSleep (400);
  CHECK (back == 0); CHECK (cmds.size () == at);              // both wait; nothing sent, nothing failed
  CHECK (strstr (gShimLog.c_str (), "Data writes after the quiesce are held until the timed reset"));
  CHECK (!strstr (gShimLog.c_str (), "WRITE(10)") && !strstr (gShimLog.c_str (), "refused"));
  std::vector<uint8_t> r = blk (); CHECK (y700_store_read (500, 1, r.data ()));   // reads go on
}
// Codex W3 P0: a power-off while late writes are held: the priority message (before NativeRamBlock's systemWillShutdown) releases them at once.
void sHoldReleasedByHalt ()
{
  std::vector<uint8_t> h = header (); put (kDataFirst, h.data ()); args ({{"data-persist", "2"}}); attach (); CHECK (open ()); mounts ();
  struct D : IOBlockStorageDevice { IOReturn doSynchronize (uint64_t, uint64_t, uint32_t) override { return y700_store_sync () ? kIOReturnSuccess : kIOReturnIOError; } };
  gShimServices["NativeRamBlock"] = new D;
  gShimLastCall->f (nullptr, nullptr);
  std::atomic<int> back { 0 }, result { -1 };
  std::thread ([&] { std::vector<uint8_t> p = blk (3); result = y700_store_write_cached (500, 1, p.data ()); back++; }).detach ();
  IOSleep (300); CHECK (back == 0);
  CHECK (gShimPriorityHandler); const uint64_t t0 = mach_absolute_time ();
  gShimPriorityHandler (gShimPriorityTarget, nullptr, kIOMessageSystemWillPowerOff, nullptr, nullptr, 0);   // handlePlatformHaltRestart's first phase
  for (int i = 0; i < 50 && back == 0; ++i) IOSleep (10);
  CHECK (back == 1 && result == 0); CHECK ((mach_absolute_time () - t0) / 1000000 < 400);
  CHECK (strstr (gShimLog.c_str (), "held Data writes released (power-off): refused from now on"));
  std::vector<uint8_t> p = blk (4); const uint64_t t1 = mach_absolute_time (); CHECK (!y700_store_write_cached (501, 1, p.data ())); CHECK (!y700_store_sync ());
  CHECK ((mach_absolute_time () - t1) / 1000000 < 50);       // later ones: refused without waiting
  CHECK (halt (kPEHaltCPU) == kIOReturnSuccess); CHECK (strstr (gShimLog.c_str (), "quiesced (shutdown: power-off, earlier: timed reset in 60 s): flush ok"));
}
void sHaltDeadlineFromMessage ()                              // the halt action's deadline counts from the priority message: 25 s at most in all
{
  std::vector<uint8_t> h = header (); put (kDataFirst, h.data ()); args ({{"data-persist", "2"}}); attach (); CHECK (open ());
  gShimServices["NativeRamBlock"] = new FakeDisk; hangSyncMs = 40000;
  gShimPriorityHandler (gShimPriorityTarget, nullptr, kIOMessageSystemWillRestart, nullptr, nullptr, 0);
  IOSleep (12000);                                            // the power plane took 12 s
  const uint64_t t0 = mach_absolute_time (); CHECK (halt (kPERestartCPU) == kIOReturnSuccess); const uint64_t ms = (mach_absolute_time () - t0) / 1000000;
  CHECK (ms >= 12800 && ms < 14000); CHECK (strstr (gShimLog.c_str (), "quiesce INCOMPLETE (shutdown: restart): not finished in 130"));
}
void sFsSyncHangs ()                                          // a file system that does not answer: a third of the deadline, then the flush anyway
{
  std::vector<uint8_t> h = header (); put (kDataFirst, h.data ()); args ({{"data-persist", "2"}}); attach (); CHECK (open ()); mounts ();
  gShimFsyncHook = [] (const std::string &) { IOSleep (60000); return 0; };
  gShimServices["NativeRamBlock"] = new FakeDisk;
  OSSymbol s { "y700-ufs-quiesce" }; gShimResources["y700-ufs-quiesce"]->callPlatformFunction (&s, false, reinterpret_cast<void *> (uintptr_t (3000)), nullptr, nullptr, nullptr);
  CHECK (strstr (gShimLog.c_str (), "file systems: sync not finished in 1000 ms; flushing what is there"));
  CHECK (strstr (gShimLog.c_str (), "quiesced (CDC reset): flush ok, window closed")); CHECK (y700storeWindow ()->closed);
}
void sT1Pass ()
{
  args ({{"y700-ufs-wtest", "256"}, {"data-store-lba", nullptr}}); attach (false);
  CHECK (strstr (gShimLog.c_str (), "T1 write test: PASS")); CHECK (strstr (gShimLog.c_str (), "zeroed again: yes"));
  std::set<uint64_t> lbas; for (auto &c : cmds) if (c.op == 'w') for (uint32_t i = 0; i < c.n; ++i) lbas.insert (c.lba + i);
  CHECK (!lbas.empty () && *lbas.begin () == kDataFirst && *lbas.rbegin () == kDataFirst + 255);
  std::vector<uint8_t> r (B); for (uint64_t l = kDataFirst; l < kDataFirst + 256; ++l) { get (l, r.data ()); CHECK (allZero (r.data (), B)); }
}
void sT1Foreign ()
{
  std::vector<uint8_t> x = blk (0xa5); put (kDataFirst + 70, x.data ());
  args ({{"y700-ufs-wtest", "256"}, {"data-store-lba", nullptr}}); attach (false);
  CHECK (strstr (gShimLog.c_str (), "holds something else (nothing written)")); CHECK (writesSince (0) == 0);
}
void sT1CutRun ()
{
  std::vector<uint8_t> a (B), b (B); fillPattern (a.data (), kDataFirst + 3, 1); put (kDataFirst + 3, a.data ()); fillPattern (b.data (), kDataFirst, 2); put (kDataFirst, b.data ());
  args ({{"y700-ufs-wtest", "256"}, {"data-store-lba", nullptr}}); attach (false); CHECK (strstr (gShimLog.c_str (), "T1 write test: PASS"));
}
void sT1WrongPass ()
{
  std::vector<uint8_t> a (B); fillPattern (a.data (), kDataFirst + 3, 2); put (kDataFirst + 3, a.data ());      // pass 2 is only ever at the first block
  args ({{"y700-ufs-wtest", "256"}, {"data-store-lba", nullptr}}); attach (false); CHECK (writesSince (0) == 0);
}
void sT1WriteFails ()
{
  failWriteAt = 3; args ({{"y700-ufs-wtest", "256"}, {"data-store-lba", nullptr}}); attach (false);
  CHECK (strstr (gShimLog.c_str (), "pass 1 write or flush failed")); CHECK (!strstr (gShimLog.c_str (), "T1 write test: PASS"));
}
void sNoPartition ()
{
  args ({{"data-persist", "2"}, {"y700-ufs-store-init", "1"}, {"y700-ufs-data", "0DAA0B20-CF3C-4661-B2D8-AD6C53337EC8,22751232,123871225"}}); attach ();
  CHECK (!open ()); CHECK (writesSince (0) == 0);
}
#else
void sRoProbe ()
{
  args ({{"data-persist", "1"}}); attach (); CHECK (open ());
  std::vector<uint8_t> p = blk (1); CHECK (!y700_store_write_cached (400, 1, p.data ())); CHECK (!y700_store_write (1, 1, p.data ())); CHECK (!y700_store_sync ());
  CHECK (!y700storeWindow ()->sealed);
}
void sRoClamps () { args ({{"data-persist", "2"}, {"y700-ufs-store-init", "1"}}); attach (); CHECK (y700_store_mode () == 0); CHECK (!open ()); }
#endif

int main ()
{
  struct S { const char *name; void (*f) (); } all[] = {
#if Y700_UFS_DATA_WRITES
    {"blank needs init", sBlankNeedsInit}, {"not ready before publish", sNotReadyBeforePublish}, {"init and fresh set-up", sInitFresh},
    {"resume rules", sResumeRules}, {"bitmap clear refused", sBitmapClear}, {"second read differs", sSecondReadDiffers},
    {"damaged refused", sDamagedAndErase}, {"erase order", sEraseOrder}, {"interrupted erase", sInterruptedErase}, {"bound elsewhere", sBoundElsewhere},
    {"damaged extension", sDamagedExtension}, {"destructive args", sDestructiveArgs}, {"failed write closes", sFailedWriteCloses},
    {"failed sync closes", sFailedSyncCloses}, {"transport gone", sGone}, {"quiesce", sQuiesce}, {"quiesce before seal", sQuiesceBeforeSeal}, {"timed quiesce before seal", sTimedBeforeSeal}, {"reset under 120 s", sShortReset}, {"CDC reset before attach", sCdcBeforeAttach}, {"USB reset marker", sUsbResetMarker},
    {"quiesce race", sQuiesceRace}, {"halt: power-off", sHaltPowerOff}, {"halt: restart after CDC", sHaltRestartAfterCdc},
    {"halt before open", sHaltBeforeOpen}, {"halt action not registered", sHaltNotRegistered}, {"halt: UFS hangs", sHaltUfsHangs},
    {"timed quiesce holds late writes", sTimedHold}, {"hold released by a power-off", sHoldReleasedByHalt}, {"halt deadline from the message", sHaltDeadlineFromMessage}, {"file-system sync hangs", sFsSyncHangs}, {"T1 pass", sT1Pass}, {"T1 foreign", sT1Foreign}, {"T1 cut run", sT1CutRun}, {"T1 wrong pass", sT1WrongPass},
    {"T1 write fails", sT1WriteFails}, {"partition refused", sNoPartition},
#else
    {"ro probe", sRoProbe}, {"ro clamps", sRoClamps},
#endif
  };
  int bad = 0;
  for (auto &s : all) {
    fflush (stdout);
    const pid_t pid = fork ();
    if (!pid) { s.f (); fflush (stdout); _exit (t::failures ? 1 : 0); }
    int st = 0; waitpid (pid, &st, 0);
    const bool ok = WIFEXITED (st) && WEXITSTATUS (st) == 0;
    printf ("%s %s\n", ok ? "ok  " : "FAIL", s.name); bad += !ok;
  }
  printf ("%s store_host_test (%s build): %zu scenarios, %d failed\n", bad ? "FAIL" : "ok  ", Y700_UFS_DATA_WRITES ? "write" : "read-only", sizeof all / sizeof all[0], bad);
  return bad ? 1 : 0;
}
