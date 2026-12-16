#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# The RAM seed pre-disables these jobs. Unregister any already loaded by launchd.
for label do
    target="system/$label"
    if /bin/launchctl disable "$target" && /bin/launchctl print "$target" >/dev/null 2>&1; then
        /bin/launchctl bootout "$target"
    fi
done

# This job has a normal system bootstrap. Test the live store separately from
# the boot reporter's directory reader, without streaming the log to the console.
/usr/bin/log show --last 1s --process logd --no-pager --style compact >/dev/null
printf 'ERHAI-LOGD live_store_rc=%d\n' "$?" >&2
