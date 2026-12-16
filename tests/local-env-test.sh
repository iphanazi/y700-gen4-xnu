#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# local-env-test.sh: tools/local.sh (bash) and tools/localenv.py (Python) must read the same settings from the same file. Runs anywhere, contacts nobody.
set -u; cd "$(dirname "$0")/.."; W=$(mktemp -d); trap 'rm -rf "$W"' EXIT; bad=0; export PYTHONDONTWRITEBYTECODE=1 HOME=$W/home; mkdir -p "$HOME/.config/y700-macos"
unset Y700_A Y700_B Y700_C Y700_D Y700_E Y700_F
printf '# a comment\nY700_A=-o X=1 -J jump.example.org user@192.0.2.1\nY700_B=$(touch %s/ran) `id`\nY700_C=first\nY700_C=second\r\nY700_D=with return\r\nnot a line\nY700_E=x\nY700_F=no newline at the end' "$W" > "$W/env"
t() { b=$(bash -c '. tools/local.sh 2>/dev/null; echo "${!1:-}"' - "$2"); p=$(python3 -c 'import sys; sys.path.insert(0, "tools"); import localenv; print(localenv.setting(sys.argv[1]))' "$2")
  [ "$b" = "$3" ] && [ "$p" = "$3" ] && echo "ok   $1" || { echo "FAIL $1: bash '$b', Python '$p', wanted '$3'"; bad=1; }; }
export Y700_LOCAL_ENV=$W/env
t "a value with spaces and signs" Y700_A "-o X=1 -J jump.example.org user@192.0.2.1"
t "a value is never run" Y700_B "\$(touch $W/ran) \`id\`"; [ ! -e "$W/ran" ] || { echo "FAIL a value was run"; bad=1; }
t "the first of two lines" Y700_C first; t "a line from Windows" Y700_D "with return"; t "no newline at the end" Y700_F "no newline at the end"
Y700_E=environment t "the environment wins" Y700_E environment; Y700_E= t "also when it is empty" Y700_E ""; t "a name that is not there" Y700_NONE ""
unset Y700_LOCAL_ENV; echo Y700_HOMEONLY=yes > "$HOME/.config/y700-macos/local.env"; t "the file in the home folder" Y700_HOMEONLY yes
o=$(Y700_LOCAL_ENV=/dev/null bash -c '. tools/local.sh; y700_need Y700_TABLET "what it is"; echo went on' 2>&1); [ $? = 1 ] && grep -q "Y700_TABLET is not set: what it is" <<< "$o" && ! grep -q "went on" <<< "$o" && echo "ok   a missing value stops" || { echo "FAIL missing value: $o"; bad=1; }
for u in 1234-ABCD:0 "1234-abcd:1" "x/;s/a/b/:1" ":1"; do o=$(Y700_LOCAL_ENV=/dev/null Y700_ESP_UUID=${u%:*} bash -c '. tools/local.sh; y700_esp loader/install.sh' 2>/dev/null); [ $? = "${u##*:}" ] || { echo "FAIL UUID ${u%:*}"; bad=1; }; done
Y700_LOCAL_ENV=/dev/null Y700_ESP_UUID=1234-ABCD bash -c '. tools/local.sh; y700_esp loader/install.sh; y700_esp loader/custom-run.cfg' | grep -q '@ESP_UUID@' && { echo "FAIL a placeholder is left"; bad=1; } || echo "ok   the card's UUID is filled in, and nothing but a UUID is taken"
[ $bad = 0 ] && echo "all passed"; exit $bad
