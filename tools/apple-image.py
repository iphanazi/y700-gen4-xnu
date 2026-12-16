#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""apple-image.py: what we do with Apple's restore RAM disk (the files stay outside the repository).

  unpack IM4P TRUSTCACHE PREFIX   Apple's two files -> PREFIX.img (bare APFS) and PREFIX.tc (the kernel's trust cache layout, one module)
  bash IMAGE DELTA                on a Mac: a copy of IMAGE whose only job at boot is bash; writes just the blocks that changed
  apply IMAGE DELTA PREFIX        the changed copy as PREFIX.img, with the trust cache beside IMAGE

The changed copy cannot run Apple's restore program, which erases disks: its launchd job becomes ours and the program itself is deleted."""
import hashlib, os, plistlib, shutil, struct, subprocess, sys, tempfile
from pathlib import Path
B = 4096
JOB, RESTORE = 'System/Library/LaunchDaemons/com.apple.restored_external.plist', 'usr/local/bin/restored_external'
# kernelmanagerd cannot make its temporary folder on a read-only disk and exits; its job asks launchd to panic when that happens again and again.
KMD = 'System/Library/LaunchDaemons/com.apple.kernelmanagerd.plist'
# Every line goes to the console and from there to the kernel log. ls, mount and sysctl show that bash can start other programs.
# 42 is computed, so the text of this script in a log is not mistaken for its output.
SCRIPT = '''echo "Y700 bash: $((6*7)) $BASH_VERSION"
echo "Y700-USER bash $BASH_VERSION pid $$ uid $UID"
echo "Y700-USER ls" $(/bin/ls /)
/sbin/mount | while read l; do echo "Y700-USER mount $l"; done
echo "Y700-USER cores $(/usr/sbin/sysctl -n hw.ncpu) active $(/usr/sbin/sysctl -n hw.activecpu)"
[ -e /usr/local/bin/restored_external ] && echo "Y700-USER BAD the restore program is there"
echo "Y700-USER end"'''

def die(s): sys.exit('apple-image: ' + s)
def sha(p):
    with open(p, 'rb') as f: return hashlib.file_digest(f, 'sha256').digest()

def payload(path):
    """The data of an IM4P file: a DER sequence of the strings IM4P, type and version, then the payload."""
    b = Path(path).read_bytes()
    def tlv(o):
        l = b[o + 1]; o += 2
        if l & 128: n = l & 127; l = int.from_bytes(b[o:o + n], 'big'); o += n
        return o, l
    o, l = tlv(0); end = o + l; out = []
    while o < end: p, n = tlv(o); out.append(b[p:p + n]); o = p + n
    if b[0] != 0x30 or end != len(b) or len(out) < 4 or out[0] != b'IM4P': die(f'{path} is not an IM4P file')
    return out[3]

def unpack(image, cache, prefix):
    d, t = payload(image), payload(cache); version, _, n = struct.unpack_from('<I16sI', t)
    if d[32:36] != b'NXSB' or len(d) % B: die('the payload is not a bare APFS container')
    if not n or (len(t) - 24) % n: die('trust cache of an unknown layout')
    Path(prefix + '.img').write_bytes(d); Path(prefix + '.tc').write_bytes(struct.pack('<II', 1, 8) + t)
    print(f'{prefix}.img {len(d)} bytes, {prefix}.tc version {version} with {n} programs')

def run(*a): return subprocess.run(a, check=True, timeout=90, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL).stdout

def bash(image, delta):
    with tempfile.TemporaryDirectory(dir=Path(delta).resolve().parent) as tmp:
        new, mnt = Path(tmp, 'new.dmg'), Path(tmp, 'mnt'); mnt.mkdir(); shutil.copyfile(image, new)
        run('hdiutil', 'attach', '-nobrowse', '-noverify', '-mountpoint', str(mnt), str(new))
        try:
            job = plistlib.loads((mnt / JOB).read_bytes())
            if job['ProgramArguments'] != ['/' + RESTORE]: die('the restore job is not the one we know')
            job = dict(Label='y700.bash', ProgramArguments=['/bin/bash', '-c', SCRIPT], RunAtLoad=True, StandardOutPath='/dev/console', StandardErrorPath='/dev/console')
            with open(mnt / JOB, 'r+b') as f: f.truncate(0); f.write(plistlib.dumps(job))      # in place, so the file still belongs to root: launchd asks for that
            (mnt / RESTORE).unlink(); (mnt / KMD).unlink(); (mnt / '.fseventsd').exists() and shutil.rmtree(mnt / '.fseventsd')
        finally: run('hdiutil', 'detach', '-force', str(mnt))
        n = 0
        with open(image, 'rb') as a, open(new, 'rb') as b, open(delta, 'wb') as out:
            if os.path.getsize(image) != os.path.getsize(new): die('the image changed its size')
            out.write(sha(image) + sha(new))
            while x := a.read(B):
                if (y := b.read(B)) != x: out.write(struct.pack('<Q', a.tell() - B) + y); n += 1
        print(f'{delta}: {n} blocks of {B} bytes changed')

def apply(image, delta, prefix):
    d = Path(delta).read_bytes(); out = prefix + '.img'
    if d[:32] != sha(image): die('the changes were made for another image')
    shutil.copyfile(image, out)
    with open(out, 'r+b') as f:
        for o in range(64, len(d), 8 + B): f.seek(struct.unpack_from('<Q', d, o)[0]); f.write(d[o + 8:o + 8 + B])
    if sha(out) != d[32:64]: os.unlink(out); die('the result is wrong')
    shutil.copyfile(image.removesuffix('.img') + '.tc', prefix + '.tc'); print(out, d[32:64].hex()[:12])

cmd = dict(unpack=(unpack, 3), bash=(bash, 2), apply=(apply, 3)).get(sys.argv[1] if len(sys.argv) > 1 else '')
if not cmd or len(sys.argv) != 2 + cmd[1]: sys.exit(__doc__)
cmd[0](*sys.argv[2:])
