// SPDX-License-Identifier: BSD-2-Clause-Patent
// Task WM: reference A's own profile parser (WifiProfile.h piano_wifi_profile_parse, the code Y700Wifi's level 7 and piano-wifi-supplicant
// run) on a file tools/wifi/profile.py wrote. tests/wifinet.sh builds it against the fetched reference tree and runs it:
//   wifi_profile_host FILE ok SSID_LEN PSK_HEX   the file parses, WPA2-PSK, that name length, the key exactly that (64 hex digits)
//   wifi_profile_host FILE refused               the parser refuses the file
// Prints lengths and results only.
#include "WifiProfile.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
  if (argc < 3) return 2;
  FILE *f = fopen(argv[1], "rb");
  if (!f) { perror(argv[1]); return 2; }
  static uint8_t text[4097];
  size_t n = fread(text, 1, sizeof text, f);
  fclose(f);
  struct piano_wifi_profile p;
  const char *why = n > 4096 ? "too long" : piano_wifi_profile_parse(text, (uint32_t)n, &p);
  int rc;
  if (!strcmp(argv[2], "refused")) {
    rc = why ? 0 : 1;
    printf("%s  refused as expected: %s\n", rc ? "FAIL" : "ok  ", why ? why : "(accepted)");
  } else {
    rc = !(why == NULL && argc == 5 && p.security == PianoWifiSecWpa2Psk && p.ssid_len == (uint8_t)atoi(argv[3]) &&
           p.psk_len == 64 && strlen(argv[4]) == 64 && !memcmp(p.psk, argv[4], 64));
    printf("%s  parsed: %s, name %u bytes, key %u characters\n", rc ? "FAIL" : "ok  ", why ? why : "no problem", p.ssid_len, p.psk_len);
  }
  piano_wifi_profile_wipe(&p);
  return rc;
}
