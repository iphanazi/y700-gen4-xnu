#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# link-collection.sh [graphics]: on the build host, links the kernel with the software-only Apple kexts into out/kc.bin (tools/mkcollection.py), or with those that
# graphics needs as well into out/kc-graphics.bin; KC=out/kc-graphics.bin tools/bundle.sh ... then uses that one.
# Needs the reference's finished collection in $Y700_WORK/out/m0-erhai-2. KEEP overrides the kexts, LIST the file the result must match (data/collection*.txt);
# NATIVE names descriptions of our own drivers to link in, as paths in this repository (mkcollection.py --native).
# Stops when the result is not exactly that list, parts overlap or something in it points outside its place (tests/collection.py). Then out/kc*.new is
# left for a look, and the collection itself stays as it was.
set -eu; cd "$(dirname "$0")/.."; mkdir -p out; . tools/where.sh
case "${1:-}" in "") N=; G=;; graphics) N=-graphics
  G="com.apple.iokit.IOSurface com.apple.iokit.IOGraphicsFamily com.apple.iokit.IOAVFamily com.apple.iokit.IOMobileGraphicsFamily com.apple.iokit.IOHIDFamily com.apple.driver.AppleDiskImages2 com.apple.filesystems.lifs";;
  *) echo "nothing, or graphics"; exit 1;; esac
# OUT_NAME=NAME writes out/kc-NAME.bin instead (K1's desktop collection: tools/desktop/link.sh), so that a collection with other drivers never has
# the name of this one, not even for a moment. Letters and digits only; not the names of the two above.
if [ -n "${OUT_NAME:-}" ]; then [[ "$OUT_NAME" =~ ^[a-z][a-z0-9]{0,15}$ ]] && [ "$OUT_NAME" != graphics ] || { echo "OUT_NAME: lower-case letters and digits, not graphics"; exit 1; }; N=-$OUT_NAME; fi
[ -s "$K/builder/out/k27/kernel.macho" ] || { echo "no kernel in $K: run tools/build-kernel.sh first"; exit 1; }
IMG=$(python3 -c "import tomllib;print(tomllib.load(open('$P/pins/kernel-build.lock.toml','rb'))['container']['image'])")
docker run --rm --network none -u "$(id -u):$(id -g)" -e HOME=/tmp -e PYTHONDONTWRITEBYTECODE=1 -v "$B:/y:ro" -v "$PWD:/w" -w /w "$IMG" python3 tools/mkcollection.py --reference /y/${P#$B/} --build /y/out/m0-erhai-2 \
  --kernel /y/${K#$B/}/builder/out/k27/kernel.macho --output /w/out/kc$N.new ${NATIVE:+--native $NATIVE} --keep ${KEEP:-com.apple.kec.corecrypto com.apple.kec.pthread com.apple.security.AppleImage4 com.apple.driver.AppleMobileFileIntegrity com.apple.security.sandbox com.apple.security.quarantine com.apple.AppleSystemPolicy com.apple.filesystems.apfs com.apple.filesystems.hfs.kext com.apple.AppleFSCompression.AppleFSCompressionTypeZlib com.apple.AppleFSCompression.AppleFSCompressionTypeDataless com.apple.filesystems.tmpfs} $G
python3 -I tests/collection.py out/kc$N.new "${LIST:-data/collection$N.txt}"; mv out/kc$N.new out/kc$N.bin
