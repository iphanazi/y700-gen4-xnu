#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Host unit tests for Y700Usb keyboard input parser & HID boot keyboard report sequences, and the K5g mouse.
set -euo pipefail
cd "$(dirname "$0")/.."
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
CXX=${CXX:-clang++}
"$CXX" -std=c++17 -O2 -Wall -Wextra -Werror -o "$TMP/usb_input_host" tests/usb_input_host.cpp
"$TMP/usb_input_host"
# K5g: the virtual mouse (`m` command, coalescer, report packing)
"$CXX" -std=c++17 -O2 -Wall -Wextra -Werror -o "$TMP/usb_mouse_host" tests/usb_mouse_host.cpp
"$TMP/usb_mouse_host"
"$CXX" -std=c++17 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -Wall -Wextra -Werror -o "$TMP/usb_mouse_asan" tests/usb_mouse_host.cpp
"$TMP/usb_mouse_asan"
