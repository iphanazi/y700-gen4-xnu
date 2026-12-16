// SPDX-License-Identifier: BSD-2-Clause-Patent
// y700-wifi-ifname (task WM, docs/wifi-macos.md): what the Wi-Fi shell jobs need from the I/O Registry, without ioreg. ioreg prints whole
// objects, and PianoWifiEthernet's carry the scan list (network names included); every write to fd 1 or 2 can reach the kernel log (the
// stderr-log patch), pipes included. This prints one checked token or nothing.
//   y700-wifi-ifname            the BSD name (en<N>) of PianoWifi80211's or PianoWifiEthernet's interface; exit 1 if there is none
//   y700-wifi-ifname answering  exit 0 when PianoWifi80211 has the property piano-wifi-apple80211-answering
//   y700-wifi-ifname adopted    PianoWifi80211's number piano-wifi-airportd-adopted (airportd's pid); exit 1 if there is none
// WM3: the controller is found as the provider of its interface, never by matching the controller itself. Neither class calls
// registerService() on itself before its interface has a BSD name (PianoWifiEthernet never does; PianoWifi80211 only once its filter is
// attached), and matching finds registered services only: desk-wifi-join (2026-12-14) ran this 720 times, all exit 1, also after macOS had
// named the interface en2. The interface itself is registered (PianoWifiEthernet::start), so it is matched as an IONetworkInterface and its
// provider checked by class (IOObjectConformsTo, which takes subclasses: PianoWifi80211 is a PianoWifiEthernet).
// Y700_WIFI_CONTROLLER and Y700_WIFI_MENU_CONTROLLER are the class names; tests/wifinet.sh builds a host copy with a Mac's own classes.
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <stdio.h>
#include <string.h>

#ifndef Y700_WIFI_CONTROLLER
#define Y700_WIFI_CONTROLLER "PianoWifiEthernet"
#endif
#ifndef Y700_WIFI_MENU_CONTROLLER
#define Y700_WIFI_MENU_CONTROLLER "PianoWifi80211"
#endif

// The first registered network interface whose provider (service plane) is a Y700_WIFI_CONTROLLER; *controller gets the provider.
static io_registry_entry_t wifiInterface(io_registry_entry_t *controller)
{
  io_iterator_t it = IO_OBJECT_NULL;
  *controller = IO_OBJECT_NULL;
  if (IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching("IONetworkInterface"), &it) != KERN_SUCCESS) return IO_OBJECT_NULL;
  io_registry_entry_t found = IO_OBJECT_NULL, s;
  while (!found && (s = IOIteratorNext(it)) != IO_OBJECT_NULL) {
    io_registry_entry_t parent = IO_OBJECT_NULL;
    if (IORegistryEntryGetParentEntry(s, kIOServicePlane, &parent) == KERN_SUCCESS && parent) {
      if (IOObjectConformsTo(parent, Y700_WIFI_CONTROLLER)) {
        found = s;
        *controller = parent;
        break;
      }
      IOObjectRelease(parent);
    }
    IOObjectRelease(s);
  }
  IOObjectRelease(it);
  return found;
}

// A property of the menu's controller (PianoWifi80211), or NULL.
static CFTypeRef menuProperty(CFStringRef key)
{
  io_registry_entry_t controller;
  io_registry_entry_t iface = wifiInterface(&controller);
  CFTypeRef v = NULL;
  if (iface && controller && IOObjectConformsTo(controller, Y700_WIFI_MENU_CONTROLLER))
    v = IORegistryEntryCreateCFProperty(controller, key, kCFAllocatorDefault, 0);
  if (controller) IOObjectRelease(controller);
  if (iface) IOObjectRelease(iface);
  return v;
}

int main(int argc, char **argv)
{
  if (argc == 2 && !strcmp(argv[1], "answering")) {
    CFTypeRef v = menuProperty(CFSTR("piano-wifi-apple80211-answering"));
    if (v) CFRelease(v);
    return v ? 0 : 1;
  }
  if (argc == 2 && !strcmp(argv[1], "adopted")) {
    CFTypeRef v = menuProperty(CFSTR("piano-wifi-airportd-adopted"));
    long long pid = 0;
    int ok = v && CFGetTypeID(v) == CFNumberGetTypeID() && CFNumberGetValue((CFNumberRef)v, kCFNumberLongLongType, &pid) && pid > 0;
    if (v) CFRelease(v);
    if (ok) printf("%lld\n", pid);
    return ok ? 0 : 1;
  }
  if (argc != 1) return 2;
  io_registry_entry_t controller;
  io_registry_entry_t iface = wifiInterface(&controller);
  CFTypeRef v = iface ? IORegistryEntryCreateCFProperty(iface, CFSTR("BSD Name"), kCFAllocatorDefault, 0) : NULL;
  if (controller) IOObjectRelease(controller);
  if (iface) IOObjectRelease(iface);
  char name[16] = {0};
  int ok = v && CFGetTypeID(v) == CFStringGetTypeID() && CFStringGetCString((CFStringRef)v, name, sizeof name, kCFStringEncodingASCII);
  if (v) CFRelease(v);
  if (ok && name[0] == 'e' && name[1] == 'n' && name[2] && strspn(name + 2, "0123456789") == strlen(name + 2)) {
    printf("%s\n", name);
    return 0;
  }
  return 1;
}
