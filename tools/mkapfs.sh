#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# mkapfs.sh [ssh options] HOST: on a Mac, makes the 368 MiB APFS memory disk (the size of Apple's restore RAM disk) from the test program that
# tools/mkramdisk.sh built on the build host, and puts it there as out/apfs.img with its trust cache out/apfs.tc. Use: DISK=out/apfs tools/bundle.sh
# The volume is made by macOS itself, so nothing needs the third-party APFS writer for Linux. Run it again after a change of ramdisk/init.c.
set -euo pipefail; H=${!#}; O=("${@:1:$#-1}"); R=${Y700_REPO:-y700-macos/${Y700_AGENT:+agents/$Y700_AGENT/}repo}; W=$(mktemp -d)
attached() { hdiutil info | awk -v p="$W/d.dmg" '/^image-path/ { m = index($0, p) } m && /^\/dev/ && !x { print $1; x = 1 }'; }   # whatever attach itself reported
clean() { local d; d=$(attached) && { [ -z "$d" ] || hdiutil detach -quiet -force "$d"; } && d=$(attached) && [ -z "$d" ] && rm -r "${W:?}" || echo "perhaps still attached, not deleted: $W"; }; trap clean EXIT
lim() { perl -e 'alarm shift; exec @ARGV' "$@"; }              # hdiutil has hung before
mkdir -p "$W/mnt" "$W/in"; ssh ${O[@]+"${O[@]}"} "$H" "cd $R/out && tar -cf - root.macho root.tc" | tar -xf - -C "$W/in"
python3 -I - "$W/in" <<'P'   # the trust cache must hold this program's code hash: SHA-256 of its code directory
import hashlib, struct, sys
m = open(sys.argv[1] + '/root.macho', 'rb').read(); at = m.rindex(b'\xfa\xde\x0c\x02'); n = struct.unpack_from('>I', m, at + 4)[0]
if hashlib.sha256(m[at:at + n]).digest()[:20] not in open(sys.argv[1] + '/root.tc', 'rb').read(): sys.exit('the program and its trust cache do not belong together')
P
lim 60 hdiutil create -quiet -size 368m -fs APFS -volname Y700RAM -layout NONE -type UDIF -o "$W/d.dmg"
lim 60 hdiutil attach -nobrowse -noverify -mountpoint "$W/mnt" "$W/d.dmg" > /dev/null
mkdir "$W/mnt/"{bin,sbin,dev}; for f in bin/child sbin/launchd; do install -m 755 "$W/in/root.macho" "$W/mnt/$f"; done
python3 -I -c "import struct,sys; [sys.stdout.buffer.write(struct.pack('<Q', i) * 2048) for i in range(16384)]" > "$W/mnt/pattern"; sync   # 256 MiB, see ramdisk/init.c
lim 60 hdiutil detach -quiet "$(attached)"; [ -z "$(attached)" ]; [ "$(dd if="$W/d.dmg" bs=1 skip=32 count=4 2>/dev/null)" = NXSB ] || { echo "not a bare APFS container"; exit 1; }
mv "$W/d.dmg" "$W/in/apfs.img"; mv "$W/in/root.tc" "$W/in/apfs.tc"
COPYFILE_DISABLE=1 tar --no-xattrs --no-mac-metadata -C "$W/in" -czf - apfs.img apfs.tc | ssh ${O[@]+"${O[@]}"} "$H" "cd $R/out && rm -f apfs.img apfs.tc && mkdir -p apfs.part && tar -C apfs.part -xzf - && mv apfs.part/apfs.tc apfs.part/apfs.img . && rmdir apfs.part && ls -l apfs.img apfs.tc"
