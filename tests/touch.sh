#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# tests/touch.sh: compile and run host unit tests for Y700Touch NT36536 decoder + HID pointer.
set -euo pipefail
cd "$(dirname "$0")/.."
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
CC=${CC:-clang}
CXX=${CXX:-clang++}
"$CC" -std=c11 -O2 -Wall -Wextra -Werror -Idrivers/Y700Touch -c drivers/Y700Touch/GeniSpi.c -o "$TMP/GeniSpi.o"
"$CXX" -std=c++17 -O2 -Wall -Wextra -Werror -Idrivers/Y700Touch tests/touch_host.cpp "$TMP/GeniSpi.o" -o "$TMP/touch_host"
"$TMP/touch_host"
PYTHONDONTWRITEBYTECODE=1 python3 drivers/Y700Touch/compile.py --self-test
