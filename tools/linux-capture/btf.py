#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Minimal BTF reader (vmlinux + split module BTF) for checking kprobe fetchargs offline.

Usage (Mac or build host, no packages):
  PYTHONDONTWRITEBYTECODE=1 python3 -I btf.py DIR func NAME          # prototype of a function
  PYTHONDONTWRITEBYTECODE=1 python3 -I btf.py DIR struct NAME        # flattened layout (offsets in bytes, bitfields as bit@off)
  PYTHONDONTWRITEBYTECODE=1 python3 -I btf.py DIR offset NAME a.b.c  # byte offset and size of a member path
  PYTHONDONTWRITEBYTECODE=1 python3 -I btf.py DIR enum NAME          # enumerators (also finds a constant by name)
  PYTHONDONTWRITEBYTECODE=1 python3 -I btf.py DIR export > ath12k-btf-layouts.json   # the decoder's tables
DIR holds btf-vmlinux.bin, btf-ath12k.bin, btf-ath12k_wifi7.bin (raw /sys/kernel/btf/* copies from the tablet).
"""
import os
import struct
import sys

INT, PTR, ARRAY, STRUCT, UNION, ENUM, FWD, TYPEDEF, VOLATILE, CONST, RESTRICT, FUNC, FUNC_PROTO, VAR, DATASEC, FLOAT, \
    DECL_TAG, TYPE_TAG, ENUM64 = range(1, 20)
KIND_NAMES = {INT: "int", PTR: "ptr", ARRAY: "array", STRUCT: "struct", UNION: "union", ENUM: "enum", FWD: "fwd",
              TYPEDEF: "typedef", VOLATILE: "volatile", CONST: "const", RESTRICT: "restrict", FUNC: "func",
              FUNC_PROTO: "proto", VAR: "var", DATASEC: "datasec", FLOAT: "float", DECL_TAG: "decl_tag",
              TYPE_TAG: "type_tag", ENUM64: "enum64"}


class Type:
    __slots__ = ("id", "kind", "name", "size", "ref", "vlen", "kflag", "members", "extra", "btf")


class BTF:
    def __init__(self, path, base=None):
        data = open(path, "rb").read()
        magic, ver, flags, hlen, toff, tlen, soff, slen = struct.unpack_from("<HBBIIIII", data, 0)
        if magic != 0xEB9F:
            raise ValueError(f"{path}: not BTF")
        self.base = base
        self.strs = data[hlen + soff:hlen + soff + slen]
        self.str_base = base.total_str_len() if base else 0
        self.first_id = base.next_id() if base else 1
        self.local = []
        p, end = hlen + toff, hlen + toff + tlen
        tid = self.first_id
        while p < end:
            name_off, info, su = struct.unpack_from("<III", data, p)
            p += 12
            t = Type()
            t.id, t.kind, t.vlen, t.kflag = tid, (info >> 24) & 0x1F, info & 0xFFFF, info >> 31
            t.name = name_off
            t.size = t.ref = su
            t.members, t.extra, t.btf = [], None, self
            k = t.kind
            if k == INT:
                t.extra = struct.unpack_from("<I", data, p)[0]
                p += 4
            elif k == ARRAY:
                t.extra = struct.unpack_from("<III", data, p)
                p += 12
            elif k in (STRUCT, UNION):
                for _ in range(t.vlen):
                    t.members.append(struct.unpack_from("<III", data, p))
                    p += 12
            elif k == ENUM:  # kind_flag: signed values
                for _ in range(t.vlen):
                    n, v = struct.unpack_from("<Ii" if t.kflag else "<II", data, p)
                    t.members.append((n, v))
                    p += 8
            elif k == ENUM64:
                for _ in range(t.vlen):
                    n, lo, hi = struct.unpack_from("<III", data, p)
                    v = lo | hi << 32
                    t.members.append((n, v - (1 << 64) if t.kflag and v >> 63 else v))
                    p += 12
            elif k == FUNC_PROTO:
                for _ in range(t.vlen):
                    t.members.append(struct.unpack_from("<II", data, p))
                    p += 8
            elif k == VAR:
                p += 4
            elif k == DATASEC:
                p += 12 * t.vlen
            elif k == DECL_TAG:
                p += 4
            self.local.append(t)
            tid += 1
        self.slen = slen

    def total_str_len(self):
        return (self.base.total_str_len() if self.base else 0) + self.slen

    def next_id(self):
        return self.first_id + len(self.local)

    def s(self, off):
        if self.base and off < self.base.total_str_len():
            return self.base.s(off)
        off -= self.str_base
        e = self.strs.index(b"\0", off)
        return self.strs[off:e].decode()

    def t(self, tid):
        if tid == 0:
            return None
        if tid < self.first_id:
            return self.base.t(tid)
        return self.local[tid - self.first_id]


class Set:
    """vmlinux plus modules; module types resolved through their own split BTF."""

    def __init__(self, d):
        self.vm = BTF(os.path.join(d, "btf-vmlinux.bin"))
        self.mods = {}
        for m in ("ath12k", "ath12k_wifi7"):
            f = os.path.join(d, f"btf-{m}.bin")
            if os.path.exists(f):
                self.mods[m] = BTF(f, self.vm)

    def all(self):
        yield self.vm
        yield from self.mods.values()

    def find(self, name, kinds):
        out = []
        for b in self.all():
            for t in b.local:
                if t.kind in kinds and t.name and b.s(t.name) == name:
                    out.append(t)
        return out

    def struct(self, name):
        c = [t for t in self.find(name, (STRUCT, UNION)) if t.vlen or t.size]
        if not c:
            raise KeyError(f"no struct {name}")
        return c[0]

    def func(self, name):
        c = self.find(name, (FUNC,))
        if not c:
            raise KeyError(f"no func {name}")
        f = c[0]
        return f, f.btf.t(f.ref)


def resolve(t):
    while t is not None and t.kind in (TYPEDEF, VOLATILE, CONST, RESTRICT, TYPE_TAG):
        t = t.btf.t(t.ref)
    return t


def size_of(t):
    t = resolve(t)
    if t is None:
        return 0
    if t.kind in (INT, STRUCT, UNION, ENUM, ENUM64, FLOAT):
        return t.size
    if t.kind == PTR:
        return 8
    if t.kind == ARRAY:
        el, _, n = t.extra
        return size_of(t.btf.t(el)) * n
    return 0


def tname(t):
    if t is None:
        return "void"
    k = t.kind
    n = t.btf.s(t.name) if t.name else ""
    if k == PTR:
        return tname(t.btf.t(t.ref)) + " *"
    if k in (CONST, VOLATILE, RESTRICT, TYPE_TAG):
        return f"{KIND_NAMES[k]} " + tname(t.btf.t(t.ref))
    if k == ARRAY:
        el, _, cnt = t.extra
        return f"{tname(t.btf.t(el))}[{cnt}]"
    if k in (STRUCT, UNION):
        return f"{KIND_NAMES[k]} {n or '<anon>'}"
    if k in (ENUM, ENUM64):
        return f"enum {n or '<anon>'}"
    if k == FUNC_PROTO:
        return "fn(...)"
    return n or KIND_NAMES.get(k, "?")


def members(t):
    """(name, type, bit_offset, bitfield_size) of a struct/union."""
    for n, ty, off in t.members:
        if t.kflag:
            yield t.btf.s(n) if n else "", t.btf.t(ty), off & 0xFFFFFF, off >> 24
        else:
            yield t.btf.s(n) if n else "", t.btf.t(ty), off, 0


def flatten(t, base=0, prefix=""):
    for n, ty, boff, bsz in members(t):
        r = resolve(ty)
        full = prefix + n
        if r is not None and r.kind in (STRUCT, UNION) and (not n):
            yield from flatten(r, base + boff, prefix)
            continue
        yield full, ty, base + boff, bsz
        if r is not None and r.kind in (STRUCT, UNION) and n:
            yield from flatten(r, base + boff, full + ".")


def offset(t, path):
    """byte offset, size, bitfield (bitoff,bits) or None, final type for 'a.b.c' (anonymous members searched)."""
    cur, off = resolve(t), 0
    for part in path.split("."):
        hit = None
        for full, ty, boff, bsz in flatten(cur):
            if full == part:
                hit = (ty, boff, bsz)
                break
        if hit is None:
            raise KeyError(f"{tname(cur)} has no member {part}")
        ty, boff, bsz = hit
        off += boff
        last = (ty, bsz)
        cur = resolve(ty)
    ty, bsz = last
    if bsz:
        return off // 8, size_of(ty), (off, bsz), ty
    return off // 8, size_of(ty), None, ty


def enum_lookup(s, name):
    out = []
    for b in s.all():
        for t in b.local:
            if t.kind in (ENUM, ENUM64):
                tn = b.s(t.name) if t.name else "<anon>"
                if tn == name:
                    out.append((tn, [(b.s(n), v) for n, v in t.members]))
                else:
                    for n, v in t.members:
                        if b.s(n) == name:
                            out.append((tn, [(name, v)]))
    return out


EXPORT_ENUMS = ("wmi_tlv_cmd_id", "wmi_tlv_event_id", "wmi_tlv_tag", "wmi_tlv_pdev_param", "wmi_tlv_vdev_param",
                "wmi_peer_param", "htt_h2t_msg_type", "htt_t2h_msg_type", "hal_ring_type", "htt_srng_ring_type",
                "htt_srng_ring_id", "hal_tcl_encap_type", "hal_tcl_desc_type", "hal_encrypt_type", "wmi_vdev_type",
                "wmi_phy_mode", "hal_rx_buf_return_buf_manager", "hal_wbm_rel_src_module", "hal_wbm_tqm_rel_reason",
                "ath12k_htc_svc_id", "hal_srng_dir", "wmi_tlv_peer_flags", "wmi_tlv_peer_flags_ext")
EXPORT_STRUCTS = ("hal_tx_info", "hal_tcl_data_cmd", "hal_srng_params", "hal_tx_status", "hal_srng", "dp_link_desc_bank",
                  "dp_srng", "hal_wbm_idle_scatter_list")


def export(s, out):
    """JSON for the decoder: enums and flattened struct layouts (wmi_*, ath12k_wmi_*, htt_* and a few hal/dp ones)."""
    import hashlib
    import json
    d = {"btf_sha256": {}, "enums": {}, "structs": {}}
    for m, b in (("vmlinux", None), ("ath12k", None), ("ath12k_wifi7", None)):
        f = os.path.join(out, f"btf-{m}.bin")
        d["btf_sha256"][m] = hashlib.sha256(open(f, "rb").read()).hexdigest()
    for e in EXPORT_ENUMS:
        for tn, ms in enum_lookup(s, e):
            if tn == e:
                d["enums"][e] = {n: v for n, v in ms}
                break
    seen = set()
    for b in list(s.mods.values()):
        for t in b.local:
            if t.kind != STRUCT or not t.name or not t.vlen:
                continue
            n = b.s(t.name)
            if n in seen or not (n.startswith(("wmi_", "ath12k_wmi_", "htt_")) or n in EXPORT_STRUCTS):
                continue
            seen.add(n)
            fields = []
            for full, ty, boff, bsz in flatten(t):
                r = resolve(ty)
                if r is not None and r.kind in (STRUCT, UNION):
                    continue  # its members follow, flattened
                el = None
                if r is not None and r.kind == ARRAY:
                    el = size_of(r.btf.t(r.extra[0]))
                fields.append([full, boff // 8, size_of(ty), boff % 8 if bsz else 0, bsz, el or 0])
            d["structs"][n] = {"size": t.size, "fields": fields}
    return json.dumps(d, sort_keys=True, separators=(",", ":"))


def main(argv):
    if len(argv) >= 3 and argv[2] == "export":
        print(export(Set(argv[1]), argv[1]))
        return 0
    if len(argv) < 4:
        print(__doc__)
        return 2
    s = Set(argv[1])
    cmd, name = argv[2], argv[3]
    if cmd == "func":
        f, p = s.func(name)
        ret = p.btf.t(p.ref)
        args = ", ".join(f"{tname(p.btf.t(ty))} {p.btf.s(n) if n else ''}" for n, ty in p.members)
        print(f"{tname(ret)} {name}({args})   [{f.btf is s.vm and 'vmlinux' or 'module'}]")
    elif cmd == "struct":
        t = s.struct(name)
        print(f"{tname(t)} size {t.size}")
        for full, ty, boff, bsz in flatten(t):
            loc = f"{boff // 8:#06x}" if not bsz else f"{boff // 8:#06x} bit {boff % 8}+{bsz} (bitoff {boff})"
            print(f"  {loc}  {full}: {tname(ty)} ({size_of(ty)})")
    elif cmd == "offset":
        t = s.struct(name)
        o, sz, bf, ty = offset(t, argv[4])
        print(o, sz, bf, tname(ty))
    elif cmd == "enum":
        for tn, ms in enum_lookup(s, name):
            print(tn)
            for n, v in ms:
                print(f"  {n} = {v:#x}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
