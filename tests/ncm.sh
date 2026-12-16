#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Host unit tests for Y700Usb's CDC-NCM network function: NTB16 writer/parser, frame queue, TX gate, TX FIFO plan (reference A's
# tests/ncm_host.cpp) and Y700Usb's composition, FIFO plan and Linux-style NTBs (y700Tests()).
set -euo pipefail
cd "$(dirname "$0")/.."
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
CXX=${CXX:-clang++}
"$CXX" -std=c++20 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter -fsanitize=address,undefined -fno-sanitize-recover=all \
  -I drivers/Y700Usb -o "$TMP/ncm_host" tests/ncm_host.cpp
"$TMP/ncm_host"
