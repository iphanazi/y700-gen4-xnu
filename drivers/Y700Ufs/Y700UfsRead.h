// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 (task K4): the read mode's interface (Y700UfsRead.cpp). Call only after y700ufsProbe returned every bit of kVerdictReadable.
#ifndef Y700_UFS_READ_H
#define Y700_UFS_READ_H
#include "Y700UfsHw.h"
#include <IOKit/IOService.h>
// wake: y700-ufs-wake=1, the one START STOP UNIT (POWER CONDITION ACTIVE) to LU 0xD0 if the device is in UFS-PowerDown or UFS-Sleep.
// publish: y700-ufs-publish=NAME (or nullptr): that LUN 0 partition as a read-only block device attached to owner (Y700RoBlock.h).
// Returns true when it published one: owner must then stay (its start returns true), and the request list stays running.
bool y700ufsReadTable (const Y700UfsPlace *place, bool wake, const char *publish, IOService *owner);
#endif
