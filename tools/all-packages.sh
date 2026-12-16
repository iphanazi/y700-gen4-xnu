#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# all-packages.sh: on the build host, makes the packages for the tablet. In an agent's copy (agents/NAME/repo) they go to agents/NAME/pkg and only
# there, otherwise to $Y700_WORK/pkg. Trust only the last line, REAL_EXIT.
#   all-packages.sh                     runs every test of the real kernel (out/kc.bin) in the emulator and, only if all pass, makes the seven packages
#                                       of the first day. About 20 minutes. Start it detached: setsid nohup tools/all-packages.sh > ../all-packages.log 2>&1 &
#   all-packages.sh NAME DISK "ARGS"    one package from DISK (as for tools/bundle.sh: out/root, /y/inputs/..., or - for none) and extra boot arguments. Of
#                                       piano-reset-after=300 here replaces bundle.sh's 60 (W3: bundle.sh adds 60 only when ARGS have none).
#                                       tools/on-tablet.sh judges it by the part of NAME before the first "-": speed, shell, bars or frame.
#                                       WANT='text' (grep -E) also boots the emulator's bundle for SECS seconds (110) and makes no package unless its log
#                                       has the text. MEM= sets the emulator's memory. KC= and bundle.sh's other switches are passed on.
#                                       With KC=out/kc-graphics.bin also LIST=, the list that collection must match: out/drivers/collection.txt.
#   all-packages.sh parts BOOT.BIN...   prints what is in a bundle, for example in one that another test has booted: compare it with parts.txt.
# Each package has parts.txt: SHA-256 of the kernel collection, disk, trust cache and device tree, and the boot arguments. A package made from a DISK
# also lists the emulator's bundle and every difference between the two; there is no package unless kernel, disk and trust cache are the same bytes.
cd "$(dirname "$0")/.." || exit 1
parts() { python3 -I - "$@" <<'P'
import hashlib, struct, sys
def read(f):                                              # loader/xnu.h BUNDLE: four sizes, boot arguments, then the parts
    b = open(f, 'rb').read(); n = struct.unpack_from('<4I', b); at = 1040; p = {}
    if at + sum(n) != len(b): sys.exit(f'{f}: not a bundle of the kind this script knows')
    for k, l in zip(('kernel collection', 'device tree', 'disk', 'trust cache'), n): p[k] = memoryview(b)[at:at + l]; at += l
    return p, b[16:1040].split(b'\0')[0].decode()
def show(f):
    p, args = read(f)
    for k, v in p.items(): print(f'{k:17} {hashlib.sha256(v).hexdigest() if v else "none":64} {len(v)} bytes')
    print('arguments        ', args); return p, args
def flat(t):                                              # Apple device tree -> {node path and property: value}
    r = {}
    def node(o, path):
        n, k = struct.unpack_from('<II', t, o); o += 8; v = {}
        for _ in range(n): key, l = struct.unpack_from('<32sI', t, o); l &= 0x7fffffff; v[key.split(b'\0')[0].decode()] = bytes(t[o+36:o+36+l]); o += 36 + (l + 3 & ~3)
        path += '/' + v.get('name', b'?').split(b'\0')[0].decode()
        while path + ' ' in r: path += "'"                # a second node of the same name
        r[path + ' '] = b''; r.update({f'{path} {a}': b for a, b in v.items()})
        for _ in range(k): o = node(o, path)
        return o
    assert node(0, '') == len(t); return r
if sys.argv[1] != 'compare':
    for f in sys.argv[1:]: print(f'bundle {f}'); show(f)
    sys.exit()
print('bundle for the tablet'); y, ya = show(sys.argv[2]); print('bundle for the emulator'); q, qa = show(sys.argv[3])
bad = [k for k in y if k != 'device tree' and y[k] != q[k]]
print('the same in both  ' + ', '.join(k for k in y if y[k] == q[k])); ya, qa = ya.split(), qa.split()
print('arguments only for the tablet:  ', *[a for a in ya if a not in qa]); print('arguments only for the emulator:', *[a for a in qa if a not in ya])
a, b = flat(y['device tree']), flat(q['device tree']); s = lambda v: 'absent' if v is None else f'{len(v)} bytes {v[:24].hex()}' + ('...' if len(v) > 24 else '')
d = [k for k in sorted(set(a) | set(b)) if a.get(k) != b.get(k)]; print(f'device tree: {len(d)} of {len(a)} properties differ (tablet | emulator)')
for k in d: print(f'  {k}: {s(a.get(k))} | {s(b.get(k))}')
if bad: sys.exit('refused, the tablet would not get what the emulator gets: ' + ', '.join(bad))
P
}
[ "${1:-}" != parts ] || { shift; parts "$@"; exit; }
B=${Y700_WORK:-$HOME/y700-macos}; B=$(cd "$B" && pwd -P) || exit 1; H=$(pwd -P)          # the same rule as tools/where.sh, which would also wait for a running build
case "$H" in "$B"/agents/*/repo) O=$(dirname "$H")/pkg;; "$B"/agents/*) echo "not an agent's repo/: $H"; exit 1;; *) O=$B/pkg;; esac
# The earlier package of that name stays until the new one is complete. $2: text for parts.txt instead of the bundle's own parts.
mk() { n=$1; N=$O/$n.new; rm -rf "$N"; mkdir -p "$O"; loader/package.sh "$N" out/BOOT-y700.BIN >/dev/null && { [ -n "${2:-}" ] && cp "$2" "$N/parts.txt" || parts out/BOOT-y700.BIN > "$N/parts.txt"; } &&
  (cd "$N" && sha256sum parts.txt >> SHA256SUMS && sha256sum --quiet -c SHA256SUMS) && rm -rf "${O:?}/$n" && mv "$N" "$O/$n" && echo "$n: $(sha256sum < "$O/$n/BOOT.BIN" | cut -c1-12)"; }
seven() { python3 -I tests/collection.py out/kc.bin && echo "tested: $(sha256sum out/kc.bin | cut -c1-12) kc.bin" && tests/smp.sh 1 && tests/stop.sh && tests/disk.sh 1 || return 1
  for m in hang panic; do tools/bundle.sh y700 "reset-test=$m" >/dev/null && mk $m || return 1; done
  export DISK=out/root; tools/bundle.sh y700 >/dev/null && mk disk || return 1
  for s in cores2:0x3 cores3:0x43 cores6:0x3f cores8:0xff; do tools/bundle.sh y700 "sheng-smp=1 smp-mask=${s#*:}" >/dev/null && mk ${s%:*} || return 1; done; }
# Apple's recovery disks have programs that erase disks, so no driver that reaches a real one may be there. These are the modules known to have none;
# any other module with code is refused until somebody has looked at what it drives and added it here. Never to be added: com.unixnu.driver.NativeUfs and
# everything of USB, SCSI, NVMe and SD cards. NativeRamBlock is left out because it can write through NativeUfs when that is there too.
NODISK="com.apple.kernel com.apple.kec.corecrypto com.apple.kec.pthread com.apple.kec.Libm com.apple.kext.AppleMatch com.apple.kext.CoreTrust com.apple.security.AppleImage4 com.apple.security.Image4
com.apple.security.quarantine com.apple.security.sandbox com.apple.AppleSystemPolicy com.apple.driver.AppleMobileFileIntegrity com.apple.driver.AppleEffaceableStorage com.apple.iokit.CoreAnalyticsFamily
com.apple.iokit.IOCryptoAcceleratorFamily com.apple.iokit.IOStorageFamily com.apple.AppleFSCompression.AppleFSCompressionTypeDataless com.apple.AppleFSCompression.AppleFSCompressionTypeZlib
com.apple.filesystems.apfs com.apple.filesystems.hfs.kext com.apple.filesystems.tmpfs com.apple.filesystems.lifs com.apple.driver.AppleDiskImages2
com.apple.iokit.IOSurface com.apple.iokit.IOGraphicsFamily com.apple.iokit.IOMobileGraphicsFamily com.apple.iokit.IOAVFamily com.apple.iokit.IOHIDFamily com.apple.iokit.IOReportFamily com.apple.iokit.IOPCIFamily
com.apple.iokit.IOAudio2Family com.apple.iokit.IOCECFamily com.apple.iokit.IOHDCPFamily com.apple.driver.IODARTFamily com.apple.driver.AppleM2ScalerCSCDriver
com.unixnu.driver.ARMPlatformStandIn com.unixnu.driver.NativeGopDisplay com.unixnu.driver.NativeSoftGpu
com.apple.iokit.IONetworkingFamily com.y700.driver.Y700NullEthernet com.y700.driver.Y700SoftwareAES com.y700.driver.Y700KeyStore com.y700.driver.Y700Touch
com.unixnu.driver.Y700Usb"
# K4: modules that reach a real disk but are allowed with our own memory disk, checked on the disk and trust cache really in the bundle: byte for
# byte what tools/mkramdisk.py makes from out/init.elf (tools/ufs/owndisk.py); and with no disk. Never with any other disk.
OWNDISK="com.y700.driver.Y700Ufs"
ours() { python3 -I tools/ufs/owndisk.py bundle out/BOOT-y700.BIN; }
nodisk() { python3 -I tests/collection.py out/pkg.kc - > out/pkg.list || { echo "refused, parts of the kernel collection overlap"; return 1; }
  x=$(grep -v "(no code)" out/pkg.list | cut -d' ' -f1 | grep -vxF "$(tr -s ' ' '\n' <<< "$NODISK")"); grep -q "^com.apple.kernel " out/pkg.list || { echo "refused, the kernel collection cannot be read"; return 1; }
  if grep -qxF "$OWNDISK" <<< "$x"; then if ours; then x=$(grep -vxF "$OWNDISK" <<< "$x"); else echo "refused: $OWNDISK may only boot with our own disk out/root or none, not $disk"; fi; fi
  [ -z "$x" ] || { echo "refused: with a disk that may have Apple's programs, these modules are not known to leave real disks alone (NODISK in tools/all-packages.sh):"; echo "$x"; return 1; }; }
one() { n=$1 disk=$2 args=${3:-}; [ "$disk" != - ] || disk=; W=out/pkg.txt
  case "$n" in ""|*[!a-z0-9-]*|-*) echo "a name has only a-z, 0-9 and -"; return 1;; hang|panic|disk|cores[0-9]*) echo "$n is one of the seven packages, take another name"; return 1;; esac
  case "$disk" in /y/*) f=$B/${disk#/y/};; *) f=$disk;; esac                    # the containers see the work folder as /y
  [ -z "$disk" ] || [ -s "$f.tc" ] || { echo "no disk with a trust cache: $f"; return 1; }
  img=; for e in hfs img; do [ -z "$disk" ] || [ ! -s "$f.$e" ] || img=$f.$e; done
  tests/run-in-container.sh bash loader/build.sh >/dev/null && DISK=$disk tools/bundle.sh y700 "$args" >/dev/null || { echo "no bundle for the tablet"; return 1; }
  parts out/BOOT-y700.BIN > $W || return 1; k=$(awk '/^kernel collection/ { print $4 }' $W); tail -c +1041 out/BOOT-y700.BIN | head -c "$k" > out/pkg.kc   # what is really in the bundle
  python3 -I tests/collection.py out/pkg.kc ${LIST:+"$LIST"} || return 1
  # For every disk, also our own: which programs are in an image cannot be told from its trust cache.
  whose="no module that reaches a real disk"; [ -z "$disk" ] || nodisk || return 1
  ! grep -qaF "$OWNDISK" out/pkg.kc || whose="of the modules that reach a real disk only $OWNDISK, read-only, allowed with our own out/root or none"
  DISK=$disk tools/bundle.sh qemu "$args" >/dev/null || { echo "no bundle for the emulator"; return 1; }
  { echo "package $n, made $(date -u +%Y-%m-%dT%H:%MZ), disk: ${disk:-none} ($whose)"; parts compare out/BOOT-y700.BIN out/BOOT-qemu.BIN; } > $W || { tail -3 $W; return 1; }
  if [ -n "${WANT:-}" ]; then
    big=; [ -z "$img" ] || [ "$(stat -Lc %s "$img")" -le 67108864 ] || big=6144; smp=; case " $args " in *" sheng-smp=1 "*) smp="-smp 8";; esac
    rm -f out/klog.txt; tests/run-in-container.sh env MEM="${MEM:-${big:-2048}}" X="$smp" bash tests/live-log.sh "${SECS:-110}" >/dev/null 2>&1; mkdir -p "$O"; cp out/klog.txt "$O/$n.emulator.txt" || return 1
    if ! grep -qaE -- "$WANT" out/klog.txt || grep -qa "panic(" out/klog.txt; then echo "no package: the emulator's log has no '$WANT', or a panic ($O/$n.emulator.txt)"; tail -15 out/klog.txt; return 1; fi
    echo "in the emulator: exactly this bundle booted for ${SECS:-110} s${smp:+, 8 cores}, its log has: $(grep -aE -- "$WANT" out/klog.txt | head -1)" >> $W
  else echo "in the emulator: NOT booted by this script; compare with 'tools/all-packages.sh parts' of the bundle that was tested" >> $W; fi
  mk "$n" $W || return 1
  for h in "$img" "${disk:+$f.tc}"; do [ -z "$h" ] || { s=$(sha256sum < "$h" | cut -c1-64); grep -q "$s" "$O/$n/parts.txt" "$O/$n/SHA256SUMS"; } ||   # in BOOT.BIN or as a file of its own
    { rm -rf "${O:?}/$n"; echo "refused, the package does not have $h"; return 1; }; done
  cat "$O/$n/parts.txt"; echo "package: $O/$n"; }
if [ $# = 0 ]; then seven; elif [ $# = 2 ] || [ $# = 3 ]; then one "$@"; else sed -n '3,15p' "$0"; false; fi; rc=$?; echo "REAL_EXIT=$rc"; exit $rc
