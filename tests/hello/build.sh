#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# tests/hello/build.sh OUT: builds y700hello (arm64e, ad-hoc signed) into OUT on the Mac. See y700hello.m.
set -eu; cd "$(dirname "$0")"; out=${1:?OUT}; mkdir -p "$out"
xcrun clang -arch arm64e -mmacosx-version-min=26.0 -fobjc-arc -O2 -Wall -o "$out/y700hello" y700hello.m -framework AppKit -framework CoreGraphics
codesign -s - -f -i com.y700.hello "$out/y700hello"; codesign -dvvv "$out/y700hello" 2>&1 | grep -E "CDHash=|Identifier="
