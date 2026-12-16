// SPDX-License-Identifier: BSD-2-Clause-Patent
// wifi_firmware_host.c (task WM, on the Mac; tests/wifinet.sh builds it with DIR_PATH and WifiFiles.inc of made-up files): the upload
// protocol of tools/wifi/y700-wifi-firmware.c against a model of IORegistryEntrySetCFProperties. Checks: every chunk of amss20.bin in
// order at its offset, at most CHUNK bytes, alone until the last, which carries every other member whole; the reassembled bytes equal the
// file; kIOReturnUnsupported and kIOReturnExclusiveAccess end it with success after one call; a transient refusal asks for a retry that
// starts again at offset 0; kIOReturnNotPrivileged and kIOReturnBadMedia are final.
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
kern_return_t model_set(io_registry_entry_t entry, CFTypeRef properties);
#define IORegistryEntrySetCFProperties model_set
#define main uploader_main
#include "y700-wifi-firmware.c"
#undef main
#undef IORegistryEntrySetCFProperties

static kern_return_t script[8];   // the model's answers, call by call (0 after the script)
static unsigned calls, failures;
static size_t next_offset;
static CFMutableDataRef assembled;
static int saw_final;

#define CHECK(c, ...) do { if (!(c)) { printf("FAIL " __VA_ARGS__); printf("\n"); ++failures; } } while (0)

kern_return_t model_set(io_registry_entry_t entry, CFTypeRef properties)
{
    (void)entry;
    kern_return_t answer = calls < 8 ? script[calls] : 0;
    ++calls;
    CFDictionaryRef p = properties;
    CFDictionaryRef files = CFDictionaryGetValue(p, CFSTR("WifiFirmware"));
    CFNumberRef number = CFDictionaryGetValue(p, CFSTR("WifiFirmwareOffset"));
    int64_t offset = -1;
    CHECK(CFDictionaryGetCount(p) == 2 && files && number && CFNumberGetValue(number, kCFNumberSInt64Type, &offset), "call %u: the two keys", calls);
    if (!files || offset < 0) return answer;
    CFDataRef amss = CFDictionaryGetValue(files, CFSTR("amss20.bin"));
    CHECK(amss && CFDataGetLength(amss) > 0 && CFDataGetLength(amss) <= CHUNK, "call %u: an amss20.bin chunk of 1..CHUNK bytes", calls);
    if (!amss) return answer;
    if (offset == 0) { CFDataSetLength(assembled, 0); next_offset = 0; saw_final = 0; }
    CHECK((size_t)offset == next_offset, "call %u: offset %lld, expected %zu", calls, (long long)offset, next_offset);
    size_t total = 0;
    for (size_t i = 0; i < COUNT; ++i) if (!strcmp(firmware[i].name, "amss20.bin")) total = firmware[i].size;
    int last = (size_t)offset + (size_t)CFDataGetLength(amss) == total;
    CHECK(CFDictionaryGetCount(files) == (CFIndex)(last ? COUNT : 1), "call %u: %ld member(s), last %d", calls, (long)CFDictionaryGetCount(files), last);
    if (last) {
        for (size_t i = 0; i < COUNT; ++i) {
            if (!strcmp(firmware[i].name, "amss20.bin")) continue;
            CFStringRef key = CFStringCreateWithCString(NULL, firmware[i].name, kCFStringEncodingASCII);
            CFDataRef d = CFDictionaryGetValue(files, key);
            CHECK(d && CFEqual(d, contents[i]), "call %u: member %s whole", calls, firmware[i].name);
            CFRelease(key);
        }
    }
    if (answer == KERN_SUCCESS) {
        CFDataAppendBytes(assembled, CFDataGetBytePtr(amss), CFDataGetLength(amss));
        next_offset += (size_t)CFDataGetLength(amss);
        saw_final |= last;
    }
    return answer;
}

static int run(const char *what, const kern_return_t *answers, unsigned n, int want, unsigned want_calls)
{
    memset(script, 0, sizeof script);
    memcpy(script, answers, n * sizeof *answers);
    calls = 0;
    int got = send_firmware(0);
    if (got == 2) got = send_firmware(0);   // matched()'s one retry
    CHECK(got == want, "%s: result %d, expected %d", what, got, want);
    CHECK(!want_calls || calls == want_calls, "%s: %u call(s), expected %u", what, calls, want_calls);
    if (got == want && (!want_calls || calls == want_calls)) printf("ok   upload %s: result %d after %u call(s)\n", what, got, calls);
    return got;
}

int main(void)
{
    for (size_t i = 0; i < COUNT; ++i)
        if (!(contents[i] = load(&firmware[i]))) { printf("FAIL load %s\n", firmware[i].name); return 1; }
    assembled = CFDataCreateMutable(NULL, 0);
    size_t amss = 0;
    for (size_t i = 0; i < COUNT; ++i) if (!strcmp(firmware[i].name, "amss20.bin")) amss = i;
    const unsigned chunks = (unsigned)((firmware[amss].size + CHUNK - 1) / CHUNK);
    CHECK(chunks >= 3, "the made-up amss20.bin should need 3 chunks or more (%u)", chunks);

    run("accepted", NULL, 0, 0, chunks);
    CHECK(saw_final && CFEqual(assembled, contents[amss]), "accepted: the reassembled amss20.bin is the file");
    kern_return_t unsupported[] = {kIOReturnUnsupported}, exclusive[] = {kIOReturnExclusiveAccess};
    run("built-in firmware (kIOReturnUnsupported)", unsupported, 1, 0, 1);
    run("already installed (kIOReturnExclusiveAccess)", exclusive, 1, 0, 1);
    kern_return_t transient[] = {0, kIOReturnNoMemory};
    run("refused once at the second chunk, retried from 0", transient, 2, 0, 2 + chunks);
    CHECK(saw_final && CFEqual(assembled, contents[amss]), "retry: the reassembled amss20.bin is the file");
    kern_return_t twice[] = {kIOReturnNoMemory, kIOReturnNoMemory};
    run("refused twice", twice, 2, 2, 2);
    kern_return_t priv[] = {kIOReturnNotPrivileged}, media[] = {0, 0, kIOReturnBadMedia};
    run("not privileged (final)", priv, 1, 1, 1);
    run("bad media at the last chunk (final)", media, 3, 1, 3);
    if (failures) { printf("FAIL %u check(s)\n", failures); return 1; }
    printf("ok   y700-wifi-firmware upload protocol: %u chunks of at most %#x bytes, %zu members\n", chunks, CHUNK, COUNT);
    return 0;
}
