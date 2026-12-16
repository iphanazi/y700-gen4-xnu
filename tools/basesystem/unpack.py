#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""BaseSystem image, trust cache, and APFS auxiliary-volume helper (pure Python stdlib).

Subcommands:
  unpack INPUT_DIR OUT_PREFIX
      Unpack Apple's decrypted BaseSystem directory (022-22253-021.dmg,
      *.trustcache, *.root_hash) into:
        OUT_PREFIX.img       bare APFS container (NXSB at offset 32)
        OUT_PREFIX.tc        XNU external trust-cache bundle (count, offsets, v2 module)
        OUT_PREFIX.roothash  raw root-hash payload unwrapped from IM4P

  trustcache BASE_TC OUT_TC PATH [PATH...]
      Compute SHA-256 CodeDirectory CDHashes (20 bytes) for every Mach-O under
      each PATH (bundle directory or single binary), prepend a sorted v2 trust
      cache module ahead of BASE_TC's modules, write OUT_TC, and verify it.

  verify-tc TC_FILE PATH [PATH...]
      Verify TC_FILE's bundle layout, ascending hash sort order, and that every
      Mach-O CDHash under PATH is present in TC_FILE.

  inspect-apfs IMG_FILE
      Inspect a bare APFS container or GPT-partitioned image: list GPT partition
      type GUIDs and every APFS volume's name, UUID, and role bitmask.

  patch-apfs IMG_FILE [--max-fs N] [--role NAME=HEX]... [--root-owner] [--wrap-gpt-isc OUT_GPT]
      Offline APFS metadata patcher with Fletcher-64 checksums:
        --max-fs N            set nx_max_file_systems in NXSB (lets compact aux
                              containers hold xART + iSCPreboot + Hardware)
        --role NAME=HEX       set apfs_role on volume NAME (e.g. xART=0x100,
                              iSCPreboot=0x10, Hardware=0x140, "macOS Base System"=0x1)
        --root-owner          rewrite all unsealed fsroot inode (uid, gid) to (0, 0)
        --wrap-gpt-isc OUT    wrap bare APFS IMG_FILE in a GPT disk image whose
                              sole partition has type GUID Apple_APFS_ISC
                              (69646961-6700-11AA-AA11-00306543ECAC)

  extract-apfs-tree IMG_FILE APFS_SUBPATH OUT_DIR
      Extract a directory subtree (such as 0600 dslocal/nodes/Default) offline
      from a sealed or unsealed bare APFS container without root/sudo, decoding
      fext_tree extents and APFS decmpfs compression while preserving file/dir
      permissions (including restoring the root directory's mode).

  count-apfs-tree IMG_FILE APFS_SUBPATH [--expect-files N] [--expect-dirs N]
                  [--expect-mode OCT] [--expect-root-owner]
      Offline APFS subtree verifier (works even on 0600 directories without
      mounting): counts files & subdirectories and checks permissions/owners.

  compress-apfs TARGET_DIR [--min-bytes N]
      macOS-only: apply APFS decmpfs type 8 (LZVN) compression via Apple's
      AppleFSCompression.framework to regular files >= N bytes (default 1 MiB)
      so large files like dyld_shared_cache_arm64e.* shrink back to stock size.
"""
from __future__ import annotations

import argparse
import bz2
import ctypes
import hashlib
import os
import plistlib
import struct
import sys
import tempfile
import uuid
import zlib
from pathlib import Path

B = 4096
SECTOR = 512
LC_CODE_SIGNATURE = 0x1D
FAT_MAGIC = 0xCAFEBABE
FAT_CIGAM = 0xBEBAFECA
FAT_MAGIC_64 = 0xCAFEBABF
FAT_CIGAM_64 = 0xBFBAFECA
MH_MAGIC_64 = 0xFEEDFACF

GPT_GUID_APFS = uuid.UUID("7C3457EF-0000-11AA-AA11-00306543ECAC")
GPT_GUID_APFS_ISC = uuid.UUID("69646961-6700-11AA-AA11-00306543ECAC")
GPT_GUID_APFS_RECOVERY = uuid.UUID("52637672-7900-11AA-AA11-00306543ECAC")

GPT_GUID_NAMES = {
    GPT_GUID_APFS: "Apple_APFS",
    GPT_GUID_APFS_ISC: "Apple_APFS_ISC",
    GPT_GUID_APFS_RECOVERY: "Apple_APFS_Recovery",
}

APFS_ROLES = {
    0x0000: "None",
    0x0001: "System",
    0x0002: "User",
    0x0004: "Recovery",
    0x0008: "VM",
    0x0010: "Preboot",
    0x0020: "Installer",
    0x0040: "Data",
    0x0080: "Baseband",
    0x00C0: "Update",
    0x0100: "xART",
    0x0140: "Hardware",
    0x0180: "Backup",
    0x0240: "Sidecar",
}


def die(msg: str) -> None:
    sys.exit(f"basesystem: {msg}")


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        while chunk := f.read(4 << 20):
            h.update(chunk)
    return h.hexdigest()


# ---------- DER / IM4P ----------

def der_field(blob: bytes, at: int, tag: int):
    if at + 2 > len(blob) or blob[at] != tag:
        die(f"unexpected DER tag at {at}: got {hex(blob[at]) if at < len(blob) else 'EOF'}, expected {hex(tag)}")
    size = blob[at + 1]
    at += 2
    if size & 0x80:
        count = size & 0x7F
        if not 1 <= count <= 4 or at + count > len(blob):
            die("invalid DER length")
        size = int.from_bytes(blob[at:at + count], "big")
        at += count
    if at + size > len(blob):
        die("truncated DER field")
    return blob[at:at + size], at + size


def im4p_payload(path: Path):
    raw = path.read_bytes()
    seq, end = der_field(raw, 0, 0x30)
    if end != len(raw):
        die(f"{path}: trailing bytes after DER sequence")
    magic, pos = der_field(seq, 0, 0x16)
    kind, pos = der_field(seq, pos, 0x16)
    desc, pos = der_field(seq, pos, 0x16)
    data, _ = der_field(seq, pos, 0x04)
    if magic != b"IM4P":
        die(f"{path}: expected IM4P, got {magic!r}")
    return kind, desc, data


# ---------- UDIF DMG -> bare APFS ----------

def unpack_udif_apfs(dmg_path: Path, out_img: Path) -> tuple[int, str]:
    sz = dmg_path.stat().st_size
    if sz < 512:
        die(f"{dmg_path}: file too small for UDIF koly trailer")
    with dmg_path.open("rb") as f:
        f.seek(sz - 512)
        koly = f.read(512)
        if koly[:4] != b"koly":
            die(f"{dmg_path}: missing UDIF koly trailer")
        xml_off, xml_len = struct.unpack_from(">QQ", koly, 0xD8)
        f.seek(xml_off)
        pl = plistlib.loads(f.read(xml_len))
        blkx = pl.get("resource-fork", {}).get("blkx", [])
        apfs_entries = [e for e in blkx if "Apple_APFS" in e.get("Name", "")]
        if len(apfs_entries) != 1:
            die(f"{dmg_path}: expected 1 Apple_APFS blkx entry, found {len(apfs_entries)}")
        mish = apfs_entries[0]["Data"]
        if mish[:4] != b"mish":
            die(f"{dmg_path}: invalid mish block in Apple_APFS entry")
        first_sec, sec_cnt, data_start = struct.unpack_from(">QQQ", mish, 8)
        num_chunks = struct.unpack_from(">I", mish, 200)[0]
        expected_bytes = sec_cnt * SECTOR
        h = hashlib.sha256()
        written = 0
        zeros = b"\0" * (4 << 20)
        out_img.parent.mkdir(parents=True, exist_ok=True)
        with out_img.open("wb") as wf:
            for j in range(num_chunks):
                ctype, _, sec_off, sec_n, comp_off, comp_len = struct.unpack_from(">IIQQQQ", mish, 204 + j * 40)
                if ctype == 0xFFFFFFFF:
                    break
                if ctype == 0x7FFFFFFF:
                    continue
                byte_len = sec_n * SECTOR
                if written != sec_off * SECTOR:
                    die(f"{dmg_path}: non-contiguous blkx chunk {j}: wrote {written}, expected {sec_off * SECTOR}")
                if ctype == 0x00000001:  # raw
                    if comp_len != byte_len:
                        die(f"{dmg_path}: raw chunk {j} length mismatch {comp_len} != {byte_len}")
                    f.seek(data_start + comp_off)
                    rem = byte_len
                    while rem > 0:
                        buf = f.read(min(rem, 4 << 20))
                        if not buf:
                            die(f"{dmg_path}: unexpected EOF in raw chunk {j}")
                        wf.write(buf)
                        h.update(buf)
                        rem -= len(buf)
                elif ctype in (0x00000000, 0x00000002):  # zero-fill / ignored
                    rem = byte_len
                    while rem > 0:
                        n = min(rem, len(zeros))
                        wf.write(zeros[:n])
                        h.update(zeros[:n])
                        rem -= n
                elif ctype == 0x80000005:  # zlib
                    f.seek(data_start + comp_off)
                    buf = zlib.decompress(f.read(comp_len))
                    if len(buf) != byte_len:
                        die(f"{dmg_path}: zlib chunk {j} expanded to {len(buf)} != {byte_len}")
                    wf.write(buf)
                    h.update(buf)
                elif ctype == 0x80000006:  # bz2
                    f.seek(data_start + comp_off)
                    buf = bz2.decompress(f.read(comp_len))
                    if len(buf) != byte_len:
                        die(f"{dmg_path}: bz2 chunk {j} expanded to {len(buf)} != {byte_len}")
                    wf.write(buf)
                    h.update(buf)
                else:
                    die(f"{dmg_path}: unsupported UDIF chunk type {hex(ctype)}")
                written += byte_len
        if written != expected_bytes or written % B != 0:
            die(f"{dmg_path}: extracted {written} bytes, expected {expected_bytes} (4 KiB aligned)")
    with out_img.open("rb") as rf:
        hdr = rf.read(64)
        if hdr[32:36] != b"NXSB":
            die(f"{out_img}: extracted partition is not a bare APFS container (magic={hdr[32:36]!r})")
    return written, h.hexdigest()


# ---------- Mach-O CDHash & Trust Cache ----------

def _cdhash_thin(data: bytes, path: Path) -> bytes:
    if len(data) < 32 or struct.unpack_from("<I", data, 0)[0] != MH_MAGIC_64:
        die(f"{path}: unsupported Mach-O slice")
    ncmds = struct.unpack_from("<I", data, 16)[0]
    at = 32
    for _ in range(ncmds):
        cmd, size = struct.unpack_from("<II", data, at)
        if cmd == LC_CODE_SIGNATURE:
            off, length = struct.unpack_from("<II", data, at + 8)
            blob = data[off:off + length]
            if len(blob) < 12:
                die(f"{path}: truncated code signature")
            magic, _, count = struct.unpack_from(">III", blob, 0)
            if magic != 0xFADE0CC0:
                die(f"{path}: missing SuperBlob magic")
            for idx in range(count):
                _, start = struct.unpack_from(">II", blob, 12 + 8 * idx)
                cd_magic, cd_len = struct.unpack_from(">II", blob, start)
                if cd_magic == 0xFADE0C02 and blob[start + 37] == 2:
                    return hashlib.sha256(blob[start:start + cd_len]).digest()[:20]
            die(f"{path}: no SHA-256 CodeDirectory found")
        at += size
    die(f"{path}: Mach-O is not signed (no LC_CODE_SIGNATURE)")


def cdhashes_for_file(path: Path) -> list[bytes]:
    data = path.read_bytes()
    if len(data) < 4:
        return []
    m_le = struct.unpack_from("<I", data, 0)[0]
    m_be = struct.unpack_from(">I", data, 0)[0]
    if m_le == MH_MAGIC_64:
        return [_cdhash_thin(data, path)]
    if m_be == FAT_MAGIC:
        nfat = struct.unpack_from(">I", data, 4)[0]
        out = []
        for i in range(nfat):
            _, _, off, sz, _ = struct.unpack_from(">IIIII", data, 8 + 20 * i)
            out.append(_cdhash_thin(data[off:off + sz], path))
        return out
    if m_be == FAT_MAGIC_64:
        nfat = struct.unpack_from(">I", data, 4)[0]
        out = []
        for i in range(nfat):
            _, _, off, sz, _, _ = struct.unpack_from(">IIQQII", data, 8 + 32 * i)
            out.append(_cdhash_thin(data[off:off + sz], path))
        return out
    return []


def collect_cdhashes(paths: list[Path]) -> list[tuple[Path, bytes]]:
    found = []
    for p in paths:
        if not p.exists():
            die(f"path not found: {p}")
        files = [p] if p.is_file() else sorted(f for f in p.rglob("*") if f.is_file() and not f.is_symlink())
        for f in files:
            for h in cdhashes_for_file(f):
                found.append((f, h))
    if not found:
        die("no signed Mach-O binaries found in given path(s)")
    return found


def parse_trust_bundle(raw: bytes) -> list[tuple[int, uuid.UUID, list[bytes]]]:
    if len(raw) < 8:
        die("trust cache bundle too small")
    count, = struct.unpack_from("<I", raw, 0)
    if count == 0 or len(raw) < 4 + 4 * count:
        die(f"invalid trust cache module count: {count}")
    offsets = list(struct.unpack_from(f"<{count}I", raw, 4))
    if offsets[0] != 4 + 4 * count:
        die(f"unexpected first module offset {offsets[0]} != {4 + 4 * count}")
    bounds = offsets + [len(raw)]
    modules = []
    for i, (s, e) in enumerate(zip(offsets, bounds[1:])):
        if e <= s or e > len(raw):
            die(f"invalid module {i} bounds [{s}, {e})")
        mod = raw[s:e]
        if len(mod) < 24:
            die(f"module {i} truncated")
        ver, uid_b, n = struct.unpack_from("<I16sI", mod, 0)
        entry_sz = {1: 22, 2: 24}.get(ver)
        if not entry_sz or len(mod) != 24 + n * entry_sz:
            die(f"module {i}: unsupported version {ver} or length {len(mod)} for {n} entries")
        hashes = [mod[24 + j * entry_sz : 24 + j * entry_sz + 20] for j in range(n)]
        if hashes != sorted(hashes):
            die(f"module {i}: entries are not sorted in ascending order")
        modules.append((ver, uuid.UUID(bytes=uid_b), hashes))
    return modules


def build_trust_bundle(base_tc: bytes, extra_hashes: list[bytes]) -> bytes:
    count, = struct.unpack_from("<I", base_tc, 0)
    offsets = list(struct.unpack_from(f"<{count}I", base_tc, 4))
    bounds = offsets + [len(base_tc)]
    orig_mods = [base_tc[s:e] for s, e in zip(offsets, bounds[1:])]
    # Validate existing modules before wrapping
    parse_trust_bundle(base_tc)
    uniq = sorted(set(extra_hashes))
    mod_uuid = uuid.uuid5(uuid.NAMESPACE_URL, "y700-basesystem-tc:" + "".join(h.hex() for h in uniq))
    own = struct.pack("<I16sI", 2, mod_uuid.bytes, len(uniq)) + b"".join(h + bytes([2, 0, 0, 0]) for h in uniq)
    mods = [own, *orig_mods]
    out_offsets = []
    cursor = 4 + 4 * len(mods)
    for m in mods:
        out_offsets.append(cursor)
        cursor += len(m)
    bundle = struct.pack(f"<{len(mods) + 1}I", len(mods), *out_offsets) + b"".join(mods)
    parse_trust_bundle(bundle)
    return bundle


# ---------- APFS & GPT offline inspection / patching ----------

def apfs_fletcher64(blk: bytes) -> int:
    s1 = s2 = 0
    M = 0xFFFFFFFF
    for (w,) in struct.iter_unpack("<I", blk[8:]):
        s1 = (s1 + w) % M
        s2 = (s2 + s1) % M
    c1 = M - ((s1 + s2) % M)
    c2 = M - ((s1 + c1) % M)
    return (c2 << 32) | c1


def _find_latest_nxsb(f, base_off: int):
    f.seek(base_off)
    sb0 = f.read(B)
    if sb0[32:36] != b"NXSB":
        die(f"expected NXSB at offset {base_off:#x}, got {sb0[32:36]!r}")
    blk_sz = struct.unpack_from("<I", sb0, 36)[0]
    if blk_sz != B:
        die(f"unsupported APFS block size {blk_sz}")
    xp_desc_blocks = struct.unpack_from("<I", sb0, 104)[0]
    xp_desc_base = struct.unpack_from("<Q", sb0, 112)[0]
    best = (-1, 0, sb0)
    for b in range(xp_desc_base, xp_desc_base + xp_desc_blocks):
        f.seek(base_off + b * B)
        blk = f.read(B)
        if blk[32:36] == b"NXSB" and struct.unpack_from("<Q", blk, 0)[0] == apfs_fletcher64(blk):
            xid = struct.unpack_from("<Q", blk, 16)[0]
            if xid > best[0]:
                best = (xid, b, blk)
    return best[1], best[2]


def _walk_omap(f, base_off: int, tree_paddr: int) -> dict[int, tuple[int, int]]:
    f.seek(base_off + tree_paddr * B)
    bt = f.read(B)
    bf, bl, bn, ts_off, ts_len = struct.unpack_from("<HHIHH", bt, 32)
    kb = 56 + ts_off + ts_len
    vb = B - (40 if (bf & 1) else 0)
    fixed = bool(bf & 4)
    out = {}
    for i in range(bn):
        if fixed:
            ko, vo = struct.unpack_from("<HH", bt, 56 + i * 4)
        else:
            ko, _, vo, _ = struct.unpack_from("<HHHH", bt, 56 + i * 8)
        oid, xid = struct.unpack_from("<QQ", bt, kb + ko)
        if bl == 0:
            _, _, pa = struct.unpack_from("<IIQ", bt, vb - vo)
            if oid not in out or xid > out[oid][0]:
                out[oid] = (xid, pa)
        else:
            child = struct.unpack_from("<Q", bt, vb - vo)[0]
            for coid, (cxid, cpa) in _walk_omap(f, base_off, child).items():
                if coid not in out or cxid > out[coid][0]:
                    out[coid] = (cxid, cpa)
    return out


def inspect_apfs_container(f, base_off: int, indent: str = ""):
    sb_blk, sb = _find_latest_nxsb(f, base_off)
    blk_sz, blk_cnt = struct.unpack_from("<IQ", sb, 36)
    nx_uuid = uuid.UUID(bytes=sb[72:88])
    nx_max_fs = struct.unpack_from("<I", sb, 180)[0]
    omap_oid = struct.unpack_from("<Q", sb, 160)[0]
    fs_oids = [x for x in struct.unpack_from("<100Q", sb, 184) if x]
    print(f"{indent}APFS container offset={base_off:#x} blocks={blk_cnt} ({blk_cnt * blk_sz} B) max_fs={nx_max_fs} uuid={nx_uuid} (nxsb@{sb_blk})")
    f.seek(base_off + omap_oid * B)
    om_tree_oid = struct.unpack_from("<Q", f.read(B), 48)[0]
    c_omap = _walk_omap(f, base_off, om_tree_oid)
    vols = []
    for oid in fs_oids:
        if oid not in c_omap:
            continue
        paddr = c_omap[oid][1]
        f.seek(base_off + paddr * B)
        vsb = f.read(B)
        vfeat, vro, vincompat = struct.unpack_from("<QQQ", vsb, 40)
        vuuid = uuid.UUID(bytes=vsb[240:256])
        vname = vsb[704:960].split(b"\0", 1)[0].decode("utf-8", "replace")
        vrole = struct.unpack_from("<H", vsb, 964)[0]
        rname = APFS_ROLES.get(vrole, f"unknown({vrole:#x})")
        sealed = bool(vincompat & 0x20)
        print(f"{indent}  vol oid={oid} paddr={paddr} name={vname!r} role={vrole:#06x} ({rname}) sealed={sealed} uuid={vuuid}")
        vols.append((oid, paddr, vname, vrole, vuuid, sealed))
    return vols


def parse_gpt(f):
    f.seek(SECTOR)
    hdr = f.read(SECTOR)
    if hdr[:8] != b"EFI PART":
        return None
    rev, hsz, crc, _, cur_lba, bak_lba, first_lba, last_lba = struct.unpack_from("<IIIIQQQQ", hdr, 8)
    disk_guid = uuid.UUID(bytes_le=hdr[56:72])
    part_lba, num_parts, part_sz, part_crc = struct.unpack_from("<QIII", hdr, 72)
    f.seek(part_lba * SECTOR)
    table = f.read(num_parts * part_sz)
    hdr_chk = bytearray(hdr[:hsz])
    struct.pack_into("<I", hdr_chk, 16, 0)
    hdr_ok = (zlib.crc32(hdr_chk) & 0xFFFFFFFF) == crc
    tab_ok = (zlib.crc32(table) & 0xFFFFFFFF) == part_crc
    parts = []
    for i in range(num_parts):
        ent = table[i * part_sz : (i + 1) * part_sz]
        tguid = uuid.UUID(bytes_le=ent[0:16])
        if tguid.int == 0:
            continue
        uguid = uuid.UUID(bytes_le=ent[16:32])
        s_lba, e_lba, attr = struct.unpack_from("<QQQ", ent, 32)
        name = ent[56:128].decode("utf-16-le").rstrip("\0")
        parts.append((i + 1, tguid, uguid, s_lba, e_lba, name))
    return dict(disk_guid=disk_guid, hdr_ok=hdr_ok, tab_ok=tab_ok, cur_lba=cur_lba, bak_lba=bak_lba, parts=parts)


def wrap_gpt_isc(raw_apfs: Path, out_gpt: Path) -> None:
    """Wrap a bare APFS container in a valid GPT disk image with partition type Apple_APFS_ISC."""
    apfs_bytes = raw_apfs.stat().st_size
    if apfs_bytes % B != 0:
        die(f"{raw_apfs}: size {apfs_bytes} is not 4 KiB aligned")
    with raw_apfs.open("rb") as f:
        if f.read(64)[32:36] != b"NXSB":
            die(f"{raw_apfs}: not a bare APFS container")
    first_usable = 40  # 20 KiB, 4 KiB aligned (same as Apple's BaseSystem DMG)
    part_sectors = apfs_bytes // SECTOR
    last_usable = first_usable + part_sectors - 1
    backup_table_lba = last_usable + 1
    backup_hdr_lba = backup_table_lba + 32
    total_sectors = backup_hdr_lba + 1

    # Protective MBR
    mbr = bytearray(SECTOR)
    end_lba_mbr = min(total_sectors - 1, 0xFFFFFFFF)
    struct.pack_into("<BBBBBBBBII", mbr, 446, 0x00, 0x00, 0x02, 0x00, 0xEE, 0xFF, 0xFF, 0xFF, 1, end_lba_mbr)
    mbr[510:512] = b"\x55\xAA"

    # GPT partition entry array (128 entries x 128 B = 16384 B = 32 sectors)
    table = bytearray(128 * 128)
    part_uuid = uuid.uuid5(uuid.NAMESPACE_URL, f"y700-isc-part:{sha256_file(raw_apfs)}")
    disk_uuid = uuid.uuid5(uuid.NAMESPACE_URL, f"y700-isc-disk:{sha256_file(raw_apfs)}")
    name_u16 = "Apple_APFS_ISC".encode("utf-16-le")
    table[0:16] = GPT_GUID_APFS_ISC.bytes_le
    table[16:32] = part_uuid.bytes_le
    struct.pack_into("<QQQ", table, 32, first_usable, last_usable, 0)
    table[56 : 56 + len(name_u16)] = name_u16
    table_crc = zlib.crc32(table) & 0xFFFFFFFF

    def make_gpt_hdr(my_lba: int, alt_lba: int, entries_lba: int) -> bytes:
        h = bytearray(SECTOR)
        struct.pack_into(
            "<8sIIIIQQQQ16sQIII",
            h, 0,
            b"EFI PART", 0x00010000, 92, 0, 0,
            my_lba, alt_lba, first_usable, last_usable,
            disk_uuid.bytes_le, entries_lba, 128, 128, table_crc,
        )
        struct.pack_into("<I", h, 16, zlib.crc32(h[:92]) & 0xFFFFFFFF)
        return bytes(h)

    pri_hdr = make_gpt_hdr(1, backup_hdr_lba, 2)
    bak_hdr = make_gpt_hdr(backup_hdr_lba, 1, backup_table_lba)

    out_gpt.parent.mkdir(parents=True, exist_ok=True)
    with out_gpt.open("wb") as out, raw_apfs.open("rb") as inp:
        out.write(mbr)
        out.write(pri_hdr)
        out.write(table)
        out.write(b"\0" * ((first_usable - 34) * SECTOR))
        while buf := inp.read(4 << 20):
            out.write(buf)
        out.write(table)
        out.write(bak_hdr)
    assert out_gpt.stat().st_size == total_sectors * SECTOR


def patch_apfs(img_path: Path, max_fs: int | None, role_map: dict[str, int], root_owner: bool) -> None:
    with img_path.open("r+b") as f:
        sb_blk, sb = _find_latest_nxsb(f, 0)
        xp_desc_blocks = struct.unpack_from("<I", sb, 104)[0]
        xp_desc_base = struct.unpack_from("<Q", sb, 112)[0]
        if max_fs is not None:
            touched = 0
            for b in [0] + list(range(xp_desc_base, xp_desc_base + xp_desc_blocks)):
                f.seek(b * B)
                blk = bytearray(f.read(B))
                if blk[32:36] == b"NXSB":
                    struct.pack_into("<I", blk, 180, max_fs)
                    struct.pack_into("<Q", blk, 0, apfs_fletcher64(bytes(blk)))
                    f.seek(b * B)
                    f.write(blk)
                    touched += 1
            print(f"patch-apfs: set nx_max_file_systems={max_fs} in {touched} NXSB block(s)")

        sb_blk, sb = _find_latest_nxsb(f, 0)
        omap_oid = struct.unpack_from("<Q", sb, 160)[0]
        fs_oids = [x for x in struct.unpack_from("<100Q", sb, 184) if x]
        f.seek(omap_oid * B)
        om_tree_oid = struct.unpack_from("<Q", f.read(B), 48)[0]
        c_omap = _walk_omap(f, 0, om_tree_oid)

        if role_map:
            matched = set()
            for oid in fs_oids:
                if oid not in c_omap:
                    continue
                paddr = c_omap[oid][1]
                f.seek(paddr * B)
                vsb = bytearray(f.read(B))
                if vsb[32:36] != b"APSB":
                    continue
                vname = vsb[704:960].split(b"\0", 1)[0].decode("utf-8", "replace")
                if vname in role_map:
                    role = role_map[vname]
                    struct.pack_into("<H", vsb, 964, role)
                    struct.pack_into("<Q", vsb, 0, apfs_fletcher64(bytes(vsb)))
                    f.seek(paddr * B)
                    f.write(vsb)
                    matched.add(vname)
                    print(f"patch-apfs: volume {vname!r} (paddr={paddr}) role={role:#06x} ({APFS_ROLES.get(role, '?')})")
            missing = set(role_map) - matched
            if missing:
                die(f"patch-apfs: volume(s) not found for --role: {sorted(missing)}")

        if root_owner:
            total_inodes = 0
            total_blocks = 0
            for oid in fs_oids:
                if oid not in c_omap:
                    continue
                f.seek(c_omap[oid][1] * B)
                vsb = f.read(B)
                if struct.unpack_from("<Q", vsb, 56)[0] & 0x20:
                    die("patch-apfs --root-owner refuses sealed volumes (clone to unsealed APFS first)")
                v_omap_oid = struct.unpack_from("<Q", vsb, 128)[0]
                v_root_oid = struct.unpack_from("<Q", vsb, 136)[0]
                f.seek(v_omap_oid * B)
                v_omap_tree = struct.unpack_from("<Q", f.read(B), 48)[0]
                v_omap = _walk_omap(f, 0, v_omap_tree)

                stack = [v_root_oid]
                while stack:
                    cur = stack.pop()
                    pa = v_omap[cur][1]
                    f.seek(pa * B)
                    nb = bytearray(f.read(B))
                    if struct.unpack_from("<Q", nb, 0)[0] != apfs_fletcher64(bytes(nb)):
                        die(f"fsroot node oid={cur} paddr={pa}: checksum mismatch before rewrite")
                    nf, nl, nn, nts_off, nts_len = struct.unpack_from("<HHIHH", nb, 32)
                    nkb = 56 + nts_off + nts_len
                    nvb = B - (40 if (nf & 1) else 0)
                    fixed = bool(nf & 4)
                    if nl > 0:
                        for i in range(nn):
                            if fixed:
                                _, vo = struct.unpack_from("<HH", nb, 56 + i * 4)
                            else:
                                _, _, vo, _ = struct.unpack_from("<HHHH", nb, 56 + i * 8)
                            stack.append(struct.unpack_from("<Q", nb, nvb - vo)[0])
                    else:
                        dirty = False
                        for i in range(nn):
                            if fixed:
                                ko, vo = struct.unpack_from("<HH", nb, 56 + i * 4)
                            else:
                                ko, _, vo, _ = struct.unpack_from("<HHHH", nb, 56 + i * 8)
                            obj_id_type = struct.unpack_from("<Q", nb, nkb + ko)[0]
                            if ((obj_id_type >> 60) & 0xF) == 3:
                                owner, group = struct.unpack_from("<II", nb, nvb - vo + 72)
                                if owner != 0 or group != 0:
                                    struct.pack_into("<II", nb, nvb - vo + 72, 0, 0)
                                    dirty = True
                                    total_inodes += 1
                        if dirty:
                            struct.pack_into("<Q", nb, 0, apfs_fletcher64(bytes(nb)))
                            f.seek(pa * B)
                            f.write(nb)
                            total_blocks += 1
            print(f"patch-apfs: normalized {total_inodes} inode(s) to 0:0 across {total_blocks} leaf block(s)")


# ---------- Offline APFS tree reader (sealed & unsealed) & LZVN compressor ----------

def _load_apfs_fs(f, base_off: int = 0):
    """Parse the first volume's fsroot leaves and optional fext_tree offline."""
    _, sb = _find_latest_nxsb(f, base_off)
    om_oid = struct.unpack_from("<Q", sb, 160)[0]
    fs_oids = [x for x in struct.unpack_from("<100Q", sb, 184) if x]
    if not fs_oids:
        die("APFS container has no volumes")
    f.seek(base_off + om_oid * B)
    c_omap = _walk_omap(f, base_off, struct.unpack_from("<Q", f.read(B), 48)[0])
    f.seek(base_off + c_omap[fs_oids[0]][1] * B)
    vsb = f.read(B)
    v_omap_oid = struct.unpack_from("<Q", vsb, 128)[0]
    fext_oid = struct.unpack_from("<Q", vsb, 0x408)[0]

    fext: dict[int, list[tuple[int, int, int]]] = {}
    if fext_oid:
        def walk_fext(paddr: int):
            f.seek(base_off + paddr * B)
            bt = f.read(B)
            bf, bl, bn, ts_off, ts_len = struct.unpack_from("<HHIHH", bt, 32)
            kb = 56 + ts_off + ts_len
            vb = B - (40 if (bf & 1) else 0)
            fixed = bool(bf & 4)
            for i in range(bn):
                if fixed:
                    ko, vo = struct.unpack_from("<HH", bt, 56 + i * 4)
                else:
                    ko, _, vo, _ = struct.unpack_from("<HHHH", bt, 56 + i * 8)
                if bl == 0:
                    pid, logical = struct.unpack_from("<QQ", bt, kb + ko)
                    len_flags, phys = struct.unpack_from("<QQ", bt, vb - vo)
                    fext.setdefault(pid, []).append((logical, len_flags & 0x00FFFFFFFFFFFFFF, phys))
                else:
                    walk_fext(struct.unpack_from("<Q", bt, vb - vo)[0])
        walk_fext(fext_oid)

    f.seek(base_off + v_omap_oid * B)
    v_omap = _walk_omap(f, base_off, struct.unpack_from("<Q", f.read(B), 48)[0])

    dirents: dict[tuple[int, str], int] = {}
    children: dict[int, list[tuple[str, int]]] = {}
    inodes: dict[int, tuple[int, int, int, int, int | None]] = {}
    xattrs: dict[tuple[int, str], tuple[int, bytes]] = {}
    extents: dict[int, list[tuple[int, int, int]]] = {}

    for _, (_, pa) in v_omap.items():
        f.seek(base_off + pa * B)
        bt = f.read(B)
        otype = struct.unpack_from("<I", bt, 24)[0] & 0xFFFF
        subtype = struct.unpack_from("<I", bt, 28)[0]
        if otype not in (0, 2, 3) or subtype not in (0, 0xE):
            continue
        bf, bl, bn, ts_off, ts_len = struct.unpack_from("<HHIHH", bt, 32)
        if bl != 0 or (bf & 4):
            continue
        kb = 56 + ts_off + ts_len
        vb = B - (40 if (bf & 1) else 0)
        for i in range(bn):
            ko, kl, vo, vl = struct.unpack_from("<HHHH", bt, 56 + i * 8)
            k = bt[kb + ko : kb + ko + kl]
            v = bt[vb - vo : vb - vo + vl]
            if len(k) < 8:
                continue
            hdr = struct.unpack_from("<Q", k, 0)[0]
            obj_id = hdr & 0x0FFFFFFFFFFFFFFF
            jtype = hdr >> 60
            if jtype == 9 and len(k) >= 12 and len(v) >= 8:
                nl_hash = struct.unpack_from("<I", k, 8)[0]
                nlen = nl_hash & 0x3FF
                name = k[12 : 12 + nlen].rstrip(b"\0").decode("utf-8", "replace")
                file_id = struct.unpack_from("<Q", v, 0)[0]
                dirents[(obj_id, name)] = file_id
                children.setdefault(obj_id, []).append((name, file_id))
            elif jtype == 3 and len(v) >= 92:
                priv_id = struct.unpack_from("<Q", v, 8)[0]
                uid, gid, mode = struct.unpack_from("<IIH", v, 72)
                dstream_sz = None
                if len(v) >= 96:
                    xf_cnt, _ = struct.unpack_from("<HH", v, 92)
                    xoff = 96 + xf_cnt * 4
                    for xi in range(xf_cnt):
                        xt, _, xl = struct.unpack_from("<BBH", v, 96 + xi * 4)
                        if xt == 8 and xoff + 8 <= len(v):
                            dstream_sz = struct.unpack_from("<Q", v, xoff)[0]
                        xoff += (xl + 7) & ~7
                inodes[obj_id] = (priv_id, mode, uid, gid, dstream_sz)
            elif jtype == 4 and len(k) >= 10 and len(v) >= 4:
                nlen = struct.unpack_from("<H", k, 8)[0]
                name = k[10 : 10 + nlen].rstrip(b"\0").decode("utf-8", "replace")
                xflags, xlen = struct.unpack_from("<HH", v, 0)
                xattrs[(obj_id, name)] = (xflags, v[4 : 4 + xlen])
            elif jtype == 8 and len(k) >= 16 and len(v) >= 16:
                logical = struct.unpack_from("<Q", k, 8)[0]
                len_flags, phys_blk = struct.unpack_from("<QQ", v, 0)
                extents.setdefault(obj_id, []).append((logical, len_flags & 0x00FFFFFFFFFFFFFF, phys_blk))

    return dirents, children, inodes, xattrs, fext, extents


def _decompress_decmpfs(decmpfs_bytes: bytes, rsrc_bytes: bytes | None) -> bytes:
    if len(decmpfs_bytes) < 16 or decmpfs_bytes[:4] != b"fpmc":
        die(f"invalid com.apple.decmpfs header: {decmpfs_bytes[:16]!r}")
    _, ctype, orig_sz = struct.unpack_from("<4sIQ", decmpfs_bytes, 0)
    # Fast path for inline zlib (type 3) works cross-platform
    if ctype == 3:
        payload = decmpfs_bytes[16:]
        if payload and payload[0] == 0xFF:
            out = payload[1:]
        else:
            out = zlib.decompress(payload)
        if len(out) != orig_sz:
            die(f"decmpfs type 3 size mismatch: {len(out)} != {orig_sz}")
        return out
    if sys.platform != "darwin":
        die(f"decmpfs type {ctype} requires macOS to decompress")
    libc = ctypes.CDLL("/usr/lib/libSystem.B.dylib")
    libc.setxattr.argtypes = [
        ctypes.c_char_p, ctypes.c_char_p, ctypes.c_void_p,
        ctypes.c_size_t, ctypes.c_uint32, ctypes.c_int,
    ]
    libc.setxattr.restype = ctypes.c_int
    XATTR_SHOWCOMPRESSION = 0x0020
    UF_COMPRESSED = 0x00000020
    with tempfile.NamedTemporaryFile(delete=False) as tf:
        tmp_path = tf.name
    try:
        if rsrc_bytes is not None:
            rc = libc.setxattr(
                tmp_path.encode(), b"com.apple.ResourceFork",
                rsrc_bytes, len(rsrc_bytes), 0, XATTR_SHOWCOMPRESSION,
            )
            if rc != 0:
                die(f"setxattr(com.apple.ResourceFork) failed (rc={rc})")
        rc = libc.setxattr(
            tmp_path.encode(), b"com.apple.decmpfs",
            decmpfs_bytes, len(decmpfs_bytes), 0, XATTR_SHOWCOMPRESSION,
        )
        if rc != 0:
            die(f"setxattr(com.apple.decmpfs) failed (rc={rc})")
        os.chflags(tmp_path, UF_COMPRESSED)
        out = Path(tmp_path).read_bytes()
        if len(out) != orig_sz:
            die(f"decmpfs type {ctype} size mismatch: {len(out)} != {orig_sz}")
        return out
    finally:
        try:
            os.chflags(tmp_path, 0)
        except OSError:
            pass
        try:
            os.unlink(tmp_path)
        except OSError:
            pass


def _resolve_apfs_path(dirents: dict[tuple[int, str], int], subpath: str) -> int:
    ino = 2
    for part in [p for p in subpath.strip("/").split("/") if p]:
        if (ino, part) not in dirents:
            die(f"APFS path not found: {subpath!r} (missing component {part!r})")
        ino = dirents[(ino, part)]
    return ino


def cmd_extract_apfs_tree(args):
    img_path = Path(args.img_file)
    out_dir = Path(args.out_dir)
    with img_path.open("rb") as f:
        dirents, children, inodes, xattrs, fext, extents = _load_apfs_fs(f, 0)
        root_ino = _resolve_apfs_path(dirents, args.apfs_subpath)
        if root_ino not in inodes:
            die(f"missing inode for {args.apfs_subpath}")
        _, root_mode, _, _, _ = inodes[root_ino]
        if (root_mode & 0o170000) != 0o040000:
            die(f"{args.apfs_subpath} is not a directory (mode={oct(root_mode)})")

        def read_stream(stream_id: int, size: int | None) -> bytes:
            exts = sorted(fext.get(stream_id, []) or extents.get(stream_id, []))
            chunks = []
            for _, length, pblk in exts:
                f.seek(pblk * B)
                chunks.append(f.read(length))
            raw = b"".join(chunks)
            return raw[:size] if size is not None else raw

        out_dir.mkdir(parents=True, exist_ok=True)
        os.chmod(out_dir, 0o700)
        dir_modes: list[tuple[Path, int]] = []
        n_files = 0
        n_dirs = 0

        def extract_dir(dino: int, target: Path):
            nonlocal n_files, n_dirs
            for name, cino in sorted(children.get(dino, [])):
                priv_id, mode, _, _, dsz = inodes[cino]
                ftype = mode & 0o170000
                perm = mode & 0o7777
                dst = target / name
                if ftype == 0o040000:
                    dst.mkdir(parents=True, exist_ok=True)
                    os.chmod(dst, 0o700)
                    n_dirs += 1
                    extract_dir(cino, dst)
                    dir_modes.append((dst, perm))
                elif ftype == 0o100000:
                    xa = xattrs.get((cino, "com.apple.decmpfs"))
                    if xa:
                        _, xdata = xa
                        rsrc = None
                        if (cino, "com.apple.ResourceFork") in xattrs:
                            rxf, rxdata = xattrs[(cino, "com.apple.ResourceFork")]
                            if rxf & 2:
                                rsrc = rxdata
                            else:
                                xobj, xsz = struct.unpack_from("<QQ", rxdata, 0)
                                rsrc = read_stream(xobj, xsz)
                        data = _decompress_decmpfs(xdata, rsrc)
                    else:
                        data = read_stream(priv_id, dsz)
                    dst.write_bytes(data)
                    os.chmod(dst, perm)
                    n_files += 1
                else:
                    die(f"unsupported file type {oct(ftype)} for {dst}")

        extract_dir(root_ino, out_dir)
        for dpath, perm in reversed(dir_modes):
            os.chmod(dpath, perm)
        os.chmod(out_dir, root_mode & 0o7777)
    print(f"extract-apfs-tree: extracted {n_files} file(s), {n_dirs} dir(s) from {args.apfs_subpath} -> {out_dir} (root mode={oct(root_mode & 0o7777)})")


def cmd_count_apfs_tree(args):
    img_path = Path(args.img_file)
    with img_path.open("rb") as f:
        dirents, children, inodes, _, _, _ = _load_apfs_fs(f, 0)
    root_ino = _resolve_apfs_path(dirents, args.apfs_subpath)
    _, root_mode, root_uid, root_gid, _ = inodes[root_ino]
    root_perm = root_mode & 0o7777
    n_files = 0
    n_dirs = 0
    non_root_owners = 0
    if root_uid != 0 or root_gid != 0:
        non_root_owners += 1

    def walk(dino: int):
        nonlocal n_files, n_dirs, non_root_owners
        for _, cino in children.get(dino, []):
            _, mode, uid, gid, _ = inodes[cino]
            if uid != 0 or gid != 0:
                non_root_owners += 1
            if (mode & 0o170000) == 0o040000:
                n_dirs += 1
                walk(cino)
            else:
                n_files += 1

    walk(root_ino)
    print(f"count-apfs-tree: {args.apfs_subpath}: files={n_files} dirs={n_dirs} root_mode={oct(root_perm)} root_owner={root_uid}:{root_gid} non_root_owners={non_root_owners}")
    if args.expect_files is not None and n_files != args.expect_files:
        die(f"expected {args.expect_files} files under {args.apfs_subpath}, found {n_files}")
    if args.expect_dirs is not None and n_dirs != args.expect_dirs:
        die(f"expected {args.expect_dirs} dirs under {args.apfs_subpath}, found {n_dirs}")
    if args.expect_mode is not None:
        want = int(args.expect_mode, 8)
        if root_perm != want:
            die(f"expected root mode {oct(want)} for {args.apfs_subpath}, found {oct(root_perm)}")
    if args.expect_root_owner and non_root_owners != 0:
        die(f"found {non_root_owners} non-0:0 inode(s) under {args.apfs_subpath}")


def cmd_compress_apfs(args):
    if sys.platform != "darwin":
        die("compress-apfs requires macOS (AppleFSCompression.framework)")
    target = Path(args.target_dir)
    min_bytes = args.min_bytes
    cf = ctypes.CDLL("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation")
    afc = ctypes.CDLL("/System/Library/PrivateFrameworks/AppleFSCompression.framework/AppleFSCompression")

    cf.CFStringCreateWithCString.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_uint32]
    cf.CFStringCreateWithCString.restype = ctypes.c_void_p
    cf.CFNumberCreate.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_void_p]
    cf.CFNumberCreate.restype = ctypes.c_void_p
    cf.CFDictionaryCreate.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_long, ctypes.c_void_p, ctypes.c_void_p]
    cf.CFDictionaryCreate.restype = ctypes.c_void_p
    cf.CFRelease.argtypes = [ctypes.c_void_p]

    afc.CreateCompressionQueue.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p]
    afc.CreateCompressionQueue.restype = ctypes.c_void_p
    afc.CompressFile.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_void_p]
    afc.CompressFile.restype = ctypes.c_int
    afc.FinishCompressionAndCleanUp.argtypes = [ctypes.c_void_p]
    afc.FinishCompressionAndCleanUp.restype = None

    kCFTypeDictionaryKeyCallBacks = ctypes.c_void_p.in_dll(cf, "kCFTypeDictionaryKeyCallBacks")
    kCFTypeDictionaryValueCallBacks = ctypes.c_void_p.in_dll(cf, "kCFTypeDictionaryValueCallBacks")
    kCFBooleanTrue = ctypes.c_void_p.in_dll(cf, "kCFBooleanTrue")

    k_type = cf.CFStringCreateWithCString(None, b"CompressionType", 0x08000100)
    k_force = cf.CFStringCreateWithCString(None, b"Force", 0x08000100)
    ctype_val = ctypes.c_int32(8)  # decmpfs type 8 (LZVN, matches stock BaseSystem dyld cache)
    v_type = cf.CFNumberCreate(None, 3, ctypes.byref(ctype_val))
    keys = (ctypes.c_void_p * 2)(k_type, k_force)
    vals = (ctypes.c_void_p * 2)(v_type, kCFBooleanTrue)
    opts = cf.CFDictionaryCreate(None, keys, vals, 2, ctypes.byref(kCFTypeDictionaryKeyCallBacks), ctypes.byref(kCFTypeDictionaryValueCallBacks))

    UF_COMPRESSED = 0x00000020
    candidates: list[tuple[Path, int, int, int]] = []
    if target.is_file():
        st = target.lstat()
        if (st.st_mode & 0o170000) == 0o100000 and st.st_size >= min_bytes and not (st.st_flags & UF_COMPRESSED):
            candidates.append((target, st.st_size, st.st_blocks * 512, st.st_mode & 0o7777))
    else:
        for root, _, files in os.walk(target):
            for fn in sorted(files):
                p = Path(root) / fn
                if p.is_symlink():
                    continue
                try:
                    st = p.lstat()
                except OSError:
                    continue
                if (st.st_mode & 0o170000) != 0o100000:
                    continue
                if st.st_size >= min_bytes and not (st.st_flags & UF_COMPRESSED):
                    candidates.append((p, st.st_size, st.st_blocks * 512, st.st_mode & 0o7777))

    before_bytes = sum(blk_b for _, _, blk_b, _ in candidates)
    # Temporarily add owner-write (0200) for read-only files (e.g. 0444 dyld caches), then restore.
    for p, _, _, orig_perm in candidates:
        if not (orig_perm & 0o200):
            os.chmod(p, orig_perm | 0o200)
    # Compress large files (>= 16 MiB) one-by-one so AppleFSCompression never needs
    # hundreds of MiB of concurrent temp space on a tight APFS container.
    large = [c for c in candidates if c[1] >= (16 << 20)]
    small = [c for c in candidates if c[1] < (16 << 20)]
    try:
        for p, _, _, _ in large:
            q = afc.CreateCompressionQueue(None, None, None, None, opts)
            if not q:
                die("AppleFSCompression CreateCompressionQueue returned NULL")
            afc.CompressFile(q, os.fsencode(str(p)), None)
            afc.FinishCompressionAndCleanUp(q)
        if small:
            q = afc.CreateCompressionQueue(None, None, None, None, opts)
            if not q:
                die("AppleFSCompression CreateCompressionQueue returned NULL")
            for p, _, _, _ in small:
                afc.CompressFile(q, os.fsencode(str(p)), None)
            afc.FinishCompressionAndCleanUp(q)
    finally:
        cf.CFRelease(opts)
        cf.CFRelease(v_type)
        cf.CFRelease(k_type)
        cf.CFRelease(k_force)
        for p, _, _, orig_perm in candidates:
            try:
                os.chmod(p, orig_perm)
            except OSError:
                pass

    after_bytes = 0
    compressed_cnt = 0
    for p, _, _, orig_perm in candidates:
        st = p.lstat()
        after_bytes += st.st_blocks * 512
        if st.st_flags & UF_COMPRESSED:
            compressed_cnt += 1
        if (st.st_mode & 0o7777) != orig_perm:
            os.chmod(p, orig_perm)
    saved_mb = (before_bytes - after_bytes) / (1024 * 1024)
    print(f"compress-apfs: {compressed_cnt}/{len(candidates)} file(s) compressed under {target} ({before_bytes / (1<<20):.1f} MiB -> {after_bytes / (1<<20):.1f} MiB, saved {saved_mb:.1f} MiB)")


# ---------- CLI ----------

def cmd_unpack(args):
    inp = Path(args.input_dir)
    prefix = Path(args.out_prefix)
    dmg = inp / "022-22253-021.dmg"
    tc_in = inp / "022-22253-021.dmg.aea.trustcache"
    rh_in = inp / "022-22253-021.dmg.aea.root_hash"
    for p in (dmg, tc_in, rh_in):
        if not p.is_file():
            die(f"missing expected BaseSystem input: {p}")

    out_img = Path(str(prefix) + ".img")
    out_tc = Path(str(prefix) + ".tc")
    out_rh = Path(str(prefix) + ".roothash")

    img_bytes, img_sha = unpack_udif_apfs(dmg, out_img)

    kind, desc, tc_mod = im4p_payload(tc_in)
    if kind != b"bstc":
        die(f"{tc_in}: expected IM4P kind bstc, got {kind!r}")
    ver, uid_b, cnt = struct.unpack_from("<I16sI", tc_mod, 0)
    if ver != 2 or len(tc_mod) != 24 + cnt * 24:
        die(f"{tc_in}: unexpected trustcache v{ver} len={len(tc_mod)} count={cnt}")
    tc_bundle = struct.pack("<II", 1, 8) + tc_mod
    parse_trust_bundle(tc_bundle)
    out_tc.write_bytes(tc_bundle)

    rh_kind, _, rh_data = im4p_payload(rh_in)
    out_rh.write_bytes(rh_data)

    print(f"img:      {out_img} ({img_bytes} bytes, {img_bytes // B} x 4 KiB blocks, sha256={img_sha})")
    print(f"tc:       {out_tc} ({len(tc_bundle)} bytes, v{ver}, {cnt} entries, uuid={uuid.UUID(bytes=uid_b)}, sha256={hashlib.sha256(tc_bundle).hexdigest()})")
    print(f"roothash: {out_rh} ({len(rh_data)} bytes, kind={rh_kind.decode()}, sha256={hashlib.sha256(rh_data).hexdigest()})")
    with out_img.open("rb") as f:
        inspect_apfs_container(f, 0, indent="  ")


def cmd_trustcache(args):
    base = Path(args.base_tc).read_bytes()
    items = collect_cdhashes([Path(p) for p in args.paths])
    bundle = build_trust_bundle(base, [h for _, h in items])
    out = Path(args.out_tc)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(bundle)
    # Self-verify immediately
    mods = parse_trust_bundle(out.read_bytes())
    all_h = {h for _, _, hs in mods for h in hs}
    for f, h in items:
        if h not in all_h:
            die(f"self-verification failed: missing CDHash for {f}")
    print(f"{out}: {len(mods)} module(s), +{len(items)} CDHash(es), total={sum(len(hs) for _, _, hs in mods)} entries, sha256={hashlib.sha256(bundle).hexdigest()}")
    for f, h in items:
        print(f"  + {h.hex()}  {f}")


def cmd_verify_tc(args):
    mods = parse_trust_bundle(Path(args.tc_file).read_bytes())
    all_h = {h for _, _, hs in mods for h in hs}
    items = collect_cdhashes([Path(p) for p in args.paths])
    missing = [(f, h) for f, h in items if h not in all_h]
    if missing:
        for f, h in missing:
            print(f"MISSING {h.hex()}  {f}", file=sys.stderr)
        die(f"{len(missing)} of {len(items)} CDHash(es) missing from {args.tc_file}")
    print(f"ok: {args.tc_file} ({len(mods)} modules, {len(all_h)} unique hashes) contains all {len(items)} CDHash(es)")
    for f, h in items:
        print(f"  ok {h.hex()}  {f}")


def cmd_inspect_apfs(args):
    p = Path(args.img_file)
    with p.open("rb") as f:
        gpt = parse_gpt(f)
        if gpt:
            print(f"GPT disk {p} ({p.stat().st_size} B) guid={gpt['disk_guid']} hdr_crc_ok={gpt['hdr_ok']} tab_crc_ok={gpt['tab_ok']}")
            if not (gpt["hdr_ok"] and gpt["tab_ok"]):
                die(f"{p}: GPT CRC check failed")
            for idx, tguid, uguid, s_lba, e_lba, name in gpt["parts"]:
                tname = GPT_GUID_NAMES.get(tguid, str(tguid))
                size_b = (e_lba - s_lba + 1) * SECTOR
                print(f"  part {idx}: name={name!r} type={tguid} ({tname}) lba={s_lba}..{e_lba} ({size_b} B) uuid={uguid}")
                if tguid in (GPT_GUID_APFS, GPT_GUID_APFS_ISC, GPT_GUID_APFS_RECOVERY):
                    inspect_apfs_container(f, s_lba * SECTOR, indent="    ")
        else:
            inspect_apfs_container(f, 0)


def cmd_patch_apfs(args):
    p = Path(args.img_file)
    role_map = {}
    for item in args.role or []:
        name, sep, val = item.partition("=")
        if not sep:
            die(f"invalid --role {item!r}, expected NAME=HEX")
        role_map[name] = int(val, 0)
    if args.max_fs is not None or role_map or args.root_owner:
        patch_apfs(p, args.max_fs, role_map, args.root_owner)
    if args.wrap_gpt_isc:
        out = Path(args.wrap_gpt_isc)
        wrap_gpt_isc(p, out)
        print(f"wrap-gpt-isc: wrote {out} ({out.stat().st_size} B, sha256={sha256_file(out)})")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)

    p_unp = sub.add_parser("unpack", help="unpack BaseSystem DMG, trustcache, and root_hash")
    p_unp.add_argument("input_dir")
    p_unp.add_argument("out_prefix")
    p_unp.set_defaults(func=cmd_unpack)

    p_tc = sub.add_parser("trustcache", help="prepend Mach-O CDHashes into XNU trust cache bundle")
    p_tc.add_argument("base_tc")
    p_tc.add_argument("out_tc")
    p_tc.add_argument("paths", nargs="+")
    p_tc.set_defaults(func=cmd_trustcache)

    p_vtc = sub.add_parser("verify-tc", help="verify trust cache contains all Mach-O CDHashes")
    p_vtc.add_argument("tc_file")
    p_vtc.add_argument("paths", nargs="+")
    p_vtc.set_defaults(func=cmd_verify_tc)

    p_ins = sub.add_parser("inspect-apfs", help="inspect GPT / APFS container and volume roles")
    p_ins.add_argument("img_file")
    p_ins.set_defaults(func=cmd_inspect_apfs)

    p_pat = sub.add_parser("patch-apfs", help="patch APFS max_fs, volume roles, root owner, or wrap GPT ISC")
    p_pat.add_argument("img_file")
    p_pat.add_argument("--max-fs", type=int)
    p_pat.add_argument("--role", action="append")
    p_pat.add_argument("--root-owner", action="store_true")
    p_pat.add_argument("--wrap-gpt-isc")
    p_pat.set_defaults(func=cmd_patch_apfs)

    p_ext = sub.add_parser("extract-apfs-tree", help="extract an APFS directory subtree offline (e.g. 0600 dslocal)")
    p_ext.add_argument("img_file")
    p_ext.add_argument("apfs_subpath")
    p_ext.add_argument("out_dir")
    p_ext.set_defaults(func=cmd_extract_apfs_tree)

    p_cnt = sub.add_parser("count-apfs-tree", help="verify file/dir count, mode, and owner of an APFS subtree offline")
    p_cnt.add_argument("img_file")
    p_cnt.add_argument("apfs_subpath")
    p_cnt.add_argument("--expect-files", type=int)
    p_cnt.add_argument("--expect-dirs", type=int)
    p_cnt.add_argument("--expect-mode")
    p_cnt.add_argument("--expect-root-owner", action="store_true")
    p_cnt.set_defaults(func=cmd_count_apfs_tree)

    p_cmp = sub.add_parser("compress-apfs", help="macOS-only: apply APFS decmpfs type 8 (LZVN) to files >= min-bytes")
    p_cmp.add_argument("target_dir")
    p_cmp.add_argument("--min-bytes", type=int, default=1 << 20)
    p_cmp.set_defaults(func=cmd_compress_apfs)

    args = ap.parse_args()
    args.func(args)


if __name__ == "__main__":
    main()
