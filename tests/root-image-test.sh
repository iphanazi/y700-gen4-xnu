#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# root-image-test.sh: host test of tools/desktop/assemble_root.py and tools/write_root.py --stand-in on small made-up volumes (no Apple files,
# no devices). Checks the SHNGROOT v1 layout against an independent reader, the holes, and that the stand-in mode reads only and refuses to write.
set -uo pipefail; cd "$(dirname "$0")/.."; R=$PWD
T=$(mktemp -d) && [ -d "$T" ] || exit 1; trap 'rm -rf "$T"' EXIT; pass=0; fail=0
ok() { echo "ok: $1"; pass=$((pass+1)); }; bad() { echo "FAIL: $1"; fail=$((fail+1)); }
py() { python3 -I "$@"; }
# volumes: OS = 8 MiB starting with NXSB at 32, then 8 MiB of zeros (to become a hole), then 4 MiB - 4 KiB random; SystemOS = 9 MiB + 4 KiB (not MiB aligned)
py - "$T" <<'P'
import os, sys, hashlib
t = sys.argv[1]; M = 1 << 20
def vol(name, body):
    head = bytearray(os.urandom(4096)); head[32:36] = b'NXSB'
    open(f'{t}/{name}', 'wb').write(bytes(head) + body)
vol('os.img', os.urandom(8 * M - 4096) + bytes(8 * M) + os.urandom(4 * M - 4096))
vol('sys.img', os.urandom(9 * M))
open(f'{t}/nonx.img', 'wb').write(bytes(M))
d = hashlib.sha256(open(f'{t}/os.img', 'rb').read()).hexdigest()
open(f'{t}/lock.toml', 'w').write(f'[[member]]\ncomponent = "OS"\nplain_sha256 = "{d}"\n[[member]]\ncomponent = "Other"\nplain_sha256 = "00"\n')
open(f'{t}/badlock.toml', 'w').write('[[member]]\ncomponent = "OS"\nplain_sha256 = "' + '0' * 64 + '"\n')
P
A=tools/desktop/assemble_root.py; W=tools/write_root.py
py $A --lock "$T/lock.toml" "$T/os.img" "$T/sys.img" "$T/out" > "$T/a.txt" 2>&1 && [ -s "$T/out/root.img" ] && [ -s "$T/out/root.json" ] && ok "assembles" || { bad "assembles"; cat "$T/a.txt"; }
# an independent reader of the result (offsets, sizes, block numbers, digests, manifest digest, holes, total size)
py - "$T" <<'P' && ok "layout matches A's rules" || bad "layout"
import sys, struct, hashlib, json, os
t = sys.argv[1]; M = 1 << 20; img = f'{t}/out/root.img'; b = open(img, 'rb').read(); h = b[:4096]
magic, ver, n, total = struct.unpack_from('<8sIIQ', h, 0)
assert (magic, ver, n, total) == (b'SHNGROOT', 1, 2, len(b)), (magic, ver, n, total, len(b))
assert hashlib.sha256(h[:4064]).digest() == h[4064:]
want = [('OS', M, os.path.getsize(f'{t}/os.img'), f'{t}/os.img'), ('SystemOS', None, os.path.getsize(f'{t}/sys.img'), f'{t}/sys.img')]
cur = M
for i, (name, _, size, src) in enumerate(want):
    nm, off, sz, bs, unit, dg = struct.unpack_from('<32sQQII32s', h, 24 + 128 * i)
    assert nm.rstrip(b'\0').decode() == name and off == cur and sz == size and (bs, unit) == (512, 1), (nm, off, sz, bs, unit)
    data = open(src, 'rb').read(); assert b[off:off + sz] == data and hashlib.sha256(data).digest() == dg
    cur += (sz + M - 1) // M * M
assert cur == total and total % M == 0 and b[4096:M] == bytes(M - 4096)
assert h[24 + 128 * 2:4064] == bytes(4064 - 24 - 256)
j = json.load(open(f'{t}/out/root.json'))
assert j['image_bytes'] == total and j['image_sha256'] == hashlib.sha256(b).hexdigest() and j['manifest_sha256'] == hashlib.sha256(h).hexdigest()
assert os.stat(img).st_blocks * 512 < total - 8 * M + M, 'the zero 8 MiB piece should be a hole'
assert oct(os.stat(img).st_mode & 0o777) == '0o600'
P
py $A --lock "$T/lock.toml" "$T/os.img" "$T/sys.img" "$T/out" > /dev/null 2>&1 && bad "refuses an existing root.img" || ok "refuses an existing root.img"
py $A --lock "$T/badlock.toml" "$T/os.img" "$T/sys.img" "$T/o2" > /dev/null 2>&1 && bad "refuses an OS digest other than the pin" || ok "refuses an OS digest other than the pin"
py $A --lock "$T/lock.toml" "$T/os.img" "$T/nonx.img" "$T/o3" > /dev/null 2>&1 && bad "refuses a volume without APFS" || ok "refuses a volume without APFS"
[ ! -e "$T/o2/root.img" ] && [ ! -e "$T/o3/root.img" ] && [ -z "$(ls -A "$T/o2")" ] && [ -z "$(ls -A "$T/o3")" ] && ok "a refusal leaves nothing behind" || bad "a refusal leaves nothing behind"
SHA=$(sha256sum "$T/out/root.img" | cut -d' ' -f1); BL=16384      # a 64 MiB stand-in
G=(--disk-guid 11111111-2222-3333-4444-555555555555 --part-guid 66666666-7777-8888-9999-aaaaaaaaaaaa --first-lba 10168320 --blocks $BL)
truncate -s $((BL * 4096)) "$T/stand.img"
w() { py $W "$T/out/root.img" "$@"; }
out=$(w "$T/stand.img" "$SHA" "${G[@]}" --stand-in 2>&1) && grep -q '^dry run: every check passed.*Stand-in rehearsal: nothing is ever written' <<<"$out" && ! grep -q 'Add --yes-write' <<<"$out" && grep -q '^STAND-IN' <<<"$out" && ok "stand-in dry run passes" || { bad "stand-in dry run"; echo "$out"; }
out=$(w "$T/stand.img" "$SHA" "${G[@]}" --stand-in --verify-only 2>&1) && bad "empty stand-in must not verify" || { grep -q 'DIFFERENT$' <<<"$out" && ok "empty stand-in: DIFFERENT" || { bad "empty stand-in output"; echo "$out"; }; }
[ "$(sha256sum < "$T/stand.img")" = "$(head -c $((BL * 4096)) /dev/zero | sha256sum)" ] && ok "dry run and verify wrote nothing" || bad "the stand-in changed"
dd if="$T/out/root.img" of="$T/stand.img" conv=notrunc,sparse bs=1M status=none
out=$(w "$T/stand.img" "$SHA" "${G[@]}" --stand-in --verify-only 2>&1) && grep -q 'MATCH$' <<<"$out" && ok "stand-in holding the image: MATCH" || { bad "stand-in MATCH"; echo "$out"; }
py - "$T/stand.img" $((1048576 + 4096 + 5)) <<'P'
import sys; f = open(sys.argv[1], 'r+b'); f.seek(int(sys.argv[2])); b = f.read(1)[0]; f.seek(int(sys.argv[2])); f.write(bytes([b ^ 1]))   # always a change
P
out=$(w "$T/stand.img" "$SHA" "${G[@]}" --stand-in --verify-only 2>&1); rc=$?
[ $rc = 1 ] && grep -q 'DIFFERENT$' <<<"$out" && ok "a changed byte: DIFFERENT" || { bad "a changed byte (rc $rc)"; echo "$out"; }
before=$(sha256sum < "$T/stand.img")
w "$T/stand.img" "$SHA" "${G[@]}" --stand-in --yes-write > /dev/null 2>&1; rc=$?
[ $rc = 2 ] && [ "$(sha256sum < "$T/stand.img")" = "$before" ] && ok "--stand-in --yes-write refused, nothing written" || bad "--stand-in --yes-write (rc $rc)"
out=$(w /dev/null "$SHA" "${G[@]}" --stand-in 2>&1) && bad "a device as stand-in" || { grep -q 'needs a regular file, never a device' <<<"$out" && ok "refuses a device as stand-in (the type check, before the size)" || { bad "device refusal text"; echo "$out"; }; }
truncate -s $((BL * 4096 + 4096)) "$T/big.img"
out=$(w "$T/big.img" "$SHA" "${G[@]}" --stand-in 2>&1) && bad "a stand-in of the wrong size" || { grep -q 'stand-in is .* bytes, expected' <<<"$out" && ok "refuses a stand-in of the wrong size" || { bad "size refusal text"; echo "$out"; }; }
w "$T/stand.img" "$(printf '%064d' 0)" "${G[@]}" --stand-in > /dev/null 2>&1 && bad "wrong digest" || ok "dry run refuses a wrong digest"
out=$(w "$T/stand.img" "$SHA" "${G[@]}" 2>&1) && bad "a regular file without --stand-in" || { grep -q 'target must be a block partition' <<<"$out" && ok "without --stand-in a file is refused" || { bad "refusal text"; echo "$out"; }; }
truncate -s 8192 "$T/tiny.img"; py - "$T/tiny.img" <<'P'
import sys; open(sys.argv[1], 'r+b').write(b'NOTROOT!')
P
TS=$(sha256sum "$T/tiny.img" | cut -d' ' -f1)
out=$(py $W "$T/tiny.img" "$T/stand.img" "$TS" "${G[@]}" --stand-in 2>&1) && bad "an image without SHNGROOT" || { grep -q 'missing SHNGROOT v1 manifest' <<<"$out" && ok "refuses an image without SHNGROOT (its own digest given)" || { bad "manifest refusal text"; echo "$out"; }; }
# install() itself refuses --stand-in with --yes-write, not only the argument parser
before=$(sha256sum < "$T/stand.img")
out=$(py - "$R/tools" "$T/out/root.img" "$T/stand.img" "$SHA" <<'P' 2>&1
import sys, types, runpy
from pathlib import Path
m = runpy.run_path(sys.argv[1] + '/write_root.py')
want = types.SimpleNamespace(stand_in=True, yes_write=True, verify_only=False, blocks=16384, partition=Path(sys.argv[3]),
                             disk_guid='x', part_guid='y', first_lba=10168320)
try:
    m['install'](Path(sys.argv[2]), Path(sys.argv[3]), sys.argv[4], want); print('INSTALL RETURNED')
except ValueError as e:
    print('refused:', e)
P
)
grep -q '^refused: --stand-in never writes' <<<"$out" && [ "$(sha256sum < "$T/stand.img")" = "$before" ] && ok "install() refuses --stand-in with --yes-write, nothing written" || { bad "install() stand-in write"; echo "$out"; }
echo "root-image-test: $pass passed, $fail failed"; [ $fail = 0 ]
