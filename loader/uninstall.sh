#!/bin/bash
# Switches the test off and removes its GRUB block and the kernel from the small FAT partition. Keeps results.
set -euo pipefail; [ "$(id -u)" = 0 ] || { echo "run with sudo"; exit 1; }
rm -f /boot/efi/y700/run/{go,BOOT.BIN,DISK.MAP}
sed -i -e '/^# >>> y700-probe >>>$/,/^# <<< y700-probe <<<$/d' -e '/^# >>> y700-run >>>$/,/^# <<< y700-run <<<$/d' /boot/grub/custom.cfg
grub-script-check /boot/grub/custom.cfg; sync; echo removed
