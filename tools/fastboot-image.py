#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""The `fastboot boot` image for the Y700 (docs/fastboot.md), on the build host or in the container.
  image   : out/fastboot/loader.bin + BOOT.BIN (tools/bundle.sh, unchanged) -> a Linux arm64 Image: the loader, a header page, BOOT.BIN without its zero pages
  bootimg : that Image -> an Android boot image, header version 4, no ramdisk, no AVB footer
  check   : parses a boot image (or a bare Image), checks every field the loader and ABL rely on; can write the kernel out and compare the payload with BOOT.BIN
  log     : prints the loader's text from the log page of a retained.bin (or an emulator dump of the 8 MiB log area)
  pad     : ABL size test only (task M1, docs/gpu-userland.md 6): a tested boot image's Image with zero bytes appended up to --to-mib, its
            image_size raised to match; the payload (header page and BOOT.BIN data) stays byte for byte, the loader ignores what follows it
Boot image layout: tb322fc-unixnu-macos@8341b1c:tools/ci_firmware.py relabel_v4 (mkbootimg v3, relabelled v4: header 1584 bytes, page 4096, no ramdisk) and
UNIXNU_elden_TAY@fdd0265:docs/MACOS-RECOVERY-BRINGUP.md (this tablet's ABL boots a raw, not gzip, 94 MiB kernel from v4 with an empty ramdisk; a gzip one that
expanded to 228 MiB went back to fastboot). The header is written directly, as onepluspad-2pro-macos@403128f:tools/boot-build-diagnostics.py write_v2 does."""
import argparse, struct, sys, zlib
from pathlib import Path

PAGE = 4096
PAY = struct.Struct('<8sIIQQQIIQQIIII')            # loader/fastboot.c PAY
assert PAY.size == 80
# The screen as tools/mkadt.py has it for the Y700 (fb = 0xfc800000, 0x2b00000, 1904, 3040: what the UEFI loader logged on the tablet). The emulator has no
# screen without firmware: 1280x800 in plain RAM below its log area, which nobody looks at (XNU needs a screen, loader/fastboot.c).
SCREEN = {'y700': (0xfc800000, 0x2b00000, 1904, 3040, 1904 * 4), 'qemu': (0x7e000000, 0x400000, 1280, 800, 1280 * 4)}
LIMIT = 94 << 20                                   # the largest raw kernel this tablet's ABL is known to have started (TAY, above)
LOG_PAGE, TEXT = 0x7ff000, 0x100                   # loader/run.c KEEP page; loader/fastboot.c TEXT_OFF

def up(n, a=PAGE): return (n + a - 1) // a * a

def image(a):
    loader, bundle = a.loader.read_bytes(), a.bundle.read_bytes()
    if len(loader) % PAGE or loader[56:60] != b'ARM\x64' or struct.unpack_from('<Q', loader, 16)[0] != 0: sys.exit('loader.bin is not the fastboot loader')
    k, t, sd, tr = struct.unpack_from('<4I', bundle); assert 1040 + k + t + sd + tr == len(bundle), 'BOOT.BIN sizes'
    npages = up(len(bundle)) // PAGE
    if a.raw:
        data = bundle + bytes(-len(bundle) % 8); fmt, nstored = 0, 0
    else:
        pages = [bundle[i:i + PAGE].ljust(PAGE, b'\0') for i in range(0, len(bundle), PAGE)]
        bits = bytearray(up((npages + 7) // 8)); keep = []
        for i, p in enumerate(pages):
            if p.count(0) != PAGE: bits[i >> 3] |= 1 << (i & 7); keep.append(p)
        data = bytes(bits) + b''.join(keep); fmt, nstored = 1, len(keep)
    fields = (b'Y7FBPAY1', fmt, PAGE, len(bundle), len(data), nstored, zlib.crc32(data), npages, *(a.screen or SCREEN[a.target]))
    head = PAY.pack(*fields, zlib.crc32(PAY.pack(*fields, 0))).ljust(PAGE, b'\0')   # the header under a CRC of its own (hcrc)
    out = bytearray(loader + head + data); out += bytes(-len(out) % PAGE)
    struct.pack_into('<QQ', out, 8, a.text_offset, len(out))     # text offset, image size
    if len(out) > a.limit_mib << 20: sys.exit(f'{len(out)} bytes: more than the {a.limit_mib} MiB this tablet is known to start')
    a.output.write_bytes(out)
    print(f'{a.output}: {len(out)} bytes (loader {len(loader)}, BOOT.BIN {len(bundle)}, {"whole" if a.raw else f"{nstored} of {npages} pages kept"})')

def bootimg(a):
    kernel = a.kernel.read_bytes()
    if kernel[56:60] != b'ARM\x64': sys.exit('not an arm64 Image')
    hdr = bytearray(PAGE)
    # boot_img_hdr_v4: magic, kernel_size, ramdisk_size, os_version, header_size, reserved[4], header_version, cmdline[1536], signature_size
    struct.pack_into('<8sIIII4II', hdr, 0, b'ANDROID!', len(kernel), 0, a.os_version, 1584, 0, 0, 0, 0, 4)
    struct.pack_into('<I', hdr, 1580, 0)
    out = bytes(hdr) + kernel + bytes(-len(kernel) % PAGE)
    a.output.write_bytes(out); print(f'{a.output}: {len(out)} bytes, Android boot image v4, kernel {len(kernel)}')

def pad(a):
    # ABL size test only: nothing but zero bytes after the payload and the arm64 header's image_size; check() below accepts the result
    # (it asserts that everything after the payload is zero and that image_size is the file's length).
    b = a.file.read_bytes()
    k = b[PAGE:PAGE + struct.unpack_from('<I', b, 8)[0]] if b[:8] == b'ANDROID!' else b
    if k[56:60] != b'ARM\x64' or struct.unpack_from('<Q', k, 16)[0] != len(k) or len(k) % PAGE: sys.exit('not a fastboot-image.py Image')
    want = a.to_mib << 20
    if want <= len(k): sys.exit(f'{len(k)} bytes already: nothing to pad to {a.to_mib} MiB')
    if want > a.limit_mib << 20: sys.exit(f'{a.to_mib} MiB is more than --limit-mib {a.limit_mib}')
    out = bytearray(k) + bytes(want - len(k)); struct.pack_into('<Q', out, 16, len(out))
    a.output.write_bytes(out); print(f'{a.output}: {len(out)} bytes ({len(k)} from {a.file}, then {want - len(k)} zero bytes)')

def check(a):
    b = a.file.read_bytes(); say = lambda *x: print(' ', *x)
    if b[:8] == b'ANDROID!':
        ks, rs, osv, hs = struct.unpack_from('<IIII', b, 8); ver = struct.unpack_from('<I', b, 40)[0]; sig = struct.unpack_from('<I', b, 1580)[0]
        cmd = b[44:44 + 1536].split(b'\0')[0]
        say(f'boot image: header v{ver}, header size {hs}, kernel {ks}, ramdisk {rs}, os_version {osv:#x}, signature {sig}, cmdline {cmd!r}')
        assert ver == 4 and hs == 1584 and rs == 0 and sig == 0 and not cmd, 'expected v4, 1584-byte header, no ramdisk, no signature, empty cmdline'
        assert not any(b[1584:PAGE]), 'header page not zero after the header'
        assert len(b) == PAGE + up(ks), f'file is {len(b)} bytes, header says {PAGE + up(ks)}'
        assert b'AVBf' not in b[-64:] and b'AVB0' not in b[-PAGE:], 'AVB footer present'
        k = b[PAGE:PAGE + ks]; assert not any(b[PAGE + ks:]), 'padding after the kernel is not zero'
    else: k = b
    code, to, isz, flags = struct.unpack_from('<IIQQQ', k, 0)[0], *struct.unpack_from('<QQQ', k, 8)
    say(f'arm64 Image: text_offset {to:#x}, image_size {isz} ({isz / 2**20:.1f} MiB), flags {flags:#x}, magic {k[56:60]!r}, first instruction {code:#010x}')
    assert k[56:60] == b'ARM\x64' and code >> 26 == 5 and flags == 0xa and isz == len(k) and isz % PAGE == 0, 'arm64 Image header'
    po = next(i for i in range(0, len(k), PAGE) if k[i:i + 8] == b'Y7FBPAY1')
    magic, fmt, page, size, dlen, nstored, crc, npages, fb, fbs, w, h, row, hcrc = PAY.unpack_from(k, po)
    assert zlib.crc32(k[po:po + PAY.size - 4] + bytes(4)) == hcrc, 'payload header CRC'
    data = k[po + PAGE:po + PAGE + dlen]
    say(f'payload at {po:#x}: format {"zero pages left out" if fmt else "whole"}, BOOT.BIN {size} bytes, data {dlen}, crc {crc:#010x}, screen {fb:#x}+{fbs:#x} {w}x{h} row {row}')
    assert page == PAGE and len(data) == dlen and zlib.crc32(data) == crc and not any(k[po + PAGE + dlen:]), 'payload'
    if fmt:
        bits = data[:up((npages + 7) // 8)]; pages = data[len(bits):]; got = bytearray(); j = 0
        assert npages == up(size) // PAGE and len(pages) == nstored * PAGE and sum(bin(x).count('1') for x in bits) == nstored, 'page table'
        for i in range(npages):
            if bits[i >> 3] >> (i & 7) & 1: got += pages[j * PAGE:(j + 1) * PAGE]; j += 1
            else: got += bytes(PAGE)
        got = bytes(got[:size])
    else: got = data[:size]
    kk, t, sd, tr = struct.unpack_from('<4I', got); cmd = got[16:1040].split(b'\0')[0].decode()
    say(f'BOOT.BIN: kernel {kk}, tree {t}, memory disk {sd}, trust cache {tr}; boot arguments: {cmd}')
    assert 1040 + kk + t + sd + tr == size
    if a.bundle: assert got == a.bundle.read_bytes(), 'payload differs from BOOT.BIN'; say(f'payload is {a.bundle} byte for byte')
    if a.kernel_out: a.kernel_out.write_bytes(k); say(f'kernel written to {a.kernel_out}')
    print('OK')

def log(a):
    b = a.file.read_bytes(); p = LOG_PAGE if len(b) >= LOG_PAGE + PAGE else sys.exit('not the 8 MiB log area')
    magic, beat = struct.unpack_from('<QQ', b, p); t = b[p + TEXT:p + TEXT + 16]
    print(f'log page: magic {magic.to_bytes(8, "little")!r}, beat {beat}')
    if t[:8] != b'Y7FBLOG1': print('no loader text (not started by the fastboot loader, or the text decayed)'); return
    n = struct.unpack_from('<I', t, 8)[0]; print(b[p + TEXT + 16:p + TEXT + 16 + min(n, 0x6f0)].decode('ascii', 'replace'), end='')

p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter); sp = p.add_subparsers(dest='cmd', required=True)
q = sp.add_parser('image'); q.add_argument('--loader', type=Path, required=True); q.add_argument('--bundle', type=Path, required=True)
q.add_argument('--target', choices=SCREEN, required=True); q.add_argument('--raw', action='store_true', help='keep the zero pages')
q.add_argument('--text-offset', type=lambda v: int(v, 0), default=0, help='emulator tests only: where -kernel puts the image')
q.add_argument('--screen', type=lambda v: tuple(int(x, 0) for x in v.split(',')), help='BASE,SIZE,WIDTH,HEIGHT,ROW instead of the target\'s')
q.add_argument('--limit-mib', type=int, default=LIMIT >> 20); q.add_argument('-o', '--output', type=Path, required=True)
q = sp.add_parser('bootimg'); q.add_argument('--kernel', type=Path, required=True); q.add_argument('--os-version', type=lambda v: int(v, 0), default=0)
q.add_argument('-o', '--output', type=Path, required=True)
q = sp.add_parser('check'); q.add_argument('file', type=Path); q.add_argument('--bundle', type=Path); q.add_argument('--kernel-out', type=Path)
q = sp.add_parser('log'); q.add_argument('file', type=Path)
q = sp.add_parser('pad'); q.add_argument('file', type=Path, help='a tested boot.img or Image'); q.add_argument('--to-mib', type=int, required=True)
q.add_argument('--limit-mib', type=int, default=LIMIT >> 20, help='raise it for the size test only'); q.add_argument('-o', '--output', type=Path, required=True)
a = p.parse_args(); {'image': image, 'bootimg': bootimg, 'check': check, 'log': log, 'pad': pad}[a.cmd](a)
