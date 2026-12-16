#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Offline checks of ath12k-kprobe-capture.sh and decode-ath12k-trace.py (no tablet, no root).

  PYTHONDONTWRITEBYTECODE=1 python3 -I test-capture.py BTF_DIR [AWK ...]      (e.g. awk /usr/bin/mawk "busybox awk")

BTF_DIR holds btf-vmlinux.bin, btf-ath12k.bin, btf-ath12k_wifi7.bin and ath12k-filter-functions.txt (copied from the tablet).
1. Every probe: the function is in the module's BTF and traceable; the name form and the numeric form fetch the same
   thing (same argument, same chain of offsets); types match the BTF field sizes; arrays <= 64; argument strings <= 255;
   names <= 32; the event's printed line stays under 4096 bytes; $retval only on non-void functions.
2. The privacy filter (the script's --redact, with each AWK given, default plain "awk") on a synthetic trace: key bytes,
   bytes past each message's length, the network name, management frames and denied commands zeroed; the rest unchanged.
3. The decoder on the redacted synthetic trace: the expected names and fields come out.
"""
import importlib.util
import json
import os
import re
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
SCRIPT = os.path.join(HERE, "ath12k-kprobe-capture.sh")


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


btf = load("btf", os.path.join(HERE, "btf.py"))
dec = load("dec", os.path.join(HERE, "decode-ath12k-trace.py"))
FAIL = []


def check(cond, msg):
    if not cond:
        FAIL.append(msg)
        print("FAIL:", msg)


# ---------------------------------------------------------------- 1. probes against BTF
TYPES = {"u8": 1, "s8": 1, "x8": 1, "u16": 2, "s16": 2, "x16": 2, "u32": 4, "s32": 4, "x32": 4, "u64": 8, "s64": 8,
         "x64": 8}
PRINT_W = {"u8": 3, "s8": 4, "x8": 4, "u16": 5, "s16": 6, "x16": 6, "u32": 10, "s32": 11, "x32": 10, "u64": 20,
           "s64": 20, "x64": 18}


def split_arg(s):
    name, rest = s.split("=", 1)
    fetch, typ = rest.rsplit(":", 1)
    m = re.match(r"^(\w+)(?:\[(\d+)\])?$", typ)
    return name, fetch, m.group(1), int(m.group(2) or 0)


def canon_num(f):
    m = re.match(r"^([+-]?\d+)\((.*)\)$", f)
    if m:
        return canon_num(m.group(2)) + [("d", int(m.group(1)))]
    if f.startswith("$arg"):
        return [("arg", int(f[4:]))]
    if f == "$retval":
        return [("retval",)]
    raise ValueError(f"numeric form not understood: {f}")


def canon_btf(f, S, proto, params):
    """returns (ops, final field size or None)"""
    m = re.match(r"^([+-]?\d+)\((.*)\)$", f)
    if m:
        ops, _ = canon_btf(m.group(2), S, proto, params)
        return ops + [("d", int(m.group(1)))], None
    if f == "$retval":
        return [("retval",)], None
    if f.startswith("$arg"):
        return [("arg", int(f[4:]))], None
    parts = f.split("->")
    if parts[0] not in params:
        raise KeyError(f"{parts[0]} is not a parameter ({', '.join(params)})")
    idx = params.index(parts[0])
    ops = [("arg", idx + 1)]
    ty = proto.btf.t(proto.members[idx][1])
    size = btf.size_of(ty)
    for fld in parts[1:]:
        r = btf.resolve(ty)
        if r is None or r.kind != btf.PTR:
            raise TypeError(f"{f}: '->' on a non-pointer")
        st = btf.resolve(r.btf.t(r.ref))
        off, size, bf, ty = btf.offset(st, fld)
        check(bf is None, f"{f}: bitfield")
        ops.append(("d", off))
    return ops, size


def probes():
    out = subprocess.run(["sh", SCRIPT, "--print-probes"], capture_output=True, text=True, check=True).stdout
    for line in out.splitlines():
        if line.strip():
            yield line.split(";", 5)


def check_probes(bdir):
    S = btf.Set(bdir)
    traceable = set()
    ff = os.path.join(bdir, "ath12k-filter-functions.txt")
    if os.path.exists(ff):
        for l in open(ff):
            p = l.split()
            if len(p) >= 2:
                traceable.add((p[1].strip("[]"), p[0]))
    n = 0
    for kind, name, place, fbtf, fnum, filt in probes():
        n += 1
        mod, sym = place.split(":")
        check(len("l1_" + name) <= 32, f"{name}: event name too long")
        check(not traceable or (mod, sym) in traceable, f"{name}: {mod}:{sym} not in available_filter_functions")
        try:
            f, proto = S.func(sym)
        except KeyError:
            check(False, f"{name}: {sym} has no BTF")
            continue
        check(f.btf is S.mods.get(mod), f"{name}: {sym} is not in {mod}'s BTF")
        params = [proto.btf.s(pn) for pn, _ in proto.members]
        ret_void = proto.ref == 0
        num = dict((a[0], a[1:]) for a in map(split_arg, fnum.split()))
        names_num = [split_arg(a)[0] for a in fnum.split()]
        width = 60  # task, cpu, flags, timestamp, event name, location
        size = 0
        for a in fnum.split():
            check(len(a.split("=", 1)[1].rsplit(":", 1)[0]) <= 255, f"{name}: argument too long: {a}")
            an, fe, ty, cnt = split_arg(a)
            check(ty in TYPES, f"{name}.{an}: type {ty}")
            check(cnt <= 64, f"{name}.{an}: array of {cnt} > 64")
            ops = canon_num(fe)
            for o in ops:
                if o[0] == "arg":
                    check(1 <= o[1] <= len(params) and o[1] <= 8, f"{name}.{an}: $arg{o[1]} of {len(params)}")
                if o[0] == "retval":
                    check(kind == "r" and not ret_void, f"{name}.{an}: $retval on a void or entry probe")
            size += TYPES[ty] * max(cnt, 1)
            width += len(an) + 2 + (PRINT_W[ty] + 1) * max(cnt, 1)
        check(size <= 3000, f"{name}: record of {size} bytes")
        check(width < 4000, f"{name}: printed line about {width} characters (trace_seq is one page)")
        # arrays last (the redaction cuts the line at the first array of wmi/htc/wmirx/t2h)
        arr = [("[" in a.rsplit(":", 1)[1]) for a in fnum.split()]
        check(arr == sorted(arr), f"{name}: an array field before a scalar one")
        if not fbtf:
            # numeric only: the offsets are checked here by hand
            if name == "shadow":
                ab = S.struct("ath12k_base")
                check(btf.offset(ab, "hal.num_shadow_reg_configured")[0] == 41204, "shadow: count offset")
                o, sz, _, _ = btf.offset(ab, "hal.shadow_reg_addr")
                check((o, sz) == (41044, 160) and "+41044($arg1):x32[40]" in fnum, "shadow: register array")
                check(params[:3] == ["ab", "ring_type", "ring_num"], "shadow: parameters")
            else:
                check(False, f"{name}: numeric-only probe without a hand check")
            continue
        bt = [split_arg(a) for a in fbtf.split()]
        check([b[0] for b in bt] == names_num, f"{name}: the two forms name different fields")
        for an, fe, ty, cnt in bt:
            try:
                ops, fsize = canon_btf(fe, S, proto, params)
            except (KeyError, TypeError) as ex:
                check(False, f"{name}.{an}: {ex}")
                continue
            nfe, nty, ncnt = num[an]
            check(ops == canon_num(nfe), f"{name}.{an}: name form {fe} -> {ops} != numeric {nfe} -> {canon_num(nfe)}")
            check((ty, cnt) == (nty, ncnt), f"{name}.{an}: types differ ({ty}[{cnt}] vs {nty}[{ncnt}])")
            if fsize is not None and not cnt:
                check(fsize == TYPES[ty], f"{name}.{an}: field is {fsize} bytes, type {ty}")
            if not cnt and len(ops) == 1 and ops[0][0] == "arg":
                pty = btf.resolve(proto.btf.t(proto.members[ops[0][1] - 1][1]))
                ps = btf.size_of(pty)
                check(ps >= TYPES[ty] or pty.kind == btf.INT, f"{name}.{an}: parameter of {ps} bytes read as {ty}")
        if filt:
            for fld in re.findall(r"[a-z_]+(?=\s*[<>=!])", filt):
                check(fld in names_num, f"{name}: filter uses unknown field {fld}")
    print(f"probes: {n} checked against BTF")
    return n


# ---------------------------------------------------------------- 2. synthetic trace
def tlv(tag, body):
    return struct.pack("<I", tag << 16 | len(body)) + body


def words(b, n):
    b = b + b"\0" * (-len(b) % 4)
    w = list(struct.unpack(f"<{len(b) // 4}I", b))
    w += [0xDEADBEEF] * (n - len(w))  # what lies past the message in the skb's buffer
    return w[:n]


def arr(name, ws, fmt="0x%x"):
    return f"{name}={{{','.join(fmt % x for x in ws)}}}"


def line(ts, ev, loc, args, cpu=2, task="kworker/u16:3-1234"):
    return f"{task:>22s} [{cpu:03d}] d..1. {ts:12.6f}: {ev}: ({loc}) {args}"


def struct_bytes(L, sname, values):
    st = L["structs"][sname]
    b = bytearray(st["size"])
    for fname, off, size, bitoff, bitsz, el in st["fields"]:
        if fname in values:
            v = values[fname]
            b[off:off + size] = v if isinstance(v, bytes) else v.to_bytes(size, "little")
    return bytes(b)


def synth(L):
    E = L["enums"]
    tag = E["wmi_tlv_tag"]
    cmd = E["wmi_tlv_cmd_id"]
    evt = E["wmi_tlv_event_id"]
    ssid = b"tnet-home5"
    mac_ap = bytes.fromhex("aabbccddeeff")
    lines = ["# tracer: nop", "#"]
    ts = 100.0

    def nxt():
        nonlocal ts
        ts += 0.001
        return ts

    def wmi(cid, payload, eid=1):
        t = nxt()
        w = words(payload, 256)
        a = f"eid={eid} cmd={cid:#x} len={len(payload)} " + " ".join(arr(f"d{i}", w[64 * i:64 * i + 64]) for i in range(4))
        lines.append(line(t, "l1_wmi", "ath12k_wmi_cmd_send+0x0/0x1c8 [ath12k]", a))
        if len(payload) > 1024:
            w2 = words(payload[1024:], 256)
            lines.append(line(t, "l1_wmi_x", "ath12k_wmi_cmd_send+0x0/0x1c8 [ath12k]",
                              f"cmd={cid:#x} len={len(payload)} " + " ".join(arr(f"e{i}", w2[64 * i:64 * i + 64]) for i in range(4))))
        hdr = struct.pack("<I", cid)
        wh = words(hdr + payload, 64)
        lines.append(line(t + 0.000001, "l1_htc", "ath12k_htc_send+0x0/0x1f0 [ath12k]",
                          f"eid={eid} len={len(payload) + 4} " + arr("d0", wh)))
        lines.append(line(t + 0.000002, "l1_htc_ret", "ath12k_wmi_cmd_send_nowait+0x88/0x100 [ath12k] <- ath12k_htc_send",
                          f"ret=0 eid={eid}"))
        lines.append(line(t + 0.000003, "l1_wmi_ret", "ath12k_mac_x+0x1c/0x40 [ath12k] <- ath12k_wmi_cmd_send",
                          f"ret=0 cmd={cid:#x}"))

    def wmirx(eid_, payload):
        b = struct.pack("<I", eid_) + payload
        w = words(b, 128)
        lines.append(line(nxt(), "l1_wmirx", "ath12k_wmi_op_rx+0x0/0x2a0 [ath12k]",
                          f"len={len(b)} " + arr("d0", w[:64]) + " " + arr("d1", w[64:])))

    lines.append(line(nxt(), "tracing_mark_write", "", "L1 bind 0000:01:00.0", task="sh-999").replace("() ", ""))
    # WMI_INIT with resource config
    rc = struct_bytes(L, "ath12k_wmi_resource_config_params", {"num_vdevs": 4, "num_peers": 0x21, "flags2": 0x200 | 2 << 4,
                                                                "host_service_flags": 0x10})
    init = struct_bytes(L, "wmi_init_cmd", {"num_host_mem_chunks": 0})
    wmi(cmd["WMI_INIT_CMDID"], tlv(tag["WMI_TAG_INIT_CMD"], init[4:]) + tlv(tag["WMI_TAG_RESOURCE_CONFIG"], rc[4:]))
    # HTT version request and SRNG set-up (on the HTT endpoint 2)
    for msg in (struct.pack("<II", 0, 1 | 4 << 8 | 2 << 16),
                struct.pack("<13I", 0xB | 0 << 8 | 0 << 16 | 1 << 24, 0x20100000, 0, 2048 | 8 << 16, 0x20000040, 0,
                            0, 0, 0x17a00040, 0, 5, 1 | 32 << 16, 0)):
        lines.append(line(nxt(), "l1_htc", "ath12k_htc_send+0x0/0x1f0 [ath12k]",
                          f"eid=2 len={len(msg)} " + arr("d0", words(msg, 64))))
    wmirx(evt["WMI_VDEV_START_RESP_EVENTID"], tlv(tag["WMI_TAG_VDEV_START_RESPONSE_EVENT"], struct.pack("<8I", 0, 0, 0, 0, 0, 2, 1, 0)))
    # vdev create, set param, start scan with the network name, peer assoc
    vc = struct_bytes(L, "wmi_vdev_create_cmd", {"vdev_id": 0, "vdev_type": 2, "vdev_macaddr.addr": bytes.fromhex("020304050607")})
    wmi(cmd["WMI_VDEV_CREATE_CMDID"], tlv(tag["WMI_TAG_VDEV_CREATE_CMD"], vc[4:]))
    sp = struct_bytes(L, "wmi_vdev_set_param_cmd", {"vdev_id": 0, "param_id": 0x30, "param_value": 2})
    wmi(cmd["WMI_VDEV_SET_PARAM_CMDID"], tlv(tag["WMI_TAG_VDEV_SET_PARAM_CMD"], sp[4:]))
    scan = tlv(tag["WMI_TAG_START_SCAN_CMD"], b"\x11" * 156) + tlv(tag["WMI_TAG_ARRAY_FIXED_STRUCT"],
                                                                   struct.pack("<I", len(ssid)) + ssid.ljust(32, b"\0"))
    scan += tlv(tag["WMI_TAG_ARRAY_UINT32"], b"\x22" * 1100)
    wmi(cmd["WMI_START_SCAN_CMDID"], scan)
    pa = struct_bytes(L, "wmi_peer_assoc_complete_cmd", {"peer_macaddr.addr": mac_ap, "peer_flags": 0x1 | 0x4,
                                                         "peer_nss": 1, "peer_phymode": 1, "peer_new_assoc": 1})
    wmi(cmd["WMI_PEER_ASSOC_CMDID"], tlv(tag["WMI_TAG_PEER_ASSOC_COMPLETE_CMD"], pa[4:]))
    # install key: the key must not survive
    ik = struct_bytes(L, "wmi_vdev_install_key_cmd", {"vdev_id": 0, "peer_macaddr.addr": mac_ap, "key_len": 16,
                                                      "key_cipher": 4})
    key = b"SECRETKEYBYTES!!"
    wmi(cmd["WMI_VDEV_INSTALL_KEY_CMDID"], tlv(tag["WMI_TAG_VDEV_INSTALL_KEY_CMD"], ik[4:]) + tlv(tag["WMI_TAG_ARRAY_BYTE"], key))
    wmi(cmd["WMI_GTK_OFFLOAD_CMDID"], tlv(tag["WMI_TAG_GTK_OFFLOAD_CMD"], b"KEKKEKKEKKEKKEKK" + b"KCKKCKKCKKCKKCKK"))
    # a management frame (beacon with the network name) in WMI_MGMT_RX
    frame = bytes.fromhex("80000000ffffffffffff") + mac_ap + mac_ap + b"\0\0" + b"\0" * 12 + bytes([0, len(ssid)]) + ssid
    wmirx(evt["WMI_MGMT_RX_EVENTID"], tlv(tag["WMI_TAG_MGMT_RX_HDR"], b"\x33" * 40) + tlv(tag["WMI_TAG_ARRAY_BYTE"], frame))
    # peer map v2
    pm = struct.pack("<IIII", 0x1E | 0 << 8 | 3 << 16, int.from_bytes(mac_ap[:4], "little"),
                     int.from_bytes(mac_ap[4:], "little") | 22 << 16, 6)
    lines.append(line(nxt(), "l1_t2h", "ath12k_dp_htt_htc_t2h_msg_handler+0x0/0x3a0 [ath12k]",
                      f"len=16 " + arr("d0", words(pm, 16))))
    lines.append(line(nxt(), "l1_t2h", "ath12k_dp_htt_htc_t2h_msg_handler+0x0/0x3a0 [ath12k]",
                      f"len=24 " + arr("d0", words(bytes([0xB]) + b"\0\0\0" + b"MICHAELKEYBYTES!" + b"\0" * 4, 16))))
    # rings, shadow, idle link, bank, TX
    lines.append(line(nxt(), "l1_hal_srng", "ath12k_hal_srng_setup+0x0/0x300 [ath12k]",
                      "rtype=5 num=0 mac_id=0 " + arr("prm", [0x20100000, 0, 0, 0, 512, 0, 0, 0, 0, 0, 0, 0, 0x17a00040, 0, 0, 0, 5, 0])))
    lines.append(line(nxt(), "l1_hal_srng_ret", "ath12k_dp_srng_setup+0x100/0x200 [ath12k] <- ath12k_hal_srng_setup",
                      "ret=16 rtype=5 num=0 mac_id=0"))
    mem = 0xFFFF800088000000
    hs = bytearray(160)
    hs[0] = 16
    struct.pack_into("<Q", hs, 8, 0x20100000)
    struct.pack_into("<I", hs, 24, 512)
    struct.pack_into("<I", hs, 36, 8)
    struct.pack_into("<I", hs, 0x54, TCL + 0x900)
    struct.pack_into("<I", hs, 0x58, TCL + 0x2000)
    struct.pack_into("<Q", hs, 0x78, 0xFFFF0000DEAD0000)
    struct.pack_into("<Q", hs, 0x88, mem + 0x8FC)
    lines.append(line(nxt(), "l1_src_init", "ath12k_wifi7_hal_srng_src_hw_init+0x0/0x200 [ath12k_wifi7]",
                      f"mem={mem:#x} " + arr("s", list(struct.unpack("<20Q", hs)))))
    regs = [TCL + 0x2000] + [0] * 39
    lines.append(line(nxt(), "l1_shadow", "ath12k_hal_srng_shadow_config+0x60/0x90 [ath12k] <- ath12k_wifi7_hal_srng_update_shadow_config",
                      "ret=0 rtype=5 num=0 n=1 " + arr("regs", regs)))
    lines.append(line(nxt(), "l1_w32", "ath12k_pci_write32+0x0/0x180 [ath12k]", f"off={TCL + 0x900:#x} val=0x20100000"))
    lines.append(line(nxt(), "l1_link_desc", "ath12k_dp_link_desc_setup+0x0/0x2c0 [ath12k]",
                      "rtype=11 n=8192 ring_id=72 ents=8192 esz=2 base=0x20200000"))
    for i in range(3):
        lines.append(line(nxt(), "l1_link_addr", "ath12k_wifi7_hal_set_link_desc_addr+0x0/0x30 [ath12k_wifi7]",
                          f"desc={0xFFFF800090000000 + 8 * i:#x} cookie={((8191 - i + 0x4000) << 3):#x} paddr={0x20400000 + 128 * i:#x} rbm=1"))
    lines.append(line(nxt(), "l1_link_desc_ret", "ath12k_dp_setup+0x200/0x400 [ath12k] <- ath12k_dp_link_desc_setup",
                      "ret=0 rtype=11 " + arr("banks", [0, 0, 0x203ffff80, 0x20400000, 0x100080] + [0] * 35)))
    lines.append(line(nxt(), "l1_bank_cfg", "ath12k_dp_tx_get_bank_profile+0x50/0x100 [ath12k] <- ath12k_wifi7_dp_tx_get_vdev_bank_config",
                      "cfg=0x4a04 vdev=0"))
    lines.append(line(nxt(), "l1_bank_wr", "ath12k_wifi7_hal_tx_configure_bank_register+0x0/0x20 [ath12k_wifi7]", "cfg=0x4a04 bank=0"))
    lines.append(line(nxt(), "l1_dp_tx", "ath12k_wifi7_dp_tx+0x0/0x900 [ath12k_wifi7]", "len=135 proto=0x8e88 vdev=0 mcast=0"))
    desc = [0x20800000, 0x00001500, 0, 0x00010000, 0x87, 0x1, 0x00600016, 0]
    ti = list(struct.unpack("<16I", struct_bytes(L, "hal_tx_info", {"meta_data_flags": 1, "rbm_id": 5, "desc_id": 1,
                                                                     "encap_type": 2, "data_len": 135, "bss_ast_idx": 22,
                                                                     "bss_ast_hash": 6})))
    lines.append(line(nxt(), "l1_tcl", "ath12k_wifi7_dp_tx+0x3a0/0x900 [ath12k_wifi7] <- ath12k_wifi7_hal_tx_cmd_desc_setup",
                      arr("desc", desc) + " " + arr("ti", ti)))
    lines.append(line(nxt(), "l1_dp_tx_ret", "ath12k_wifi7_mac_op_tx+0x200/0x400 [ath12k_wifi7] <- ath12k_wifi7_dp_tx", "ret=0"))
    lines.append(line(nxt(), "l1_tx_comp", "ath12k_wifi7_dp_tx_complete_msdu+0x0/0x300 [ath12k_wifi7]",
                      "ring=0 " + arr("ts", [3, 0, 0x30, 0, 0x1234, 1, 0, 0, 0, 0, 0])))
    lines.append(line(nxt(), "tracing_mark_write", "", "L1 end", task="sh-999").replace("() ", ""))
    return lines, ssid, key


TCL = 0xA44000


def run_awk(awk, raw, ssid, macs=""):
    prog = subprocess.run(["sh", SCRIPT, "--redact-program"], capture_output=True, text=True, check=True).stdout
    keycut = re.search(r"^KEYCUT=(\d+)$", open(SCRIPT).read(), re.M).group(1)
    return subprocess.run(awk.split() + ["-v", f"KEYCUT={keycut}", prog], input=raw, capture_output=True, text=True,
                          env=dict(os.environ, L1_SSID_HEX=ssid.hex(), L1_MAC_HEX=macs))


def blob_of(red):
    blob = b""
    for l in red.splitlines():
        for nm, body in re.findall(r" (d\d|e\d)=\{([^}]*)\}", l):
            blob += b"".join(struct.pack("<I", int(x, 0) & 0xFFFFFFFF) for x in body.split(",") if x)
    return blob


def check_failclosed(L, awk):
    """malformed and edge-case lines: nothing sensitive may survive"""
    key = b"SECRETKEYBYTES!!"
    tag = L["enums"]["wmi_tlv_tag"]
    ik = struct_bytes(L, "wmi_vdev_install_key_cmd", {"key_len": 16})
    payload = tlv(tag["WMI_TAG_VDEV_INSTALL_KEY_CMD"], ik[4:]) + tlv(tag["WMI_TAG_ARRAY_BYTE"], key)
    w = words(payload, 256)
    loc = "ath12k_wmi_cmd_send+0x0/0x1c8 [ath12k]"
    full = " ".join(arr(f"d{i}", w[64 * i:64 * i + 64]) for i in range(4))
    cases = {
        "no d0": line(1.0, "l1_wmi", loc, f"eid=1 cmd=0x5009 len={len(payload)} " + full.split(" ", 1)[1]),
        "no cmd": line(1.1, "l1_wmi", loc, f"eid=1 len={len(payload)} " + full),
        "bad cmd": line(1.2, "l1_wmi", loc, f"eid=1 cmd=5009 len={len(payload)} " + full),
        "short array": line(1.3, "l1_wmi", loc, f"eid=1 cmd=0x5009 len={len(payload)} " + arr("d0", w[:63]) + " "
                            + " ".join(arr(f"d{i}", w[64 * i:64 * i + 64]) for i in range(1, 4))),
        "no len": line(1.4, "l1_wmi", loc, f"eid=1 cmd=0x5009 " + full),
        "unknown event": line(1.5, "l1wmi", loc, f"eid=1 cmd=0x5009 len={len(payload)} " + full),
        "unknown l1 event": line(1.55, "l1_unknown", loc, f"eid=1 cmd=0x5009 len={len(payload)} " + full),
        "task name l1_tcl": line(1.6, "l1_wmi", loc, f"eid=1 cmd=0x5009 len={len(payload)} " + full, task=": l1_tcl: -77"),
        "task name cmd": line(1.65, "l1_wmi", loc, f"eid=1 cmd=0x5009 len={len(payload)} " + full, task=" cmd=0x1 -78"),
        "task name anchor": line(1.7, "l1_wmi", loc, f"eid=1 cmd=0x5009 len={len(payload)} " + full, task="1.1: l1_tcl: (-79"),
        "extra array": line(1.6, "l1_htc", "ath12k_htc_send+0x0/0x1f0 [ath12k]", f"eid=1 len={len(payload) + 4} "
                            + arr("d0", words(struct.pack("<I", 0x5009) + payload, 64)) + " " + arr("d1", w[:64])),
    }
    for nm, l in cases.items():
        r = run_awk(awk, l + "\n", b"tnet-home5")
        valid = nm.startswith("task name")  # well-formed lines: they must be redacted, not dropped
        check(key not in blob_of(r.stdout) and (valid or "0x" not in r.stdout.split(":", 3)[-1].replace(" l1_", "")),
              f"{awk}: fail-closed case '{nm}' kept data: {r.stdout[:120]}")
    # a 2-byte network name: only as an information element / wmi_ssid; a 10-byte one cut at the 1024-byte block edge
    short = b"Hi"
    body = b"\x11" * 30 + b"\x00\x02" + short + b"\x22" * 4 + struct.pack("<I", 2) + short + b"\x33" * 6
    l = line(2.0, "l1_wmi", loc, f"eid=1 cmd=0x3001 len={len(body)} " + " ".join(arr(f"d{i}", words(body, 256)[64 * i:64 * i + 64]) for i in range(4)))
    out = blob_of(run_awk(awk, l + "\n", short).stdout)
    check(b"\x00\x02Hi" not in out and struct.pack("<I", 2) + b"Hi" not in out, f"{awk}: a 2-byte network name survived")
    ssid = b"tnet-home5"
    body = b"\x44" * 1020 + ssid + b"\x55" * 40
    ws = words(body, 512)
    l1 = line(3.0, "l1_wmi", loc, f"eid=1 cmd=0x3001 len={len(body)} " + " ".join(arr(f"d{i}", ws[64 * i:64 * i + 64]) for i in range(4)))
    l2 = line(3.0, "l1_wmi_x", loc, f"cmd=0x3001 len={len(body)} " + " ".join(arr(f"e{i}", ws[256 + 64 * i:256 + 64 * i + 64]) for i in range(4)))
    out = blob_of(run_awk(awk, l1 + "\n" + l2 + "\n", ssid).stdout)
    check(b"tnet" not in out and b"home5" not in out, f"{awk}: a network name cut at the 1024-byte edge survived")
    # a 2-byte name whose IE length byte ends block 1 and whose bytes start block 2
    body = b"\x44" * 1022 + b"\x00\x02" + short + b"\x55" * 40
    ws = words(body, 512)
    l1 = line(4.0, "l1_wmi", loc, f"eid=1 cmd=0x3001 len={len(body)} " + " ".join(arr(f"d{i}", ws[64 * i:64 * i + 64]) for i in range(4)))
    l2 = line(4.0, "l1_wmi_x", loc, f"cmd=0x3001 len={len(body)} " + " ".join(arr(f"e{i}", ws[256 + 64 * i:256 + 64 * i + 64]) for i in range(4)))
    out = blob_of(run_awk(awk, l1 + "\n" + l2 + "\n", short).stdout)
    check(out[1024:1026] != short, f"{awk}: a 2-byte name at the start of the second block survived")
    # the IE's 00 ends block 1, "02 Hi" starts block 2
    body = b"\x44" * 1023 + b"\x00\x02" + short + b"\x55" * 40
    ws = words(body, 512)
    l1 = line(5.0, "l1_wmi", loc, f"eid=1 cmd=0x3001 len={len(body)} " + " ".join(arr(f"d{i}", ws[64 * i:64 * i + 64]) for i in range(4)))
    l2 = line(5.0, "l1_wmi_x", loc, f"cmd=0x3001 len={len(body)} " + " ".join(arr(f"e{i}", ws[256 + 64 * i:256 + 64 * i + 64]) for i in range(4)))
    out = blob_of(run_awk(awk, l1 + "\n" + l2 + "\n", short).stdout)
    check(out[1025:1027] != short, f"{awk}: a 2-byte name after a split IE prefix survived")


def check_names(L, awk):
    """network names other than the joined one: masked by the list, and zeroed in their fields whatever their name"""
    tag = L["enums"]["wmi_tlv_tag"]
    loc = "ath12k_wmi_cmd_send+0x0/0x1c8 [ath12k]"

    def one(cmd, payload, names):
        w = words(payload, 256)
        l = line(6.0, "l1_wmi", loc, f"eid=1 cmd={cmd:#x} len={len(payload)} " + " ".join(arr(f"d{i}", w[64 * i:64 * i + 64]) for i in range(4)))
        prog = subprocess.run(["sh", SCRIPT, "--redact-program"], capture_output=True, text=True, check=True).stdout
        r = subprocess.run(awk.split() + ["-v", "KEYCUT=108", prog], input=l + "\n", capture_output=True, text=True,
                           env=dict(os.environ, L1_SSID_HEX=" ".join(n.hex() for n in names)))
        return blob_of(r.stdout)
    other = b"NeighbourNet"
    vs = struct_bytes(L, "wmi_vdev_start_request_cmd", {"ssid.ssid_len": 9, "ssid.ssid": b"Unlisted9".ljust(32, b"\0")})
    out = one(0x5003, tlv(tag["WMI_TAG_VDEV_START_REQUEST_CMD"], vs[4:]), [b"tnet-home5"])
    check(b"Unlisted9" not in out and out[24] == 9, f"{awk}: VDEV_START's name field not zeroed (or its length lost)")
    ms = struct_bytes(L, "wmi_mgmt_send_cmd", {"frame_len": 40})
    frame = bytes.fromhex("00000000") + bytes.fromhex("a1b2c3d4e5f6") * 3 + b"\0\0" + b"\x31\x04\x0a\x00" + b"\x00\x09Unlisted9"
    out = one(0x7008, tlv(tag["WMI_TAG_MGMT_TX_SEND_CMD"], ms[4:]) + tlv(tag["WMI_TAG_ARRAY_BYTE"], frame), [b"tnet-home5"])
    check(b"Unlisted9" not in out and b"\x31\x04" not in out, f"{awk}: MGMT_TX frame body not zeroed")
    check(bytes.fromhex("a1b2c3d4e5f6") not in out, f"{awk}: MGMT_TX frame addresses not zeroed")
    scan = tlv(tag["WMI_TAG_START_SCAN_CMD"], b"\0" * 156) + tlv(tag["WMI_TAG_ARRAY_UINT32"], struct.pack("<2I", 2412, 2437)) \
        + tlv(tag["WMI_TAG_ARRAY_FIXED_STRUCT"], struct.pack("<I", 9) + b"Unlisted9".ljust(32, b"\0"))
    out = one(0x3001, scan, [b"tnet-home5"])
    check(b"Unlisted9" not in out and struct.pack("<2I", 2412, 2437) in out, f"{awk}: START_SCAN names not zeroed or channels lost")
    out = one(0x6005, b"\x11" * 40 + other + b"\x22" * 20, [b"tnet-home5", other])
    check(other not in out, f"{awk}: a second saved network's name survived")


def check_redaction(L, awk):
    lines, ssid, key = synth(L)
    raw = "\n".join(lines) + "\n"
    r = run_awk(awk, raw, ssid, "aabbccddeeff 020304050607")
    check(r.returncode == 0, f"{awk}: redaction exit {r.returncode}: {r.stderr}")
    red = r.stdout
    print(f"redaction ({awk}): {r.stderr.strip()}")
    blob = b""
    for l in red.splitlines():
        for nm, body in re.findall(r" (d\d|e\d|regs|desc|ti|s|banks|prm|ts)=\{([^}]*)\}", l):
            ws = [int(x, 0) for x in body.split(",") if x]
            blob += b"".join(struct.pack("<Q" if nm in ("s", "banks") else "<I", w & (0xFFFFFFFFFFFFFFFF if nm in ("s", "banks") else 0xFFFFFFFF)) for w in ws)
    check(key not in blob and b"SECRETKEY" not in blob, f"{awk}: install key bytes survived")
    check(b"KEKKEK" not in blob and b"KCKKCK" not in blob, f"{awk}: GTK offload bytes survived")
    check(b"MICHAELKEY" not in blob, f"{awk}: HTT SEC_IND bytes survived")
    check(ssid not in blob, f"{awk}: the network name survived")
    check(bytes.fromhex("aabbccddeeff") not in blob and bytes.fromhex("020304050607") not in blob, f"{awk}: a known MAC survived")
    check(bytes.fromhex("020000000001") in blob and bytes.fromhex("020000000002") in blob, f"{awk}: MAC pseudonyms missing")
    # a known address equal to a would-be pseudonym: never produced as a pseudonym, and itself replaced
    one = "\n".join(l for l in lines if " l1_t2h: " in l)
    out2 = blob_of(run_awk(awk, one + "\n", ssid, "020000000001 aabbccddeeff").stdout)
    check(bytes.fromhex("aabbccddeeff") not in out2 and bytes.fromhex("020000000001") not in out2, f"{awk}: pseudonym collision")
    # a known address rebuilt across two replacements (pseudonym tail + next bytes): the payload is dropped
    probe = bytes.fromhex("0b000000") + bytes.fromhex("112233445566") + bytes.fromhex("0000000000")
    tw = words(probe, 16)
    lt = line(7.0, "l1_t2h", "ath12k_dp_htt_htc_t2h_msg_handler+0x0/0x3a0 [ath12k]", f"len={len(probe)} " + arr("d0", tw))
    r = run_awk(awk, lt + "\n", ssid, "112233445566 000001000000")
    out3 = blob_of(r.stdout)
    check(bytes.fromhex("112233445566") not in out3 and bytes.fromhex("000001000000") not in out3,
          f"{awk}: a known address survived or was rebuilt")
    # a known address in a non-payload probe's arrays (here a TX descriptor): that line keeps only its header
    lt = line(7.1, "l1_tcl", "ath12k_wifi7_dp_tx+0x3a0/0x900 [ath12k_wifi7] <- ath12k_wifi7_hal_tx_cmd_desc_setup",
              arr("desc", [0x44332211, 0x6655, 0, 0, 0, 0, 0, 0]) + " " + arr("ti", [0] * 16))
    r = run_awk(awk, lt + "\n", ssid, "112233445566")
    check("REDACTED-UNPARSED" in r.stdout and "0x44332211" not in r.stdout, f"{awk}: a MAC in a descriptor array survived")
    # a comment line after the first event (a task name with a newline), and a 64-bit scalar holding a known address
    ev = line(7.3, "l1_w32", "ath12k_pci_write32+0x0/0x180 [ath12k]", "off=0xa44000 val=0x1")
    r = run_awk(awk, ev + "\n#SecretSSID\n", ssid, "112233445566")
    check("SecretSSID" not in r.stdout, f"{awk}: a comment line after the events was kept")
    r = run_awk(awk, "#SecretWifi\n" + ev + "\n", ssid, "112233445566")
    check("SecretWifi" not in r.stdout, f"{awk}: a comment line before the events was kept")
    for bad2 in ("x: tracing_mark_write: SecretNet-5 [001] d..1. 1.0: l1_w32: (a) off=0x1 val=0x1",
                 "task-5 [001] d..1. 1.0: tracing_mark_write: L1 interface state: secretnet",
                 "task-5 [001] d..1. 1.0: l1_unknown: (foo) SecretNet aa:bb:cc:dd:ee:ff",
                 "task-5 [001] d..1. 1.0: l1_w32: (ath12k_pci_write32+0x0/0x10 [ath12k]) off=0x1 note=SecretNet",
                 "task-5 [001] d..1. 1.0: l1_w32: (SecretNet aa:bb:cc:dd:ee:ff)",
                 "task-5 [001] d..1. 1.0: l1_w32: (x) SecretNet=1 off=0x1",
                 "task-5 [001] d..1. 1.0: l1_tcl: (x) desc={52564224,21828} ti={0x0}",
                 "task-5 [001] d..1. 1.0: l1_link_addr: (x) desc=0x1 cookie=0x2 paddr=112516402455057 rbm=1",
                 "task-5 [001] d..1. 1.0: l1_112233445566: (x) off=0x1",
                 "task-5 [001] 112233445566 1.0: l1_w32: (x) off=0x1 val=0x1",
                 "task-5 [001] d..1. 1.0: l1_idle_list: (x) nsbufs=1 tot=1 end=1 sbuf=112233445566",
                 "task-5 [001] d..1. 1.0: l1_w32: (x) off=0x1 off=0x112233445566 val=0x1",
                 "task-5 [001] d..1. 1.0: l1_link_addr: (x) desc=0x1 cookie=0x2 paddr=0x112233445566 rbm=1",
                 "task-5 [001] d..1. 1.0: l1_link_desc_ret: (x) ret=0 rtype=11 banks={" + ",".join(["0x1112233445566"] + ["0x0"] * 39) + "}"):
        r = run_awk(awk, bad2 + "\n", ssid, "112233445566")
        check(not re.search(r"SecretNet|secretnet|112233445566|112516402455057|52564224", r.stdout), f"{awk}: kept: {bad2[:60]}")
    r = run_awk(awk, "task-5 [001] d..1. 1.0: l1_link_desc_ret: (x) ret=0 rtype=11 banks={" + ",".join(["0x1024024024024024"] + ["0x0"] * 39) + "}\n", ssid, "024024024024")
    check("1024024024024024" not in r.stdout, f"{awk}: a MAC found only at its second occurrence was kept")
    # a known MAC in reverse byte order in a payload, and one split across two printed words
    for words_ in ([0x44332211, 0x00006655], [0x02aabbcc, 0xddee1122]):
        pl = b"".join(struct.pack("<I", w) for w in words_)
        wq = words(pl, 256)
        r = run_awk(awk, line(7.99, "l1_wmi", "ath12k_wmi_cmd_send+0x0/0x1c8 [ath12k]", f"eid=1 cmd=0x5005 len={len(pl)} "
                              + " ".join(arr(f"d{i}", wq[64 * i:64 * i + 64]) for i in range(4))) + "\n", ssid, "665544332211 aabbccddee11")
        digits = re.sub(r"[^0-9a-f]", "", r.stdout.lower().replace("0x", ""))
        check(bytes.fromhex("112233445566") not in blob_of(r.stdout), f"{awk}: a MAC in reverse byte order kept in a payload")
        check("665544332211" not in digits and "112233445566" not in digits and "aabbccddee11" not in digits and "11eeddccbbaa" not in digits,
              f"{awk}: a MAC in reverse order or across words was kept")
    bad = "task-5 [001] d..1. 1.0: l1_w32: off=0xa44000 val=0x665544332211"   # no probe location: not a well-formed event
    r = run_awk(awk, bad + "\n", ssid, "112233445566")
    check("665544332211" not in r.stdout, f"{awk}: a malformed scalar-only event was kept")
    la = line(7.4, "l1_link_addr", "ath12k_wifi7_hal_set_link_desc_addr+0x0/0x30 [ath12k_wifi7]",
              "desc=0xffff800090000000 cookie=0x2fff8 paddr=0x665544332211 rbm=1")
    r = run_awk(awk, la + "\n", ssid, "112233445566")
    check("665544332211" not in r.stdout, f"{awk}: a 64-bit scalar holding a known MAC was kept")
    for txt in ("L1 SecretNet aa:bb", "L1 bind aa:bb:cc:dd:ee:ff", "L1 interface SecretNet up after 3 s"):
        mk = line(7.5, "tracing_mark_write", "", txt, task="sh-5").replace("() ", "")
        r = run_awk(awk, mk + "\n", ssid, "")
        check("SecretNet" not in r.stdout and "aa:bb" not in r.stdout and "withheld" in r.stdout, f"{awk}: a foreign trace marker was kept: {txt}")
    mk = line(7.6, "tracing_mark_write", "", "L1 bind 0000:01:00.0", task="sh-5").replace("() ", "")
    check("L1 bind 0000:01:00.0" in run_awk(awk, mk + "\n", ssid, "").stdout, f"{awk}: the script's own bind marker withheld")
    # a 0x5003 command whose first TLV is MGMT_TX_SEND: the frame's name still zeroed (rules walk the original payload)
    mt = tlv(L["enums"]["wmi_tlv_tag"]["WMI_TAG_MGMT_TX_SEND_CMD"], b"\0" * 32) + tlv(L["enums"]["wmi_tlv_tag"]["WMI_TAG_ARRAY_BYTE"], b"\0" * 24 + b"\x00\x09Unlisted9")
    wm = words(mt, 256)
    r = run_awk(awk, line(7.95, "l1_wmi", "ath12k_wmi_cmd_send+0x0/0x1c8 [ath12k]", f"eid=1 cmd=0x5003 len={len(mt)} "
                          + " ".join(arr(f"d{i}", wm[64 * i:64 * i + 64]) for i in range(4))) + "\n", ssid, "")
    check(b"Unlisted9" not in blob_of(r.stdout), f"{awk}: a frame under a VDEV_START id kept its name")
    # a WMI event whose first TLV is key material (ROAM_SYNCH)
    ev_ = struct.pack("<I", 0xB002) + tlv(L["enums"]["wmi_tlv_tag"]["WMI_TAG_KEY_MATERIAL"], b"RoamSecretKey!!!" + b"\0" * 16)
    we = words(ev_, 128)
    r = run_awk(awk, line(7.97, "l1_wmirx", "ath12k_wmi_op_rx+0x0/0x2a0 [ath12k]", f"len={len(ev_)} " + arr("d0", we[:64]) + " " + arr("d1", we[64:])) + "\n", ssid, "")
    check(b"RoamSecret" not in blob_of(r.stdout), f"{awk}: an event with key material kept it")
    ev2 = struct.pack("<I", 0x5001) + tlv(L["enums"]["wmi_tlv_tag"]["WMI_TAG_VDEV_INSTALL_KEY_CMD"], b"RoamSecretKey!!!" + b"\0" * 16)
    we2 = words(ev2, 128)
    r = run_awk(awk, line(7.98, "l1_wmirx", "ath12k_wmi_op_rx+0x0/0x2a0 [ath12k]", f"len={len(ev2)} " + arr("d0", we2[:64]) + " " + arr("d1", we2[64:])) + "\n", ssid, "")
    check(b"RoamSecret" not in blob_of(r.stdout), f"{awk}: a kept event with an install-key TLV kept it")
    # ROAM_SCAN_MODE and ROAM_AP_PROFILE: zeroed by command id and by tag
    for cid, tg in ((0xB001, "WMI_TAG_ROAM_SCAN_MODE"), (0x0, "WMI_TAG_ROAM_AP_PROFILE")):
        rp = tlv(L["enums"]["wmi_tlv_tag"][tg], b"RoamSecretKey!!!" + b"\0" * 16)
        wr = words(rp, 256)
        r = run_awk(awk, line(7.96, "l1_wmi", "ath12k_wmi_cmd_send+0x0/0x1c8 [ath12k]", f"eid=1 cmd={cid:#x} len={len(rp)} "
                              + " ".join(arr(f"d{i}", wr[64 * i:64 * i + 64]) for i in range(4))) + "\n", ssid, "")
        check(b"RoamSecret" not in blob_of(r.stdout), f"{awk}: a roaming command ({cid:#x}, {tg}) kept its payload")
    # START_SCAN under command id 0: its name list still zeroed
    sc0 = tlv(L["enums"]["wmi_tlv_tag"]["WMI_TAG_START_SCAN_CMD"], b"\0" * 156) + tlv(L["enums"]["wmi_tlv_tag"]["WMI_TAG_ARRAY_FIXED_STRUCT"], struct.pack("<I", 9) + b"Unlisted9".ljust(32, b"\0"))
    ws0 = words(sc0, 256)
    r = run_awk(awk, line(7.9, "l1_wmi", "ath12k_wmi_cmd_send+0x0/0x1c8 [ath12k]", f"eid=1 cmd=0x0 len={len(sc0)} "
                          + " ".join(arr(f"d{i}", ws0[64 * i:64 * i + 64]) for i in range(4))) + "\n", ssid, "")
    check(b"Unlisted9" not in blob_of(r.stdout), f"{awk}: a START_SCAN under command id 0 kept its names")
    for cmdv, ev_ in (("0x0", "l1_wmi"),):
        ikp = tlv(L["enums"]["wmi_tlv_tag"]["WMI_TAG_VDEV_INSTALL_KEY_CMD"], b"\0" * 100) + tlv(L["enums"]["wmi_tlv_tag"]["WMI_TAG_ARRAY_BYTE"], key)
        wk = words(ikp, 256)
        r = run_awk(awk, line(7.7, ev_, "ath12k_wmi_cmd_send+0x0/0x1c8 [ath12k]", f"eid=1 cmd={cmdv} len={len(ikp)} "
                              + " ".join(arr(f"d{i}", wk[64 * i:64 * i + 64]) for i in range(4))) + "\n", ssid, "")
        check(key not in blob_of(r.stdout), f"{awk}: an install key under command id 0 survived")
        hk = struct.pack("<I", 0) + ikp
        r = run_awk(awk, line(7.8, "l1_htc", "ath12k_htc_send+0x0/0x1f0 [ath12k]", f"eid=4 len={len(hk)} " + arr("d0", words(hk, 64))) + "\n", ssid, "")
        check(key not in blob_of(r.stdout), f"{awk}: an install key on an HTC endpoint under command id 0 survived")
    cut = line(7.2, "l1_tcl", "ath12k_wifi7_dp_tx+0x3a0/0x900 [ath12k_wifi7] <- ath12k_wifi7_hal_tx_cmd_desc_setup",
               "desc={0x44332211,0x6655,0x0")
    r = run_awk(awk, cut + "\n", ssid, "112233445566")
    check("0x44332211" not in r.stdout, f"{awk}: a descriptor array cut short was kept")
    lt = lt.replace("0x44332211", "0x12345678")
    r = run_awk(awk, lt + "\n", ssid, "112233445566")
    check("0x12345678" in r.stdout, f"{awk}: a descriptor without a known MAC was dropped")
    check(struct.pack("<I", 0xDEADBEEF) not in blob, f"{awk}: bytes past a message's length survived")
    body = [l for l in lines if not l.startswith("#")]   # ftrace's header comments are dropped
    check(len(red.splitlines()) == len(body), f"{awk}: line count changed")
    for a, b in zip(body, red.splitlines()):
        ev = re.search(r" (l1_\w+|tracing_mark_write): ", a)
        if ev and ev.group(1) not in ("l1_wmi", "l1_wmi_x", "l1_htc", "l1_wmirx", "l1_t2h"):
            m = re.search(r"-\d+ +\[\d+\] +\S+ +\d+\.\d+: \w+: ", a)
            hm = re.search(r"-(\d+) +\[(\d+)\] +\S+ +(\d+\.\d+): (\w+): (.*)$", a)
            want = None
            if hm:   # the header rebuilt without task name and flags, the probe location as "()"
                want = re.sub(r"^\([^)]*\)", "()", hm.group(5)) if hm.group(4).startswith("l1_") else hm.group(5)
                want = f"task-{hm.group(1)} [{hm.group(2)}] ..... {hm.group(3)}: {hm.group(4)}: {want}"
            check(want == b, f"{awk}: a line it should not touch changed: {a[:80]}")
            check(not re.search(r"kworker|sh-999", b), f"{awk}: a task name kept: {b[:60]}")
    # the install key's fixed fields stay
    ik = [l for l in red.splitlines() if " l1_wmi: " in l and "cmd=0x5009" in l][0]
    w = [int(x, 0) for x in re.search(r"d0=\{([^}]*)\}", ik).group(1).split(",")]
    check(w[21] == 16, f"{awk}: install key's key_len lost ({w[21]:#x})")
    check(w[26] >> 16 == L["enums"]["wmi_tlv_tag"]["WMI_TAG_ARRAY_BYTE"] and w[27] == 0, f"{awk}: key array header/body")
    # VDEV_SET_PARAM unchanged but for the tail
    sp = [l for l in red.splitlines() if " l1_wmi: " in l and "cmd=0x5008" in l][0]
    w = [int(x, 0) for x in re.search(r"d0=\{([^}]*)\}", sp).group(1).split(",")]
    check(w[2:4] == [0x30, 2] and w[4] == 0, f"{awk}: VDEV_SET_PARAM payload changed: {w[:5]}")
    # the beacon in WMI_MGMT_RX: its rx header kept, the frame gone
    mr = [l for l in red.splitlines() if " l1_wmirx: " in l][1]
    w = [int(x, 0) for x in re.search(r"d0=\{([^}]*)\}", mr).group(1).split(",")]
    check(w[2] == 0x33333333 and all(x == 0 for x in w[13:]), f"{awk}: MGMT_RX header/frame handling")
    return red


def check_decoder_raw(L):
    """the decoder on an UNREDACTED trace (older capture, or the filter bypassed): no MAC or name in any printed form"""
    tag = L["enums"]["wmi_tlv_tag"]
    loc = "ath12k_wmi_cmd_send+0x0/0x1c8 [ath12k]"
    mac = bytes.fromhex("a1b2c3d4e5f6")
    name = b"SecretNet7"
    lines = []

    def wmi(ts, cmd, payload):
        w = words(payload, 256)
        lines.append(line(ts, "l1_wmi", loc, f"eid=1 cmd={cmd:#x} len={len(payload)} " + " ".join(arr(f"d{i}", w[64 * i:64 * i + 64]) for i in range(4))))
    ms = struct_bytes(L, "wmi_mgmt_send_cmd", {"frame_len": 60})
    frame = bytes.fromhex("00000000") + mac + mac + mac + b"\0\0" + b"\x31\x04\x0a\x00" + bytes([0, len(name)]) + name
    wmi(1.0, 0x7008, tlv(tag["WMI_TAG_MGMT_TX_SEND_CMD"], ms[4:]) + tlv(tag["WMI_TAG_ARRAY_BYTE"], frame))
    scan = tlv(tag["WMI_TAG_START_SCAN_CMD"], b"\0" * 156) + tlv(tag["WMI_TAG_ARRAY_FIXED_STRUCT"], struct.pack("<I", len(name)) + name.ljust(32, b"\0"))
    wmi(1.1, 0x3001, scan)
    vs = struct_bytes(L, "wmi_vdev_start_request_cmd", {"ssid.ssid_len": len(name), "ssid.ssid": name.ljust(32, b"\0")})
    wmi(1.2, 0x5003, tlv(tag["WMI_TAG_VDEV_START_REQUEST_CMD"], vs[4:]))
    ev = struct.pack("<I", L["enums"]["wmi_tlv_event_id"]["WMI_MGMT_RX_EVENTID"]) + tlv(tag["WMI_TAG_MGMT_RX_HDR"], b"\0" * 40) \
        + tlv(tag["WMI_TAG_ARRAY_BYTE"], bytes.fromhex("80000000ffffffffffff") + mac + mac + b"\0" * 14 + bytes([0, len(name)]) + name)
    w = words(ev, 128)
    lines.append(line(1.3, "l1_wmirx", "ath12k_wmi_op_rx+0x0/0x2a0 [ath12k]", f"len={len(ev)} " + arr("d0", w[:64]) + " " + arr("d1", w[64:])))
    # an install key, a beacon template, a truncated MGMT_RX, a repeated-byte MAC
    ik = struct_bytes(L, "wmi_vdev_install_key_cmd", {"key_len": 16})
    wmi(1.4, 0x5009, tlv(tag["WMI_TAG_VDEV_INSTALL_KEY_CMD"], ik[4:]) + tlv(tag["WMI_TAG_ARRAY_BYTE"], b"SECRETKEYBYTES!!"))
    wmi(1.5, 0x7003, tlv(tag["WMI_TAG_BCN_TMPL_CMD"], b"\0" * 20) + tlv(tag["WMI_TAG_ARRAY_BYTE"], bytes([0, len(name)]) + name))
    rep = bytes.fromhex("020202020202")
    big = struct.pack("<I", L["enums"]["wmi_tlv_event_id"]["WMI_MGMT_RX_EVENTID"]) + tlv(tag["WMI_TAG_MGMT_RX_HDR"], b"\0" * 40) \
        + struct.pack("<I", tag["WMI_TAG_ARRAY_BYTE"] << 16 | 590) + bytes.fromhex("80000000ffffffffffff") + mac + rep + b"\0" * 14 \
        + bytes([0, len(name)]) + name + b"\0" * 540
    w = words(big, 128)
    lines.append(line(1.6, "l1_wmirx", "ath12k_wmi_op_rx+0x0/0x2a0 [ath12k]", f"len={len(big)} " + arr("d0", w[:64]) + " " + arr("d1", w[64:])))
    ms2 = struct_bytes(L, "wmi_mgmt_send_cmd", {"frame_len": 30})
    wmi(1.7, 0x7008, tlv(tag["WMI_TAG_MGMT_TX_SEND_CMD"], ms2[4:]) + tlv(tag["WMI_TAG_ARRAY_BYTE"], bytes.fromhex("b0000000") + rep * 3 + b"\0" * 8))
    # a WMI VDEV_START on an HTC endpoint never seen in l1_wmi; an MLO peer map with an address not seen before
    vs2 = struct_bytes(L, "wmi_vdev_start_request_cmd", {"ssid.ssid_len": len(name), "ssid.ssid": name.ljust(32, b"\0")})
    hm = struct.pack("<I", 0x5003) + tlv(tag["WMI_TAG_VDEV_START_REQUEST_CMD"], vs2[4:])
    lines.append(line(1.8, "l1_htc", "ath12k_htc_send+0x0/0x1f0 [ath12k]", f"eid=3 len={len(hm)} " + arr("d0", words(hm, 64))))
    mac2 = bytes.fromhex("0a1b2c3d4e5f")
    pm = struct.pack("<I", 0x29) + mac2[:4] + mac2[4:] + b"\0\0" + b"\0" * 4
    lines.append(line(1.9, "l1_t2h", "ath12k_dp_htt_htc_t2h_msg_handler+0x0/0x3a0 [ath12k]", f"len={len(pm)} " + arr("d0", words(pm, 16))))
    lines.append(line(2.2, "l1_link_addr", "ath12k_wifi7_hal_set_link_desc_addr+0x0/0x30 [ath12k_wifi7]",
                      f"desc=0xffff800090000000 cookie=0x2fff8 paddr={int.from_bytes(mac2, 'little'):#x} rbm=1"))
    lines.append(line(2.201, "l1_link_addr", "ath12k_wifi7_hal_set_link_desc_addr+0x0/0x30 [ath12k_wifi7]",
                      f"desc=0x1 cookie=0x2 paddr={int.from_bytes(mac2, 'big'):#x} rbm=1"))   # the address as written
    # a TX descriptor and an HTT message holding a known MAC in reverse byte order across words
    rv = mac2[::-1]
    lines.append(line(2.203, "l1_tcl", loc, arr("desc", [0, int.from_bytes(b"\0\0" + rv[:2], "little"), int.from_bytes(rv[2:], "little"), 0, 0, 0, 0, 0]) + " " + arr("ti", [0] * 16)))
    hr = struct.pack("<I", 0x10) + b"\0\0" + rv + b"\0" * 8
    lines.append(line(2.204, "l1_htc", "ath12k_htc_send+0x0/0x1f0 [ath12k]", f"eid=2 len={len(hr)} " + arr("d0", words(hr, 64))))
    # a known MAC in reverse byte order across two hexdump rows of a WMI payload
    pr = tlv(tag["WMI_TAG_VDEV_SET_PARAM_CMD"], b"\0" * 9 + mac2[::-1] + b"\0" * 17)
    wmi(2.202, 0x5008, pr)
    # an HTT SRING_SETUP whose base address bytes equal that known address
    sr = struct.pack("<I", 0xB) + mac2 + b"\0\0" + b"\0" * 40
    lines.append(line(2.1, "l1_htc", "ath12k_htc_send+0x0/0x1f0 [ath12k]", f"eid=2 len={len(sr)} " + arr("d0", words(sr, 64))))
    # a TX descriptor whose words happen to hold a known address (registered from the MLO peer map above)
    lines.append(line(2.0, "l1_tcl", "ath12k_wifi7_dp_tx+0x3a0/0x900 [ath12k_wifi7] <- ath12k_wifi7_hal_tx_cmd_desc_setup",
                      arr("desc", [int.from_bytes(mac2[:4], "little"), int.from_bytes(mac2[4:], "little"), 0, 0, 0, 0, 0, 0])
                      + " " + arr("ti", [0] * 16)))
    # an install key whose first array lost an element (",,"): the payload must not shift
    w3 = words(tlv(tag["WMI_TAG_VDEV_INSTALL_KEY_CMD"], struct_bytes(L, "wmi_vdev_install_key_cmd", {"key_len": 16})[4:])
               + tlv(tag["WMI_TAG_ARRAY_BYTE"], b"SECRETKEYBYTES!!"), 256)
    d0 = "d0={" + ",".join(f"{x:#x}" for x in w3[:5]) + ",," + ",".join(f"{x:#x}" for x in w3[6:64]) + "}"
    lines.append(line(2.25, "l1_wmi", loc, "eid=1 cmd=0x5009 len=124 " + d0 + " " + " ".join(arr(f"d{i}", w3[64 * i:64 * i + 64]) for i in range(1, 4))))
    # roaming commands carrying a key, by command id and by tag; an unknown ROAM id on HTC; a key-material event
    hb = struct.pack("<I", 0xB012) + b"RoamSecretKey!!!" + b"\0" * 16
    lines.append(line(2.215, "l1_htc", "ath12k_htc_send+0x0/0x1f0 [ath12k]", f"eid=5 len={len(hb)} " + arr("d0", words(hb, 64))))
    evk = struct.pack("<I", 0xB002) + tlv(tag["WMI_TAG_KEY_MATERIAL"], b"RoamSecretKey!!!" + b"\0" * 16)
    wk2 = words(evk, 128)
    lines.append(line(2.217, "l1_wmirx", "ath12k_wmi_op_rx+0x0/0x2a0 [ath12k]", f"len={len(evk)} " + arr("d0", wk2[:64]) + " " + arr("d1", wk2[64:])))
    wmi(2.22, 0xB001, tlv(tag["WMI_TAG_ROAM_SCAN_MODE"], b"RoamSecretKey!!!" + b"\0" * 16))
    wmi(2.225, 0x0, tlv(tag["WMI_TAG_ROAM_AP_PROFILE"], b"RoamSecretKey!!!" + b"\0" * 16))
    # an oversized cmd, an array where a scalar belongs, an oversized array word: withheld, no crash
    lines.append(line(2.205, "l1_wmi", loc, "eid=1 cmd=0x665544332202 len=4 " + " ".join(arr(f"d{i}", [0] * 64) for i in range(4))))
    lines.append(line(2.206, "l1_w32", "ath12k_pci_write32+0x0/0x180 [ath12k]", "off={0x1} val=0x1"))
    lines.append(line(2.207, "l1_tcl", loc, "desc={0x100000000,0,0,0,0,0,0,0} " + arr("ti", [0] * 16)))
    # an HTT SRING_SETUP whose base address, as printed (hi:lo), spells a known address
    srb = struct.pack("<IIII", 0xB, int.from_bytes(mac2[2:], "big"), int.from_bytes(mac2[:2], "big"), 0) + b"\0" * 36
    lines.append(line(2.208, "l1_htc", "ath12k_htc_send+0x0/0x1f0 [ath12k]", f"eid=2 len={len(srb)} " + arr("d0", words(srb, 64))))
    # an unknown l1 event and a non-numeric field: withheld
    lines.append(line(2.21, "l1_mystery", loc, "x=0x5365637265744e65"))
    lines.append(line(2.211, "l1_dp_tx", "ath12k_wifi7_dp_tx+0x0/0x900 [ath12k_wifi7]", "len=SecretNet7 proto=0x8e88 vdev=0 mcast=0"))
    # START_SCAN under command id 0 (WMI), an install key on the HTC control endpoint 0
    sc1 = tlv(tag["WMI_TAG_START_SCAN_CMD"], b"\0" * 156) + tlv(tag["WMI_TAG_ARRAY_FIXED_STRUCT"], struct.pack("<I", len(name)) + name.ljust(32, b"\0"))
    wmi(2.23, 0x0, sc1)
    hk0 = struct.pack("<I", 0) + b"".join(struct.pack("<I", x) for x in w3[:31])
    lines.append(line(2.235, "l1_htc", "ath12k_htc_send+0x0/0x1f0 [ath12k]", f"eid=0 len={len(hk0)} " + arr("d0", words(hk0, 64))))
    # an install key under command id 0 (WMI and HTC)
    lines.append(line(2.24, "l1_wmi", loc, "eid=1 cmd=0x0 len=124 " + " ".join(arr(f"d{i}", w3[64 * i:64 * i + 64]) for i in range(4))))
    hk = struct.pack("<I", 0) + b"".join(struct.pack("<I", x) for x in w3[:31])
    lines.append(line(2.245, "l1_htc", "ath12k_htc_send+0x0/0x1f0 [ath12k]", f"eid=4 len={len(hk)} " + arr("d0", words(hk, 64))))
    # an install key with a decimal-looking cmd, and lines with a bad len or an out-of-range element
    lines.append(line(2.26, "l1_wmi", loc, "eid=1 cmd=5009 len=124 " + " ".join(arr(f"d{i}", w3[64 * i:64 * i + 64]) for i in range(4))))
    lines.append(line(2.27, "l1_wmi", loc, "eid=1 cmd=0x5009 len=(fault) " + " ".join(arr(f"d{i}", w3[64 * i:64 * i + 64]) for i in range(4))))
    big3 = list(w3[:64]); big3[3] = 0x100000000
    lines.append(line(2.28, "l1_wmi", loc, "eid=1 cmd=0x5009 len=124 " + arr("d0", big3) + " " + " ".join(arr(f"d{i}", w3[64 * i:64 * i + 64]) for i in range(1, 4))))
    # an install key whose key_rsc_counter spells a known address when printed
    ikm = struct_bytes(L, "wmi_vdev_install_key_cmd", {"key_len": 16, "key_rsc_counter": int.from_bytes(mac2, "big")})
    wmi(2.229, 0x5009, tlv(tag["WMI_TAG_VDEV_INSTALL_KEY_CMD"], ikm[4:]) + tlv(tag["WMI_TAG_ARRAY_BYTE"], b"\0" * 16))
    # an install key whose line lost its cmd field
    ik2 = struct_bytes(L, "wmi_vdev_install_key_cmd", {"key_len": 16})
    pl = tlv(tag["WMI_TAG_VDEV_INSTALL_KEY_CMD"], ik2[4:]) + tlv(tag["WMI_TAG_ARRAY_BYTE"], b"SECRETKEYBYTES!!")
    w2 = words(pl, 256)
    lines.append(line(2.3, "l1_wmi", loc, f"eid=1 len={len(pl)} " + " ".join(arr(f"d{i}", w2[64 * i:64 * i + 64]) for i in range(4))))
    d = dec.Decoder(L)
    d.run(dec.parse([l + "\n" for l in lines]))
    out = "\n".join(d.out).lower()
    check("665544332202" not in out, "decoder (raw trace): an oversized cmd printed")
    check(mac2.hex() not in out, "decoder (raw trace): a scalar spelling a known MAC printed")
    check(mac2.hex() not in re.sub(r"[^0-9a-f]", "", out.replace("0x", "")), "decoder (raw trace): a known MAC spelled across a separator")
    check(mac2[::-1].hex() not in re.sub(r"[^0-9a-f]", "", out.replace("0x", "")), "decoder (raw trace): a reversed known MAC printed")
    check("roamsecret" not in out and b"RoamSecret".hex().lower() not in out and "52 6f 61 6d" not in out,
          "decoder (raw trace): a roaming key printed")
    check("3d2c1b0a" not in out and "l1_tcl: withheld" in out, "decoder (raw trace): a descriptor holding a known MAC printed")
    check("fields withheld" in out and "5f4e" not in out, "decoder (raw trace): HTT fields holding a known MAC printed")
    check(f"{int.from_bytes(mac2, 'little'):x}" not in out, "decoder (raw trace): a scalar holding a known MAC printed")
    for form in (mac2.hex(), " ".join(f"{x:02x}" for x in mac2), b"SECRETKEY".hex(), " ".join(f"{x:02x}" for x in b"SECR"), "secretkey", rep.hex(), "02 02 02 02 02 02", "02:02:02"):
        check(form.lower() not in out, f"decoder (raw trace): '{form}' printed")
    spaced = lambda b: " ".join(f"{x:02x}" for x in b)
    for form in (mac.hex(), spaced(mac), "a1:b2:c3:d4:e5:f6", name.hex(), spaced(name), name.decode().lower(), spaced(name[:4])):
        check(form not in out, f"decoder (raw trace): '{form}' printed")
    check("frame: auth" in out or "frame: subtype" in out or "frame:" in out, "decoder (raw trace): frame line missing")


def check_decoder(L, red):
    evs = dec.parse(red.splitlines(True))
    d = dec.Decoder(L)
    d.run(evs)
    out = "\n".join(d.out)
    for want in ("INIT_CMDID", "FLAGS2=CALC_NEXT_DTIM_COUNT_SET|peer_metadata_v2", "HOST_SVC=REG_CC_EXT_SUPPORT",
                 "VDEV_CREATE_CMDID", "TYPE=STA", "PARAM=TX_ENCAP_TYPE", "param_value=2", "PEER_ASSOC_CMDID",
                 "FLAGS=AUTH|NEED_PTK_4_WAY", "PHYMODE=11G", "VDEV_INSTALL_KEY_CMDID", "key_len=0x10",
                 "SRING_SETUP", "ring_type SW_TO_HW_RING", "size 2048 words, entry 8 words", "VERSION_REQ",
                 "value 2 (TCL metadata version)", "PEER_MAP2", "hw_peer_id 22 ast_hash 6",
                 "words 1-7: 00001500 00000000 00010000 00000087 00000001 00600016 00000000",
                 "metadata 0x0001 (type 1 valid_htt 0 vdev 0 pdev 0", "search_index 22 cache_set 6",
                 "ENCAP=ETHERNET", "ethertype 0x888e (EAPOL)", "index_lookup 1", "addry 1", "vdev_id_check 1",
                 "STATUS=", "shadow[0]", "n_link_desc 8192", "cookie 0x2fff8 (id 0x1fff bank 0)",
                 "entry words 20400000 2fff8100", "MAC#1", "VDEV_START_RESP_EVENTID", "MGMT_RX_EVENTID",
                 "R0 BASE_LSB", "L1 bind", "SEC_IND"):
        check(want in out, f"decoder: '{want}' missing")
    check("aa:bb:cc" not in out, "decoder: a MAC address printed in clear")
    check("Traceback" not in out, "decoder crashed")
    return out


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 2
    bdir = argv[1]
    awks = argv[2:] or ["awk"]
    check_probes(bdir)
    with open(os.path.join(HERE, "ath12k-btf-layouts.json")) as f:
        L = json.load(f)
    for k, v in (("vmlinux", "BTF_VMLINUX"), ("ath12k", "BTF_ATH12K"), ("ath12k_wifi7", "BTF_WIFI7")):
        check(re.search(rf"^{v}={L['btf_sha256'][k]}$", open(SCRIPT).read(), re.M) is not None,
              f"the script's {v} is not the layouts' BTF hash")
    red = None
    for awk in awks:
        red = check_redaction(L, awk)
        check_failclosed(L, awk)
        check_names(L, awk)
    out = check_decoder(L, red)
    check_decoder_raw(L)
    if "-v" in os.environ.get("L1_TEST", ""):
        print(out)
    print("FAILED" if FAIL else "all checks passed", f"({len(FAIL)} failure(s))" if FAIL else "")
    return 1 if FAIL else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
