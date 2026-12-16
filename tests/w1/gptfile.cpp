// SPDX-License-Identifier: BSD-2-Clause-Patent
// reads the GPT blocks of a disk file and runs checkDataPartition (W1 fixture check)
#include <cstdio>
#include <vector>
#include "Y700UfsDataPlace.h"
using namespace y700ufs;
int main (int, char **argv)
{
  FILE *f = fopen (argv[1], "rb"); if (!f) return 2;
  std::vector<uint8_t> b (4 * 4096);
  const uint64_t at[4] = {1, kGptPrimaryEntries, kGptBackupHeader, kGptBackupEntries};
  for (int i = 0; i < 4; ++i) { fseeko (f, off_t (at[i] * 4096), SEEK_SET); if (fread (b.data () + i * 4096, 1, 4096, f) != 4096) return 3; }
  fseeko (f, 0, SEEK_END); const uint64_t last = uint64_t (ftello (f)) / 4096 - 1;
  const char *why = checkDataPartition (last, b.data (), b.data () + 4096, b.data () + 2 * 4096, b.data () + 3 * 4096);
  printf ("checkDataPartition: %s\n", why ? why : "the same");
  return why ? 1 : 0;
}
