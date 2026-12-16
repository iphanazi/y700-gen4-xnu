#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Host unit test of Y700PmicReset.h against a simulated SPMI arbiter v7 and PMIC GPIO.
# The headers are looked up beside this script, then in ../drivers/Y700Usb, then in ../in.
# Y700_PMIC_HEADERS=DIR puts DIR first.
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
dirs=(${Y700_PMIC_HEADERS:+"$Y700_PMIC_HEADERS"} "$here" "$here/../drivers/Y700Usb" "$here/../in")
includes=()
for header in Y700PmicReset.h Y700UsbHw.h; do
  found=
  for dir in "${dirs[@]}"; do
    if [ -f "$dir/$header" ]; then found="$dir"; break; fi
  done
  if [ -z "$found" ]; then echo "FAIL $header not found" >&2; exit 1; fi
  includes+=(-I "$found")
done

tmp="$(mktemp -d "${TMPDIR:-/tmp}/pmic-reset.XXXXXX")"
trap 'rm -rf "$tmp"' EXIT

"${CXX:-clang++}" -std=c++17 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -O1 -g \
  -DY700_PMIC_RESET_HOST_TEST -I "$here/pmic_reset_stub" "${includes[@]}" \
  "$here/pmic_reset_host.cpp" -o "$tmp/pmic_reset_host"
"$tmp/pmic_reset_host"
