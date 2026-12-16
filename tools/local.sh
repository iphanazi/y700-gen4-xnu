# SPDX-License-Identifier: BSD-2-Clause-Patent
# local.sh: sourced (bash) by the tools that must know your own machines. Reads NAME=value lines from tools/local.env, then from
# ~/.config/y700-macos/local.env; or only from the file $Y700_LOCAL_ENV names. Neither is in the repository: copy tools/local.env.example.
# A value in the environment wins, then the first file that has the name. The lines are data, never run. tools/localenv.py is the same for Python.
y700_local_read() {
  local f l n
  if [ -n "${Y700_LOCAL_ENV:-}" ]; then set -- "$Y700_LOCAL_ENV"; else set -- "$(dirname "${BASH_SOURCE[0]}")/local.env" "${HOME:-/nonexistent}/.config/y700-macos/local.env"; fi
  for f; do [ -r "$f" ] && [ ! -d "$f" ] || continue
    while IFS= read -r l || [ -n "$l" ]; do l=${l%$'\r'}
      case "$l" in ""|"#"*) continue;; Y700_*=*) n=${l%%=*};; *) echo "$f: not a comment and not Y700_NAME=value, line ignored" >&2; continue;; esac
      case "$n" in *[!A-Z0-9_]*) echo "$f: a name with other characters than A-Z, 0-9 and _, line ignored" >&2; continue;; esac
      [ -n "${!n+set}" ] || printf -v "$n" %s "${l#*=}"
    done < "$f"
  done; }
y700_local_read
# y700_need NAME WHAT: stops the calling program when NAME has no value.
y700_need() { [ -n "${!1:-}" ] || { echo "$1 is not set: $2. Put it into tools/local.env (see tools/local.env.example) or into the environment." >&2; exit 1; }; }
# y700_esp FILE: FILE (loader/install.sh, loader/custom-run.cfg) with the card's EFI partition UUID filled in, as loader/package.sh puts it into a package.
y700_esp() { y700_need Y700_ESP_UUID "the UUID of the SD card's EFI partition (findmnt -no UUID /boot/efi on the tablet's Linux)"
  [[ "$Y700_ESP_UUID" =~ ^[0-9A-F]{4}-[0-9A-F]{4}$ ]] || { echo "Y700_ESP_UUID: not a FAT volume ID such as 1234-ABCD" >&2; exit 1; }
  sed "s/@ESP_UUID@/$Y700_ESP_UUID/" "$1"; }
