// SPDX-License-Identifier: BSD-2-Clause-Patent
// rdisk_names_test.c (task K4): ramdisk/rdisk-names.h on the host. cc -std=c11 -Wall -Wextra -o /tmp/t tests/rdisk_names_test.c && /tmp/t
#include <stdio.h>
#include <string.h>
#include "../ramdisk/rdisk-names.h"
static int bad, n;
static void check(int ok, const char *what) { n++; if (!ok) { bad++; printf("FAIL %s\n", what); } }
static void find(const char *list, const char *want, const char *expect) {
  char raw[16] = "unchanged"; int r = rn_find(list, want, raw);
  char what[160]; snprintf(what, sizeof what, "find '%s' in '%s' -> %s", want, list, expect ? expect : "none");
  check(expect ? r == 1 && !strcmp(raw, expect) : r == 0, what);
}
int main(void) {
  char names[8][32]; unsigned long long mib[8];
  check(rn_list("SystemOS:256,OS:1024", names, mib) == 2 && !strcmp(names[0], "SystemOS") && mib[0] == 256 && !strcmp(names[1], "OS") && mib[1] == 1024, "list of two");
  check(rn_list("OS:0", names, mib) == 1 && mib[0] == 0, "zero MiB");
  check(rn_list("a.b_c-d:999999", names, mib) == 1 && mib[0] == 999999, "name characters, six digits");
  const char *refused[] = {"", "256,1024", "OS", "OS:", ":5", "OS:1234567", "OS:5,", "OS:5,,X:1", "OS 5", "O S:5", "OS:5x", "OS:-5",
                           "A:1,B:1,C:1,D:1,E:1,F:1,G:1,H:1,I:1", "abcdefghijklmnopqrstuvwxyzabcdef:1"};
  for (unsigned i = 0; i < sizeof refused / sizeof *refused; i++) { char w[80]; snprintf(w, sizeof w, "list '%s' refused", refused[i]); check(rn_list(refused[i], names, mib) == 0, w); }
  check(rn_list("A:1,B:1,C:1,D:1,E:1,F:1,G:1,H:1", names, mib) == 8, "eight entries");
  find("SystemOS disk0 OS disk2", "OS", "/dev/rdisk2");          // the tablet on 2026-12-13: SystemOS's APFS container took disk1
  find("SystemOS disk0 OS disk2", "SystemOS", "/dev/rdisk0");
  find("SystemOS disk0", "OS", 0);                                // not registered yet
  find("SystemOSX disk0 OS disk12", "SystemOS", 0);               // whole names only
  find("SystemOSX disk0 OS disk12", "OS", "/dev/rdisk12");
  find("XOS disk3", "OS", 0);
  find("", "OS", 0);
  find("OS disk", "OS", 0);
  find("OS disk1234", "OS", 0);
  find("OS disk1x", "OS", 0);
  find("OS rdisk1", "OS", 0);
  find("OS  disk1", "OS", 0);
  find("OS disk1 ", "OS", "/dev/rdisk1");
  find("OS/x disk1", "OS", 0);
  printf("%s rdisk_names_test: %d checks passed, %d failed\n", bad ? "FAIL" : "ok  ", n - bad, bad); return bad != 0;
}
