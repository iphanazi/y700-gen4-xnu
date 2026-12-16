#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Task G1 (docs/gpu-g1.md section 1): check a folder of Adreno 830 firmware before it is embedded. Read only.

  fwcheck.py DIR [DIR ...]   the four files, from the first folder that has each one:
                             gen80000_gmu.bin, gen80000_sqe.fw, gen80000_aqe.fw, and the ZAP as gen80000_zap.mbn,
                             sm8750/LENOVO/elden/gen80000_zap.mbn or sm8750/gen80000_zap.mbn
  fwcheck.py --selftest      the parsers against made-up images (no vendor bytes anywhere)

For each file: size, SHA-256, which known build it is (data/gpu-firmware-pins.json), and the checks reference A's driver makes
before it uses the file, done here the same way:
  - GMU: blocks of {addr, size, type, value} + data, metadata first, data only in ITCM/DTCM/cache/uncached GMU ranges, TCM
    blocks 4-byte aligned (onepluspad-2pro-macos@403128f drivers/soc/gpu/PianoA830/adreno830/A830GmuFirmware.cpp:57-99);
  - SQE/AQE: the file less its first 4 bytes is what the CP gets; it must fit its buffer (0x1C000 / 0x7000) and, for the driver
    as it is, be exactly 0x1B510 / 0x62F8 bytes (A830Regs.h:932-936, 1560-1561; A830Cp.cpp:368-378);
  - ZAP: an ELF32 MDT image as A830Zap::parseMdt takes it: first header not PT_LOAD, a hash segment, metadata (header part +
    hash) at most 4 KiB, exactly one loadable segment, page-aligned, the span at most the 0x2000-byte region (A830Zap.cpp:56-112).
    The signer is guessed from the certificate strings (printed); TrustZone decides, not this tool.
Exit 0 only when all four files are found, parse, and are the builds data/gpu-firmware-pins.json names under "use"."""
import hashlib, json, os, struct, sys

HERE = os.path.dirname(os.path.abspath(__file__))
PINS = os.path.join(HERE, '..', '..', 'data', 'gpu-firmware-pins.json')
NAMES = {'gmu': ['gen80000_gmu.bin'], 'sqe': ['gen80000_sqe.fw'], 'aqe': ['gen80000_aqe.fw'],
         'zap': ['gen80000_zap.mbn', 'sm8750/LENOVO/elden/gen80000_zap.mbn', 'sm8750/gen80000_zap.mbn']}
ITCM, DTCM, CACHE, UNCACHED = (0x0, 0x4000), (0x10004000, 0x10008000), (0x4000, 0x1000000), (0x60000000, 0x80000000)
CP = {'sqe': (0x1C000, 0x1B510), 'aqe': (0x7000, 0x62F8)}   # buffer bytes, the image size the driver asserts
ZAP_REGION, ZAP_META_MAX = 0x2000, 0x1000


class Bad(Exception):
    pass


def le32(b, o):
    return struct.unpack_from('<I', b, o)[0]


def gmu(img):
    """A830GmuFirmware::parse: returns (blocks, requests, versions); raises Bad."""
    if len(img) < 16 or len(img) > 0xffffffff:
        raise Bad('size')
    o, blocks, data, meta, req = 0, [], 0, 0, []
    while o < len(img):
        if len(img) - o < 16 or len(blocks) == 64:
            raise Bad('header past the end or more than 64 blocks')
        addr, size, typ, val = struct.unpack_from('<4I', img, o)
        o += 16
        if size > len(img) - o:
            raise Bad(f'block at {o - 16:#x}: data past the end')
        if not size:
            if data:
                raise Bad('metadata block after a data block')
            meta += 1
            if typ in (1, 7):
                if not val or addr + val > 1 << 32 or len(req) == 32:
                    raise Bad('bad PREALLOC request')
                req.append((addr, val, typ))
        else:
            end = addr + size
            inside = lambda r: r[0] <= addr and end <= r[1] and addr < end
            if inside(ITCM) or inside(DTCM):
                if (addr | size) & 3:
                    raise Bad(f'TCM block {addr:#x} not 4-byte aligned')
                where = 'ITCM' if inside(ITCM) else 'DTCM'
            elif inside(CACHE) or inside(UNCACHED):
                where = 'DDR'
            else:
                raise Bad(f'data block {addr:#x}+{size:#x} outside every GMU range')
            data += 1
            blocks.append((addr, size, where, o))
            o += size
            continue
        blocks.append((addr, 0, 'meta', o))
    if not data:
        raise Bad('no data block')

    def word(a):
        for addr, size, where, off in blocks:
            if size and where != 'DDR' and addr <= a and a + 4 <= addr + size:
                return le32(img, off + a - addr)
    vers = [word(0x10004000 + 4 * d) for d in (0xFF8, 0xFFA, 0xFFC)]
    return [b for b in blocks if b[1]], req, meta, vers


def cp(img, kind):
    buf, want = CP[kind]
    if len(img) <= 4 or len(img) & 3:
        raise Bad('size not a multiple of 4 above 4')
    n = len(img) - 4
    if n > buf:
        raise Bad(f'{n:#x} image bytes do not fit the {buf:#x}-byte buffer')
    return n, want, le32(img, 0), le32(img, 4)


def zap(img):
    """A830Zap::parseMdt; returns a dict; raises Bad."""
    if len(img) < 52:
        raise Bad('shorter than an ELF32 header')
    if img[:4] != b'\x7fELF' or img[4] != 1 or img[5] != 1 or img[6] != 1:
        raise Bad('not ELF32 little-endian version 1')
    phoff, shoff = le32(img, 28), le32(img, 32)
    phentsize, phnum, shentsize, shnum = struct.unpack_from('<4H', img, 42)
    if phentsize != 32 or phnum > 64 or phoff + phnum * 32 > len(img):
        raise Bad('program headers')
    if (shentsize or shnum) and (shentsize != 40 or shoff + shnum * 40 > len(img)):
        raise Bad('section headers')
    ph = [struct.unpack_from('<8I', img, phoff + 32 * i) for i in range(phnum)]   # type offset vaddr paddr filesz memsz flags align
    if phnum < 2 or ph[0][0] == 1:
        raise Bad('fewer than two program headers, or the first is PT_LOAD')
    h = next((i for i in range(1, phnum) if ph[i][6] & (7 << 24) == 2 << 24), 0)
    if not h:
        raise Bad('no hash segment')
    head, hbytes = ph[0][4], ph[h][4]
    if head > len(img):
        raise Bad('metadata outside the file')
    if head + hbytes == len(img):
        hoff = head
    elif ph[h][1] + hbytes <= len(img):
        hoff = ph[h][1]
    else:
        raise Bad('hash segment outside the file')
    if head + hbytes > ZAP_META_MAX:
        raise Bad(f'metadata {head + hbytes:#x} bytes, above one page')
    loads = [p for p in ph if p[0] == 1 and p[6] & (7 << 24) != 2 << 24 and p[5]]
    if len(loads) != 1:
        raise Bad(f'{len(loads)} loadable segments, not 1')
    t, off, va, pa, fs, ms, fl, al = loads[0]
    if fs > ms or (fs and off + fs > len(img)):
        raise Bad('loadable segment outside the file')
    if pa & 0xfff:
        raise Bad('lowest load address not 4 KiB aligned')
    span = ((pa + ms + 0xfff) & ~0xfff) - pa
    if span > ZAP_REGION:
        raise Bad(f'span {span:#x} above the {ZAP_REGION:#x}-byte region')
    return dict(phnum=phnum, header=head, hash=(h, hoff, hbytes), load=(off, pa, fs, ms, fl), span=span,
                metadata=head + hbytes, relocatable=bool(fl & (1 << 27)))


def signer_strings(img):
    """Printable runs that name a certificate authority (as `strings | grep CA`)."""
    out, run = [], b''
    for c in img + b'\0':
        if 32 <= c < 127:
            run += bytes([c])
            continue
        if len(run) >= 6 and (b' CA' in run or b'Root' in run or b'Attestation' in run):
            s = run.decode().strip('"0 ')
            if s not in out:
                out.append(s)
        run = b''
    return out


def find(dirs, kind):
    for d in dirs:
        for n in NAMES[kind]:
            p = os.path.join(d, n)
            if os.path.isfile(p):
                return p


def check(dirs, pins):
    known = {(f['kind'], f['sha256']): f for f in pins['files']}
    ok = True
    for kind in ('gmu', 'sqe', 'aqe', 'zap'):
        p = find(dirs, kind)
        if not p:
            print(f'{kind}: not found ({", ".join(NAMES[kind])})')
            ok = False
            continue
        img = open(p, 'rb').read()
        sha = hashlib.sha256(img).hexdigest()
        k = known.get((kind, sha))
        print(f'{kind}: {p}\n  {len(img)} bytes sha256 {sha}\n  build: {k["build"] if k else "UNKNOWN (not in data/gpu-firmware-pins.json)"}'
              f'{"; driver: " + k["driver"] if k else ""}')
        try:
            if kind == 'gmu':
                blocks, req, meta, vers = gmu(img)
                print(f'  {meta} metadata blocks ({len(req)} PREALLOC requests), {len(blocks)} data blocks: ' +
                      ', '.join(f'{w} {a:#x}+{s:#x}' for a, s, w, _ in blocks))
                print('  version words core/pwr/hfi: ' + ' '.join('-' if v is None else f'{v:#010x}' for v in vers))
            elif kind in CP:
                n, want, w0, w1 = cp(img, kind)
                print(f'  CP image {n:#x} bytes (driver asserts {want:#x}: {"same" if n == want else "DIFFERENT, the driver as built refuses it"}); '
                      f'first words {w0:#010x} {w1:#010x}')
                ok = ok and n == want
            else:
                z = zap(img)
                print(f'  ELF32 MDT, {z["phnum"]} program headers; metadata {z["metadata"]:#x} bytes (header {z["header"]:#x} + hash '
                      f'segment {z["hash"][0]} at {z["hash"][1]:#x}, {z["hash"][2]:#x}); loadable at file {z["load"][0]:#x}, '
                      f'paddr {z["load"][1]:#x}, {z["load"][2]:#x}/{z["load"][3]:#x} bytes, flags {z["load"][4]:#x}'
                      f'{" (relocatable)" if z["relocatable"] else ""}; PAS span {z["span"]:#x}')
                print('  certificate names: ' + ('; '.join(signer_strings(img)) or '(none found)'))
        except Bad as e:
            print(f'  REFUSED as the driver would refuse it: {e}')
            ok = False
        if sha != pins['use'][kind]:
            print(f'  not the build to use (data/gpu-firmware-pins.json "use": {pins["use"][kind][:16]}...)')
            ok = False
    print('verdict: ' + ('all four are the builds to use and parse as the driver parses them' if ok else 'NOT ready'))
    return ok


def selftest():
    """Made-up images: the good ones parse, each broken one is refused for its reason."""
    def blk(addr, data=b'', typ=0xdeadbeef, val=0xdeadbeef, size=None):
        return struct.pack('<4I', addr, len(data) if size is None else size, typ, val) + data
    meta = blk(0x60000000, size=0, typ=1, val=0x10000) + blk(0x4000, size=0, typ=7, val=0x20000) + blk(0, size=0, typ=3, val=5)
    data = blk(0x0, b'\x80\x7f\x00\x10' + bytes(0x1e8)) + blk(0x4000, bytes(0x1000)) + \
        blk(0x10007FDC, struct.pack('<6I', 0, 0x50010019, 0, 0x50000112, 0, 0x20070001))
    good = meta + data
    blocks, req, m, vers = gmu(good)
    assert len(blocks) == 3 and len(req) == 2 and m == 3 and vers == [0x50010019, 0x50000112, 0x20070001], (blocks, req, vers)
    for bad, why in [(data + meta, 'metadata block after'), (meta + blk(0x2, bytes(8)), 'not 4-byte'),
                     (meta + blk(0x20000000, bytes(8)), 'outside every'), (meta, 'no data'), (good[:-3], 'past the end'),
                     (meta + blk(0, size=0, typ=1, val=0) + data, 'PREALLOC')]:
        try:
            gmu(bad)
            raise AssertionError(f'gmu accepted: {why}')
        except Bad as e:
            assert why in str(e), (why, str(e))
    assert cp(bytes(0x1B514), 'sqe')[:2] == (0x1B510, 0x1B510) and cp(bytes(0x1B374), 'sqe')[0] == 0x1B370
    for img, kind in [(bytes(0x1C008), 'sqe'), (bytes(0x62FB), 'aqe'), (bytes(4), 'aqe')]:
        try:
            cp(img, kind)
            raise AssertionError('cp accepted')
        except Bad:
            pass

    def elf(phs, total=0x2F38, extra=b''):
        ehdr = b'\x7fELF\x01\x01\x01' + bytes(9) + struct.pack('<HHIIIIIHHHHHH', 2, 0xa4, 1, 0, 52, 0, 0, 52, 32, len(phs), 0, 0, 0)
        img = bytearray(ehdr + b''.join(struct.pack('<8I', *p) for p in phs))
        img += bytes(total - len(img))
        img[0x2000:0x2000 + len(extra)] = extra
        return bytes(img)
    hdr = (0, 0, 0, 0, 0x94, 0, 0x07000000, 0)
    load = (1, 0x1000, 0x1000, 0x1000, 0x3B4, 0x3B4, 0x08000007, 0x1000)
    hsh = (0, 0x2000, 0, 0x1000 + 0x1000, 0xF38, 0x1000, 0x02200000, 0x1000)
    z = zap(elf([hdr, load, hsh], extra=b'0\x1f1\x1dElden Attestation CA1\x0f0\rLENOVO'))
    assert z['metadata'] == 0xFCC and z['span'] == 0x1000 and z['hash'] == (2, 0x2000, 0xF38) and z['relocatable']
    assert signer_strings(elf([hdr, load, hsh], extra=b'\x01Elden Attestation CA1\x02')) == ['Elden Attestation CA1']
    for phs, why, total in [([load, hdr, hsh], 'first is PT_LOAD', 0x2F38), ([hdr, load], 'no hash', 0x2F38),
                            ([hdr, load, load, hsh], 'loadable segments', 0x2F38),
                            ([hdr, load[:3] + (0x1800,) + load[4:], hsh], 'aligned', 0x2F38),
                            ([hdr, load[:5] + (0x2400,) + load[6:], hsh], 'span', 0x2F38),
                            ([hdr, load, hsh[:4] + (0x1000,) + hsh[5:]], 'above one page', 0x3100),
                            ([hdr, load, hsh[:4] + (0x1000,) + hsh[5:]], 'outside the file', 0x2F38)]:
        try:
            zap(elf(phs, total))
            raise AssertionError(f'zap accepted: {why}')
        except Bad as e:
            assert why in str(e), (why, str(e))
    try:
        zap(b'\x7fELF\x02' + bytes(60))
        raise AssertionError('zap accepted ELF64')
    except Bad:
        pass
    print('fwcheck selftest: all cases passed')


if __name__ == '__main__':
    a = sys.argv[1:]
    if a == ['--selftest']:
        selftest()
        sys.exit(0)
    if not a or any(x.startswith('-') for x in a):
        print(__doc__)
        sys.exit(2)
    sys.exit(0 if check(a, json.load(open(PINS))) else 1)
