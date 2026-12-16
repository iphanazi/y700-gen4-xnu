// SPDX-License-Identifier: BSD-2-Clause-Patent
// rdisk-names.h (task K4): pure helpers of init's init-rdisk-mib= (ramdisk/init.c), apart so that tests/rdisk_names_test.c checks them on the host.
// No libc, no system calls.
#pragma once

// A device name as Y700RoBlock writes it into machdep.y700_roblock: 1..31 of letters, digits, . _ -; *end gets the first byte after it.
static int rn_word(const char *p, const char **end) {
  int n = 0;
  while ((p[n] >= 'A' && p[n] <= 'Z') || (p[n] >= 'a' && p[n] <= 'z') || (p[n] >= '0' && p[n] <= '9') || p[n] == '.' || p[n] == '_' || p[n] == '-') if (++n > 31) return 0;
  *end = p + n; return n;
}
// init-rdisk-mib=NAME:MIB[,NAME:MIB...]: at most 8 entries, MIB of 1..6 digits (0 allowed: nothing read). 0 when the list is not that.
static int rn_list(const char *p, char names[8][32], unsigned long long mib[8]) {
  int count = 0;
  for (;;) {
    const char *e; int n = rn_word(p, &e); if (!n || *e != ':' || count == 8) return 0;
    for (int k = 0; k < n; k++) names[count][k] = p[k]; names[count][n] = 0;
    unsigned long long v = 0; int digits = 0; p = e + 1;
    while (*p >= '0' && *p <= '9') { if (++digits > 6) return 0; v = v * 10 + (unsigned long long)(*p++ - '0'); }
    if (!digits) return 0;
    mib[count++] = v;
    if (!*p) return count;
    if (*p++ != ',') return 0;
  }
}
// In machdep.y700_roblock's "NAME diskN NAME diskN ..." (single spaces), the raw device of NAME: "/dev/rdiskN" into raw (at least 16 bytes).
// 1 found; 0 not (yet) there, or the text is not of that form.
static int rn_find(const char *list, const char *want, char *raw) {
  const char *p = list;
  while (*p) {
    const char *e, *f; int n = rn_word(p, &e); if (!n || *e != ' ') return 0;
    if (e[1] != 'd' || e[2] != 'i' || e[3] != 's' || e[4] != 'k') return 0;
    int d = 0; f = e + 5; while (f[d] >= '0' && f[d] <= '9') if (++d > 3) return 0;
    if (!d || (f[d] && f[d] != ' ')) return 0;
    int same = 1; for (int k = 0; k <= n; k++) if ((k < n ? p[k] : 0) != want[k]) { same = 0; break; }
    if (same) { const char *pre = "/dev/rdisk"; int k = 0; for (; pre[k]; k++) raw[k] = pre[k]; for (int j = 0; j < d; j++) raw[k++] = f[j]; raw[k] = 0; return 1; }
    p = f + d; if (*p == ' ') p++;
  }
  return 0;
}
