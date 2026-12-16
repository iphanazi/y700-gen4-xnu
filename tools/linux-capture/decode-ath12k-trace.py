#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Decode the trace of ath12k-kprobe-capture.sh into a readable sequence.

  PYTHONDONTWRITEBYTECODE=1 python3.14 -I decode-ath12k-trace.py TRACE.txt [options] > decoded.txt

Options: --brief (no hex dumps), --show-mac (real MAC addresses instead of MAC#n), --no-w32 (no register writes in the
timeline), --layouts FILE (default: ath12k-btf-layouts.json beside this script, made by btf.py from the tablet's BTF).

Output: a timeline (ms from the first "L1 bind" mark, or the first event) of WMI commands/events with their TLVs decoded
(VDEV_CREATE/START/UP, PEER_CREATE/ASSOC, VDEV/PEER/PDEV_SET_PARAM named, WMI_INIT's resource configuration with flags2),
HTT H2T messages (SRNG set-up, version request), HTT T2H (version, peer map), every TCL descriptor decoded per
hal_tcl_data_cmd (and its hal_tx_info, the frame's dp_tx call and completion), the bank configuration, ring set-up and
register writes; then summaries: rings and the shadow map, the WBM idle-link set-up, the TCL descriptors, probe counts.
"""
import json
import os
import re
import struct
import sys

LINE = re.compile(r"^(?P<task>.*?)\s+\[(?P<cpu>\d+)\]\s+(?:(?P<flags>\S+)\s+)?(?P<ts>\d+\.\d+):\s+(?P<ev>\w+):\s+(?P<rest>.*)$")
ARG = re.compile(r"(\w+)=(\{[^}]*\}|\S+)")
FLAGS2 = {4: "RX_PEER_METADATA_VERSION(5:4)", 9: "CALC_NEXT_DTIM_COUNT_SET", 18: "FW_AST_INDICATION_DISABLE",
          22: "WDS_NULL_FRAME_SUPPORT"}
HOST_SVC = {4: "REG_CC_EXT_SUPPORT", 12: "REO_QREF_SUPPORT"}
BANK_BITS = [("epd", 0, 1), ("encap", 1, 2), ("encrypt", 3, 4), ("src_swap", 7, 1), ("meta_swap", 8, 1),
             ("index_lookup", 9, 1), ("addrx", 10, 1), ("addry", 11, 1), ("mesh", 12, 2), ("vdev_id_check", 14, 1),
             ("pmac", 15, 2), ("dscp_tid_map", 17, 6)]
# WCN7850 register names (hal_wcn7850.c / wifi7/hal.h, v7.3): unit base + offset
WBM, REO, TCL = 0xA34000, 0xA38000, 0xA44000
FIXED_REGS = {
    WBM + 0x240: "WBM R0 IDLE_LIST_CONTROL", WBM + 0x244: "WBM R0 IDLE_LIST_SIZE",
    WBM + 0x250: "WBM SCATTERED_RING_BASE_LSB", WBM + 0x254: "WBM SCATTERED_RING_BASE_MSB",
    WBM + 0x260: "WBM SCATTERED_DESC_HEAD_INFO_IX0", WBM + 0x264: "WBM SCATTERED_DESC_HEAD_INFO_IX1",
    WBM + 0x270: "WBM SCATTERED_DESC_TAIL_INFO_IX0", WBM + 0x274: "WBM SCATTERED_DESC_TAIL_INFO_IX1",
    WBM + 0x27C: "WBM SCATTERED_DESC_PTR_HP_ADDR", WBM + 0xD4C: "WBM IDLE_LINK_RING_MISC",
    WBM + 0xD3C: "WBM IDLE_LINK_RING_BASE_LSB", WBM + 0x30B8: "WBM IDLE_LINK_RING_HP",
    REO + 0x0: "REO GEN_ENABLE", REO + 0x4: "REO DEST_RING_CTRL_IX_0", REO + 0x8: "REO DEST_RING_CTRL_IX_1",
    REO + 0xC: "REO DEST_RING_CTRL_IX_2", REO + 0x10: "REO DEST_RING_CTRL_IX_3", REO + 0x50: "REO SW_COOKIE_CFG0",
    REO + 0x54: "REO SW_COOKIE_CFG1", REO + 0xB7C: "REO MISC_CTRL", REO + 0xB08: "REO AGING_THRESH_IX_0",
    REO + 0xB0C: "REO AGING_THRESH_IX_1", REO + 0xB10: "REO AGING_THRESH_IX_2", REO + 0xB14: "REO AGING_THRESH_IX_3",
    TCL + 0x20: "TCL CMN_CTRL",
}
for _b in range(7):
    FIXED_REGS[TCL + 0x8C + 4 * _b] = f"TCL SW_CONFIG_BANK[{_b}]"
for _i in range(0x240 // 4, 0x240 // 4 + 0x60 // 4):
    FIXED_REGS.setdefault(TCL + 4 * _i, f"TCL DSCP_TID_MAP+{4 * _i - 0x240:#x}")
SRC_R0 = {0x0: "BASE_LSB", 0x4: "BASE_MSB|SIZE", 0x8: "ID|ENTRY_SIZE", 0x10: "MISC", 0x1C: "TP_ADDR_LSB",
          0x20: "TP_ADDR_MSB", 0x30: "CONSUMER_INT_SETUP_IX0", 0x34: "CONSUMER_INT_SETUP_IX1", 0x48: "MSI1_BASE_LSB",
          0x4C: "MSI1_BASE_MSB", 0x50: "MSI1_DATA"}
DST_R0 = {0x0: "BASE_LSB", 0x4: "BASE_MSB|SIZE", 0x8: "ID|ENTRY_SIZE", 0x10: "MISC", 0x14: "HP_ADDR_LSB",
          0x18: "HP_ADDR_MSB", 0x24: "PRODUCER_INT_SETUP", 0x48: "MSI1_BASE_LSB", 0x4C: "MSI1_BASE_MSB",
          0x50: "MSI1_DATA"}
SHADOW_BASE = 0x8FC


def bits(v, lo, n):
    return (v >> lo) & ((1 << n) - 1)


class Ev:
    __slots__ = ("ts", "cpu", "pid", "name", "loc", "a", "raw", "extra")

    def __init__(self, ts, cpu, pid, name, loc, a, raw):
        self.ts, self.cpu, self.pid, self.name, self.loc, self.a, self.raw, self.extra = ts, cpu, pid, name, loc, a, raw, None


# every probe's fields: name -> (kind x/u/s, bits, array count or 0), from ath12k-kprobe-capture.sh --print-probes
SCHEMA = {'wmi': {'eid': ('u', 32, 0), 'cmd': ('x', 32, 0), 'len': ('u', 32, 0), 'd0': ('x', 32, 64), 'd1': ('x', 32, 64), 'd2': ('x', 32, 64), 'd3': ('x', 32, 64)}, 'wmi_ret': {'ret': ('s', 32, 0), 'cmd': ('x', 32, 0)}, 'htc': {'eid': ('u', 32, 0), 'len': ('u', 32, 0), 'd0': ('x', 32, 64)}, 'htc_ret': {'ret': ('s', 32, 0), 'eid': ('u', 32, 0)}, 'wmirx': {'len': ('u', 32, 0), 'd0': ('x', 32, 64), 'd1': ('x', 32, 64)}, 't2h': {'len': ('u', 32, 0), 'd0': ('x', 32, 16)}, 'htt_srng': {'ring_id': ('u', 32, 0), 'mac_id': ('s', 32, 0), 'rtype': ('s', 32, 0)}, 'dp_srng': {'ret': ('s', 32, 0), 'rtype': ('s', 32, 0), 'num': ('s', 32, 0), 'mac_id': ('s', 32, 0), 'n': ('s', 32, 0), 'paddr': ('x', 64, 0), 'size': ('s', 32, 0), 'ring_id': ('u', 32, 0)}, 'hal_srng': {'rtype': ('s', 32, 0), 'num': ('s', 32, 0), 'mac_id': ('s', 32, 0), 'prm': ('x', 32, 18)}, 'hal_srng_ret': {'ret': ('s', 32, 0), 'rtype': ('s', 32, 0), 'num': ('s', 32, 0), 'mac_id': ('s', 32, 0)}, 'src_init': {'mem': ('x', 64, 0), 's': ('x', 64, 20)}, 'dst_init': {'mem': ('x', 64, 0), 's': ('x', 64, 20)}, 'shadow': {'ret': ('s', 32, 0), 'rtype': ('s', 32, 0), 'num': ('s', 32, 0), 'n': ('s', 32, 0), 'regs': ('x', 32, 40)}, 'bank_cfg': {'cfg': ('x', 32, 0), 'vdev': ('u', 32, 0)}, 'bank_wr': {'cfg': ('x', 32, 0), 'bank': ('u', 8, 0)}, 'dp_tx': {'len': ('u', 32, 0), 'proto': ('x', 16, 0), 'vdev': ('u', 32, 0), 'mcast': ('u', 8, 0)}, 'dp_tx_ret': {'ret': ('s', 32, 0)}, 'tcl': {'desc': ('x', 32, 8), 'ti': ('x', 32, 16)}, 'tx_comp': {'ring': ('s', 32, 0), 'ts': ('x', 32, 11)}, 'link_desc': {'rtype': ('u', 32, 0), 'n': ('u', 32, 0), 'ring_id': ('u', 8, 0), 'ents': ('u', 32, 0), 'esz': ('u', 32, 0), 'base': ('x', 64, 0)}, 'link_desc_ret': {'ret': ('s', 32, 0), 'rtype': ('u', 32, 0), 'banks': ('x', 64, 40)}, 'idle_list': {'nsbufs': ('u', 32, 0), 'tot': ('u', 32, 0), 'end': ('u', 32, 0), 'sbuf': ('x', 64, 32)}, 'link_addr': {'desc': ('x', 64, 0), 'cookie': ('x', 32, 0), 'paddr': ('x', 64, 0), 'rbm': ('u', 32, 0)}, 'idle_rbm': {'rbm': ('u', 32, 0), 'dev': ('u', 8, 0)}, 'reo_setup': {'map': ('x', 32, 0)}, 'cc_cfg': {'mem': ('x', 64, 0)}, 'w32': {'off': ('x', 32, 0), 'val': ('x', 32, 0)}}


def valid_fields(ev, a):
    """each field this probe's own, in its declared type, width and array length; nothing else"""
    sc = SCHEMA.get(ev[3:])
    if sc is None or set(a) - set(sc):
        return False
    for k, v in a.items():
        kind, bits_, cnt = sc[k]
        lo, hi = (-(1 << (bits_ - 1)), (1 << (bits_ - 1)) - 1) if kind == "s" else (0, (1 << bits_) - 1)
        if cnt:
            if not isinstance(v, list) or len(v) != cnt or not all(0 <= x <= hi for x in v):
                return False
        elif not isinstance(v, int) or not lo <= v <= hi:
            return False
    return True


# the capture script's probes (ath12k-kprobe-capture.sh --print-probes)
KNOWN_PROBES = frozenset(['bank_cfg', 'bank_wr', 'cc_cfg', 'dp_srng', 'dp_tx', 'dp_tx_ret', 'dst_init', 'hal_srng', 'hal_srng_ret', 'htc', 'htc_ret', 'htt_srng', 'idle_list', 'idle_rbm', 'link_addr', 'link_desc', 'link_desc_ret', 'reo_setup', 'shadow', 'src_init', 't2h', 'tcl', 'tx_comp', 'w32', 'wmi', 'wmi_ret', 'wmirx'])

# the payload probes' arrays: (names, elements each); a line not exactly so is withheld whole
PAYLOAD_ARRAYS = {"l1_wmi": (("d0", "d1", "d2", "d3"), 64), "l1_wmi_x": (("e0", "e1", "e2", "e3"), 64),
                  "l1_htc": (("d0",), 64), "l1_wmirx": (("d0", "d1"), 64), "l1_t2h": (("d0",), 16)}


def parse_val(v):
    if v.startswith("{"):
        out = []
        for x in v[1:-1].split(","):
            try:
                out.append(int(x.strip(), 0))
            except ValueError:
                return "BAD-ARRAY"
        return out
    try:
        return int(v, 0)
    except ValueError:
        return v


def parse(lines):
    evs = []
    for raw in lines:
        if raw.startswith("#"):
            continue
        m = LINE.match(raw.rstrip("\n"))
        if not m:
            continue
        rest = m.group("rest")
        loc = ""
        if rest.startswith("("):
            depth, i = 0, 0
            for i, ch in enumerate(rest):
                depth += ch == "("
                depth -= ch == ")"
                if depth == 0:
                    break
            loc, rest = rest[1:i], rest[i + 1:].strip()
        raw_args = dict(ARG.findall(rest)) if m.group("ev").startswith("l1_") else {}
        a = {k: parse_val(v) for k, v in raw_args.items()} if m.group("ev").startswith("l1_") else {"text": rest}
        if m.group("ev").startswith("l1_") and len(ARG.findall(rest)) != len(raw_args):
            a = {"unparsed": 1}   # a field given twice
        if "REDACTED-UNPARSED" in rest:
            a["unparsed"] = 1
        spec = PAYLOAD_ARRAYS.get(m.group("ev"))
        if spec:
            ok = all(isinstance(a.get(k), list) and len(a[k]) == spec[1] and all(x <= 0xFFFFFFFF for x in a[k])
                     for k in spec[0])
            ok = ok and re.fullmatch(r"\d+", raw_args.get("len", "")) is not None
            if m.group("ev") in ("l1_wmi", "l1_wmi_x"):
                ok = ok and re.fullmatch(r"0x[0-9a-fA-F]+", raw_args.get("cmd", "")) is not None
            if m.group("ev") in ("l1_wmi", "l1_htc"):
                ok = ok and re.fullmatch(r"\d+", raw_args.get("eid", "")) is not None
            if not ok:
                a = {"unparsed": 1}
        if any(v == "BAD-ARRAY" for v in a.values()):
            a = {"unparsed": 1}
        if m.group("ev").startswith("l1_") and "unparsed" not in a and not valid_fields(m.group("ev"), a):
            a = {"unparsed": 1}   # every field: its probe's own, in its type, width and length
        if m.group("ev").startswith("l1_") and m.group("ev")[3:] not in KNOWN_PROBES:
            continue   # not one of the capture script's probes: not even its name is kept
        if not m.group("ev").startswith("l1_") and m.group("ev") != "tracing_mark_write":
            continue
        pm = re.search(r"-(\d+)$", m.group("task").strip())
        evs.append(Ev(float(m.group("ts")), int(m.group("cpu")), int(pm.group(1)) if pm else -1, m.group("ev"), loc, a, raw))
    return evs


def words_to_bytes(ws, wsize=4):
    return b"".join(struct.pack("<I" if wsize == 4 else "<Q", w) for w in ws)


class Decoder:
    def __init__(self, layouts, show_mac=False, brief=False, w32=True):
        self.L = layouts
        self.E = layouts["enums"]
        self.S = layouts["structs"]
        self.inv = {}
        for k, d in self.E.items():  # on a shared value prefer the real name over FIRST_/LAST_/MAX markers
            inv = self.inv[k] = {}
            for n, v in d.items():
                if v not in inv or re.search(r"(^|_)(FIRST|LAST|MAX)(_|$)", inv[v]):
                    inv[v] = n
        self.show_mac, self.brief, self.w32 = show_mac, brief, w32
        self.macs = {}
        self.out = []
        self.tag_struct = self._tag_map()
        self._guess = {}
        self.wmi_eids = set()
        self.rings = {}  # ring_id -> dict
        self.shadow = []
        self.mem = None
        self.reg_ctx = {}  # register offset -> label (from hw_init)

    # ---- helpers
    def en(self, enum, v, strip=""):
        n = self.inv.get(enum, {}).get(v)
        if n is None:
            return f"{v:#x}"
        return n[len(strip):] if strip and n.startswith(strip) else n

    def mac(self, b):
        b = bytes(b[:6])
        if self.show_mac:
            return ":".join(f"{x:02x}" for x in b)
        if b == b"\0" * 6:
            return "00:00:00:00:00:00"
        if b == b"\xff" * 6:
            return "ff:ff:ff:ff:ff:ff"
        if b not in self.macs:
            self.macs[b] = f"MAC#{len(self.macs) + 1}"
        return self.macs[b]

    def p(self, s=""):
        self.out.append(s)

    def mask_of(self, data, hide=()):
        """1 for each byte not to be printed: known MAC addresses, and the hide ranges (network names, frames)"""
        masked = bytearray(len(data))
        for a, b in hide:
            masked[max(a, 0):max(b, 0)] = b"\1" * len(masked[max(a, 0):max(b, 0)])
        if not self.show_mac:
            for m0 in self.macs:
                if m0 in (b"\0" * 6, b"\xff" * 6):
                    continue  # zero and broadcast are not addresses worth hiding
                for m in (m0, m0[::-1]):   # in either byte order
                    i = data.find(m)
                    while i >= 0:
                        masked[i:i + 6] = b"\1" * 6
                        i = data.find(m, i + 1)
        return masked

    def hexstr(self, data, hide=(), limit=64):
        m = self.mask_of(data, hide)
        return "".join(".." if m[i] else f"{c:02x}" for i, c in enumerate(data[:limit])) + ("..." if len(data) > limit else "")

    def hexdump(self, data, indent="      ", hide=()):
        if self.brief or not data:
            return
        masked = self.mask_of(data, hide)
        prev, star = None, False
        for o in range(0, len(data), 16):
            chunk = data[o:o + 16]
            hx = " ".join(".." if masked[o + i] else f"{c:02x}" for i, c in enumerate(chunk))
            if hx == prev and o + 16 < len(data):
                if not star:
                    self.p(f"{indent}*")
                    star = True
                continue
            prev, star = hx, False
            self.p(f"{indent}{o:04x}: {hx}")

    def _tag_map(self):
        m = {}
        tags = self.E.get("wmi_tlv_tag", {})
        manual = {"WMI_TAG_RESOURCE_CONFIG": "ath12k_wmi_resource_config_params",
                  "WMI_TAG_CHANNEL": "ath12k_wmi_channel_params", "WMI_TAG_INIT_CMD": "wmi_init_cmd",
                  "WMI_TAG_WLAN_HOST_MEMORY_CHUNK": "ath12k_wmi_host_mem_chunk_params",
                  "WMI_TAG_PDEV_SET_HW_MODE_CMD": "ath12k_wmi_pdev_set_hw_mode_cmd",
                  "WMI_TAG_VDEV_TXRX_STREAMS": "ath12k_wmi_vdev_txrx_streams_params",
                  "WMI_TAG_VHT_RATE_SET": "ath12k_wmi_vht_rate_set_params",
                  "WMI_TAG_HE_RATE_SET": "ath12k_wmi_he_rate_set_params",
                  "WMI_TAG_EHT_RATE_SET": "ath12k_wmi_eht_rate_set_params",
                  "WMI_TAG_WMM_PARAMS": "wmi_wmm_params",
                  "WMI_TAG_MGMT_RX_HDR": "ath12k_wmi_mgmt_rx_params",
                  "WMI_TAG_SERVICE_READY_EVENT": "wmi_service_ready_event",
                  "WMI_TAG_MGMT_TX_SEND_CMD": "wmi_mgmt_send_cmd",
                  "WMI_TAG_VDEV_START_RESPONSE_EVENT": "wmi_vdev_start_resp_event",
                  "WMI_TAG_VDEV_INSTALL_KEY_COMPLETE_EVENT": "wmi_vdev_install_key_compl_event",
                  "WMI_TAG_REORDER_QUEUE_SETUP_CMD": "wmi_peer_reorder_queue_setup_cmd",
                  "WMI_TAG_REORDER_QUEUE_REMOVE_CMD": "wmi_peer_reorder_queue_remove_cmd",
                  "WMI_TAG_READY_EVENT": "ath12k_wmi_ready_event_min_params",
                  "WMI_TAG_MAC_PHY_CAPABILITIES": "ath12k_wmi_mac_phy_caps_params",
                  "WMI_TAG_HAL_REG_CAPABILITIES_EXT": "ath12k_wmi_hal_reg_caps_ext_params",
                  "WMI_TAG_SOC_HAL_REG_CAPABILITIES": "ath12k_wmi_soc_hal_reg_caps_params",
                  "WMI_TAG_SET_INIT_COUNTRY_CMD": "wmi_init_country_cmd",
                  "WMI_TAG_MLO_PEER_ASSOC_PARAMS": "wmi_peer_assoc_mlo_params",
                  "WMI_TAG_MLO_PEER_CREATE_PARAMS": "wmi_peer_create_mlo_params",
                  "WMI_TAG_MLO_VDEV_CREATE_PARAMS": "wmi_vdev_create_mlo_params",
                  "WMI_TAG_MLO_VDEV_START_PARAMS": "wmi_vdev_start_mlo_params",
                  "WMI_TAG_STA_POWERSAVE_MODE_CMD": "wmi_pdev_set_ps_mode_cmd",
                  "WMI_TAG_DMA_RING_CFG_REQ": "ath12k_wmi_pdev_dma_ring_cfg_req_cmd"}
        for tn, tv in tags.items():
            x = tn[len("WMI_TAG_"):].lower()
            cands = [manual.get(tn, "")] + [f"wmi_{x}", f"wmi_{x}_cmd", f"ath12k_wmi_{x}_params", f"ath12k_wmi_{x}",
                                            f"wmi_{x}_params", f"wmi_{x}_event", f"wmi_{x}_fixed_param",
                                            f"ath12k_wmi_{x}_cmd", f"wmi_{x}_hdr"]
            for c in cands:
                if c and c in self.S:
                    m[tv] = c
                    break
        return m

    def guess_struct(self, tag, tn, size):
        """an unmapped tag: the struct of the same size sharing the most name words (at least two)"""
        key = (tag, size)
        if key in self._guess:
            return self._guess[key]
        words = set(tn.lower().split("_")) - {"cmd", "event", "params", "param", "fixed"}
        best, score = None, 1
        for n, st in self.S.items():
            if st["size"] != size or not st["fields"] or st["fields"][0][0] not in ("tlv_header", "header"):
                continue
            sw = set(n.split("_")) - {"wmi", "ath12k", "cmd", "event", "params", "param", "arg", "fixed"}
            sc = len(words & sw)
            if sc > score:
                best, score = n, sc
        self._guess[key] = best
        return best

    def fields(self, sname, data, base_has_hdr=True, skip=("tlv_header", "header")):
        """name=value list of a struct laid over data (data starts at the struct's first byte). A field (other than an
        address field, shown as a pseudonym) overlapping the bytes of a known MAC address is withheld."""
        st = self.S.get(sname)
        if not st:
            return []
        macmask = self.mask_of(data)
        out = []
        for name, off, size, bitoff, bitsz, el in st["fields"]:
            if name.split(".")[0] in skip:
                continue
            if off + size > len(data):
                break
            chunk = data[off:off + size]
            is_addr = size == 6 and (name.endswith(".addr") or "mac" in name or "bssid" in name)
            known = [m for m in self.macs if m not in (b"\0" * 6, b"\xff" * 6)] if not self.show_mac else []
            step = el if el and size > 8 else size
            flipped = b"".join(chunk[i:i + step][::-1] + b"\x00" for i in range(0, size, max(step, 1)))
            if not is_addr and any(m in flipped for m in known):   # the value as it would be printed spells an address
                out.append((name, "<withheld>"))
                continue
            if not is_addr and any(macmask[off:off + max(size, 1)]):
                out.append((name, "<withheld>"))
                continue
            if bitsz:
                v = bits(int.from_bytes(data[off:off + 8].ljust(8, b"\0"), "little"), bitoff, bitsz)
                out.append((name, v))
            elif size == 6 and (name.endswith(".addr") or "mac" in name or "bssid" in name):
                out.append((name, self.mac(chunk)))
            elif name.endswith(".padding"):
                continue
            elif el and size > 8:
                if el == 1 and "ssid" in name:
                    out.append((name, "<name not shown>"))
                elif el == 1:
                    out.append((name, self.hexstr(chunk, limit=size)))
                else:
                    out.append((name, "[" + ",".join(f"{int.from_bytes(chunk[i:i + el], 'little'):#x}"
                                                     for i in range(0, size, el)) + "]"))
            elif size in (1, 2, 4, 8):
                out.append((name, int.from_bytes(chunk, "little")))
            else:
                out.append((name, chunk.hex()))
        return out

    @staticmethod
    def fmt_fields(fs):
        parts = []
        for n, v in fs:
            if isinstance(v, int):
                parts.append(f"{n}={v:#x}" if v > 9 else f"{n}={v}")
            else:
                parts.append(f"{n}={v}")
        return " ".join(parts)

    # ---- WMI
    def tlvs(self, data):
        off, out = 0, []
        while off + 4 <= len(data):
            hdr = int.from_bytes(data[off:off + 4], "little")
            tag, ln = hdr >> 16, hdr & 0xFFFF
            if off + 4 + ln > len(data) or (tag == 0 and ln == 0):
                out.append((None, data[off:]))
                break
            out.append((tag, data[off:off + 4 + ln]))
            off += 4 + ln
        return out

    PLAIN_ARRAYS = ("l1_tcl", "l1_tx_comp", "l1_hal_srng", "l1_src_init", "l1_dst_init", "l1_shadow", "l1_link_desc_ret",
                    "l1_idle_list")

    def has_mac(self, data):
        """a known (not zero or broadcast) MAC address in data, in either byte order"""
        return any(m in data or m[::-1] in data for m in self.macs if m not in (b"\0" * 6, b"\xff" * 6))

    def holds_mac(self, a):
        """the arrays of a non-payload probe, as bytes, hold a known (not zero or broadcast) MAC address"""
        data = b""
        for k, v in a.items():
            w = 8 if k in ("s", "banks", "sbuf") else 4
            vals = v if isinstance(v, list) else [v] if isinstance(v, int) and not k.startswith("_") else []
            if isinstance(v, list):
                data += words_to_bytes(v, w)
            for x in vals:   # each value also as written, most significant byte first, and scalars on their own
                x &= 0xFFFFFFFFFFFFFFFF
                data += b"\x00" + x.to_bytes(8, "big") + b"\x00"
                if not isinstance(v, list):
                    data += x.to_bytes(8, "little") + b"\x00"
        return self.has_mac(data)

    FRAME_CMDS = ("MGMT_TX_SEND_CMDID", "MGMT_TX_CMDID", "MGMT_RX_EVENTID")
    NAME_CMDS = ("START_SCAN_CMDID",)

    # the capture's own rules (ath12k-kprobe-capture.sh), applied again so that an older or unfiltered trace prints nothing more
    KEYCUT = 108
    DENY_CMD = (0x402E, 0x402F, 0x501A, 0x19001, 0x18001, 0x7003, 0x7007, 0xD004, 0x2C009, 0x2C001, 0x2B002)
    RX_DENY = (0x5007, 0x19001)
    RX_KEEP = (0x1, 0x2, 0x3, 0x4009, 0x4022, 0x401B, 0x5001, 0x5002, 0x5003, 0x5006, 0x6001, 0x6005, 0x6006, 0x6007, 0x7006,
               0x3A001, 0x3A002, 0x3A003)

    def hidden(self, data, cmdname, cmd=None, event=False):
        """byte ranges of a WMI payload (from its first TLV) never printed raw: key material and denied commands, frames
        (past frame control) in management TX/RX, the name and BSSID lists of scans, VDEV_START's ssid, events outside the
        allowlist past their first TLV, and anything after a TLV that does not parse"""
        # every rule that applies, by the command id and by the first TLV's tag, accumulated (no rule cancels another)
        n = len(data)
        hide = []
        tc = self.tag_cmd(data)
        cmds = {c for c in (cmd, tc) if c is not None}
        if not event:
            if cmds & {0x5009}:
                hide.append((self.KEYCUT, n))
            if cmds & set(self.DENY_CMD) or any(0xB000 <= c <= 0xBFFF or 0x19000 <= c <= 0x19FFF for c in cmds):
                hide.append((4, n))   # denied commands, and the whole ROAM and GTK groups
            if cmds & {0x5003, 0x5004}:
                hide.append((28, 60))       # VDEV_START/RESTART's ssid, by the command id too
        else:
            if cmd in self.RX_DENY or (cmd is not None and (0xB000 <= cmd <= 0xBFFF or 0x19000 <= cmd <= 0x19FFF)) \
                    or (tc is not None and tc not in (0x3001, 0x7008, 0x7006, 0x5003)):
                hide.append((0, n))   # denied events, the ROAM/GTK groups, a key-bearing first TLV
            if cmd not in self.RX_KEEP and n >= 4:
                hide.append((4 + (int.from_bytes(data[:4], "little") & 0xFFFF), n))
        names = {cmdname} | {self.en("wmi_tlv_cmd_id", c, "WMI_") for c in cmds}
        off = 0
        for i, (tag, tb) in enumerate(self.tlvs(data)):
            if tag is None:
                hide.append((off, n))
                break
            tn = self.en("wmi_tlv_tag", tag, "WMI_TAG_")
            if names & set(self.FRAME_CMDS) and tn == "ARRAY_BYTE":
                hide.append((off + 4 + 2, off + len(tb)))
                for o in (4, 10, 16):  # register the frame's addresses (from the bytes as captured) for masking elsewhere
                    if len(tb) >= 4 + o + 6:
                        self.mac(tb[4 + o:4 + o + 6])
            elif names & set(self.NAME_CMDS) and i > 0 and tn in ("ARRAY_BYTE", "ARRAY_FIXED_STRUCT"):
                hide.append((off + 4, off + len(tb)))
            elif tn == "VDEV_START_REQUEST_CMD":
                hide.append((off + 28, off + 60))
            off += len(tb)
        return hide

    SENSITIVE_TAGS = {"START_SCAN_CMD": 0x3001, "MGMT_TX_SEND_CMD": 0x7008, "MGMT_TX_HDR": 0x7006, "VDEV_START_REQUEST_CMD": 0x5003,
                      "VDEV_INSTALL_KEY_CMD": 0x5009, "GTK_OFFLOAD_CMD": 0x19001, "PDEV_UPDATE_PMK_CACHE_CMD": 0x402E,
                      "PDEV_UPDATE_FILS_HLP_PKT_CMD": 0x402F, "VDEV_ENCRYPT_DECRYPT_DATA_REQ_CMD": 0x501A,
                      "NLO_CONFIG_CMD": 0x18001, "BCN_TMPL_CMD": 0x7003, "PRB_TMPL_CMD": 0x7007, "EXTSCAN_START_CMD": 0x2C001,
                      "EXTSCAN_CONFIGURE_HOTLIST_SSID_MONITOR_CMD": 0x2C009, "LPI_START_SCAN_CMD": 0x2B002}

    def tag_cmd(self, payload):
        """the command id a sensitive first TLV belongs to (None if the first TLV is not a sensitive one)"""
        if len(payload) < 4:
            return None
        tn = self.en("wmi_tlv_tag", int.from_bytes(payload[:4], "little") >> 16, "WMI_TAG_")
        if tn not in ("VDEV_INSTALL_KEY_CMD", "VDEV_INSTALL_KEY_COMPLETE_EVENT") and \
                any(x in tn for x in ("ROAM", "PMK", "GTK", "FILS", "KEY_MATERIAL", "IGTK")):
            return 0x19001   # roaming / PMK / GTK / FILS / key material: denied like GTK_OFFLOAD
        return self.SENSITIVE_TAGS.get(tn)

    @staticmethod
    def blank(data, hide):
        """data with the hidden ranges zeroed (what the field decoders may see)"""
        b = bytearray(data)
        for a, z in hide:
            b[max(a, 0):max(z, 0)] = bytes(len(b[max(a, 0):max(z, 0)]))
        return bytes(b)

    def frame(self, body, indent):
        """an 802.11 management frame: type and addresses (as pseudonyms), never the body"""
        if len(body) < 2:
            return
        fc = int.from_bytes(body[:2], "little")
        st = (fc >> 4) & 0xF
        names = {0: "assoc req", 1: "assoc resp", 2: "reassoc req", 3: "reassoc resp", 4: "probe req", 5: "probe resp",
                 8: "beacon", 10: "disassoc", 11: "auth", 12: "deauth", 13: "action"}
        addrs = [self.mac(body[o:o + 6]) for o in (4, 10, 16) if len(body) >= o + 6]
        self.p(f"{indent}  frame: {names.get(st, f'subtype {st}') if (fc >> 2) & 3 == 0 else f'type {(fc >> 2) & 3}'}"
               f" fc {fc:#06x} {' '.join(addrs)} ({max(len(body) - 24, 0)} body bytes not shown)")

    def decode_tlvs(self, data, cmdname, indent="    "):
        for tag, tb in self.tlvs(data):
            if tag is None:
                self.p(f"{indent}(trailing {len(tb)} bytes)")
                continue
            tn = self.en("wmi_tlv_tag", tag, "WMI_TAG_")
            body = tb[4:]
            if tn.startswith("ARRAY"):
                hide = []
                if cmdname in self.FRAME_CMDS and tn == "ARRAY_BYTE":
                    hide = [(2, len(body))]
                elif cmdname in self.NAME_CMDS and tn in ("ARRAY_BYTE", "ARRAY_FIXED_STRUCT"):
                    hide = [(0, len(body))]
                self.p(f"{indent}{tn} len {len(body)}" + (f": {self.hexstr(body, hide)}"
                                                          if body and tn != "ARRAY_STRUCT" else ""))
                if cmdname in self.FRAME_CMDS and tn == "ARRAY_BYTE":
                    self.frame(body, indent)
                if tn == "ARRAY_STRUCT":
                    self.decode_tlvs(body, cmdname, indent + "  ")
                continue
            sname = self.tag_struct.get(tag) or self.guess_struct(tag, tn, len(tb))
            fs = []
            if sname:  # most structs start with their TLV header, some (event bodies) do not
                hdr = self.S[sname]["fields"][0][0] in ("tlv_header", "header")
                fs = self.fields(sname, tb if hdr else body)
            self.p(f"{indent}{tn} ({len(body)} B{', ' + sname if sname else ''})")
            if fs:
                self.p(f"{indent}  " + self.fmt_fields(self.annotate(tn, fs)))

    def annotate(self, tn, fs):
        d = dict(fs)
        out = list(fs)
        extra = []
        if tn == "VDEV_SET_PARAM_CMD" and "param_id" in d:
            extra.append(("PARAM", self.en("wmi_tlv_vdev_param", d["param_id"], "WMI_VDEV_PARAM_")))
        elif tn == "PDEV_SET_PARAM_CMD" and "param_id" in d:
            extra.append(("PARAM", self.en("wmi_tlv_pdev_param", d["param_id"], "WMI_PDEV_PARAM_")))
        elif tn == "PEER_SET_PARAM_CMD" and "param_id" in d:
            extra.append(("PARAM", self.en("wmi_peer_param", d["param_id"], "WMI_PEER_")))
        elif tn == "PEER_ASSOC_COMPLETE_CMD":
            f = d.get("peer_flags", 0)
            names = [n[len("WMI_PEER_"):] for n, v in self.E.get("wmi_tlv_peer_flags", {}).items() if f & v]
            extra.append(("FLAGS", "|".join(names) or "0"))
            if "peer_phymode" in d:
                extra.append(("PHYMODE", self.en("wmi_phy_mode", d["peer_phymode"], "MODE_")))
        elif tn == "VDEV_CREATE_CMD" and "vdev_type" in d:
            extra.append(("TYPE", self.en("wmi_vdev_type", d["vdev_type"], "WMI_VDEV_TYPE_")))
        elif tn == "RESOURCE_CONFIG":
            f2 = d.get("flags2", 0)
            n = [nm for b, nm in FLAGS2.items() if b != 4 and f2 & (1 << b)]
            n.append(f"peer_metadata_v{bits(f2, 4, 2)}")
            n += [f"bit{b}" for b in range(32) if f2 & (1 << b) and b not in FLAGS2 and b != 5]
            extra.append(("FLAGS2", "|".join(n)))
            hs = d.get("host_service_flags", 0)
            extra.append(("HOST_SVC", "|".join(nm for b, nm in HOST_SVC.items() if hs & (1 << b)) or "0"))
        elif tn == "CHANNEL" and "info" in d:
            extra.append(("MODE", self.en("wmi_phy_mode", d["info"] & 0x3F, "MODE_")))
        return out + extra

    def wmi_cmd(self, e, t):
        a = e.a
        data = words_to_bytes(sum((a.get(f"d{i}", []) for i in range(4)), []))
        if e.extra:
            data += e.extra
        ln = a.get("len", 0)
        data = data[:ln]
        cmd = a.get("cmd")
        if not isinstance(cmd, int) or not isinstance(a.get("len"), int):
            self.p(f"{t}  WMI   payload withheld (no valid command id or length)")
            return
        name = self.en("wmi_tlv_cmd_id", cmd, "WMI_")
        ret = a.get("_ret")
        rs = "" if ret is None else (f" -> ret {ret}" if ret else " -> ok")
        self.p(f"{t}  WMI   {cmd:#07x} {name} len {ln} eid {a.get('eid', '?')}{rs}"
               + (" [payload truncated in trace]" if ln > len(data) else ""))
        if a.get("unparsed"):
            self.p("    (payload redacted: line did not parse)")
            return
        hide = self.hidden(data, name, cmd)
        tc = self.tag_cmd(data)
        if tc is not None and tc != cmd:   # the first TLV says otherwise: its rules too
            name = self.en("wmi_tlv_cmd_id", tc, "WMI_")
            hide = hide + self.hidden(data, name, tc)
        self.decode_tlvs(self.blank(data, hide), name)
        self.hexdump(data, hide=hide)

    def wmi_evt(self, e, t):
        a = e.a
        data = words_to_bytes(a.get("d0", []) + a.get("d1", []))
        ln = a.get("len", 0)
        data = data[:ln]
        if len(data) < 4:
            self.p(f"{t}  WMIEV (short, len {ln})")
            return
        eid = int.from_bytes(data[:4], "little") & 0xFFFFFF
        name = self.en("wmi_tlv_event_id", eid, "WMI_")
        self.p(f"{t}  WMIEV {eid:#07x} {name} len {ln}")
        hide = self.hidden(data[4:], name, eid, event=True)
        self.decode_tlvs(self.blank(data[4:], hide), name)
        self.hexdump(data[4:], hide=hide)

    # ---- HTT
    def htc(self, e, t):
        a = e.a
        eid = a.get("eid")
        if eid in self.wmi_eids:
            return  # the WMI command itself is in l1_wmi
        data = words_to_bytes(a.get("d0", []))[:a.get("len", 0)]
        if not data:
            self.p(f"{t}  HTC   eid {eid} len {a.get('len')}")
            return
        c24 = int.from_bytes(data[:4], "little") & 0xFFFFFF if len(data) >= 4 else 0
        # a WMI command (by its header's id or by its first TLV), on any endpoint: every rule that applies, together
        tagcmd = self.tag_cmd(data[4:])
        iswmi = bool(c24) and (c24 in self.inv.get("wmi_tlv_cmd_id", {}) or 0xB000 <= c24 <= 0xBFFF or 0x19000 <= c24 <= 0x19FFF)
        if tagcmd is not None or iswmi:
            hide = []
            for cid in {c for c in (tagcmd, c24 if iswmi else None) if c is not None}:
                wn = self.en("wmi_tlv_cmd_id", cid, "WMI_")
                hide += [(a_ + 4, z + 4) for a_, z in self.hidden(data[4:], wn, cid)]
            wn = self.en("wmi_tlv_cmd_id", tagcmd if tagcmd is not None else c24, "WMI_")
            self.p(f"{t}  HTC   eid {eid} carries WMI {wn} len {len(data)}{self.ret_str(a)}")
            self.decode_tlvs(self.blank(data, hide)[4:], wn)   # also registers its addresses for masking
            self.hexdump(data, hide=hide)
            return
        if eid == 0:  # HTC control (service connect...), not HTT
            self.p(f"{t}  HTC   control endpoint len {a.get('len')}{self.ret_str(a)}")
            self.hexdump(data)
            return
        mt = data[0]
        name = self.en("htt_h2t_msg_type", mt, "HTT_H2T_MSG_TYPE_")
        self.p(f"{t}  HTT>  eid {eid} {name} len {len(data)}{self.ret_str(a)}")
        if self.has_mac(data):
            self.p("      fields withheld (the message holds a known MAC address)")
            self.hexdump(data)
            return
        w = [int.from_bytes(data[i:i + 4], "little") for i in range(0, len(data) - len(data) % 4, 4)]
        if mt == 0xB and len(w) >= 13:
            i0, i1, intr, i2 = w[0], w[3], w[11], w[12]
            self.p(f"      pdev {bits(i0, 8, 8)} ring_id {bits(i0, 16, 8)}"
                   f" ({self.en('htt_srng_ring_id', bits(i0, 16, 8), 'HTT_')}) ring_type"
                   f" {self.en('htt_srng_ring_type', bits(i0, 24, 8), 'HTT_')}; base {w[2]:#x}:{w[1]:08x};"
                   f" size {bits(i1, 0, 16)} words, entry {bits(i1, 16, 8)} words, flags"
                   f"{' LOOP_CNT_DIS' if i1 >> 25 & 1 else ''}{' MSI_SWAP' if i1 >> 27 & 1 else ''}"
                   f"{' HOST_FW_SWAP' if i1 >> 28 & 1 else ''}{' TLV_SWAP' if i1 >> 29 & 1 else ''} (info1 {i1:#x})")
            self.p(f"      head ptr {w[5]:#x}:{w[4]:08x} tail ptr {w[7]:#x}:{w[6]:08x} msi {w[9]:#x}:{w[8]:08x}"
                   f" data {w[10]:#x}; intr batch {bits(intr, 0, 15)} sw_mode {bits(intr, 15, 1)}"
                   f" timer {bits(intr, 16, 16)}; low_thresh {bits(i2, 0, 16)} prefetch {bits(i2, 16, 3)}"
                   f" resp_req {bits(i2, 19, 1)}" + (f"; extra words {[hex(x) for x in w[13:]]}" if len(w) > 13 else ""))
        elif mt == 0 and len(w) >= 1:
            opts = []
            for x in w[1:]:
                opts.append(f"option tag {bits(x, 0, 8)} len {bits(x, 8, 8)} value {bits(x, 16, 16)}"
                            + (" (TCL metadata version)" if bits(x, 0, 8) == 1 else ""))
            self.p("      " + ("; ".join(opts) or "no options"))
        elif mt == 0xC and w:
            self.p(f"      pdev {bits(w[0], 8, 8)} ring_id {bits(w[0], 16, 8)} ss {bits(w[0], 24, 1)}"
                   f" ps {bits(w[0], 25, 1)} offset_valid {bits(w[0], 26, 1)} rxmon {bits(w[0], 28, 1)}")
        c24 = int.from_bytes(data[:4], "little") & 0xFFFFFF if len(data) >= 4 else -1
        hide = [(4 + self.KEYCUT, len(data))] if c24 == 0x5009 else [(8, len(data))] if c24 in self.DENY_CMD else []
        self.hexdump(data, hide=hide)

    def t2h(self, e, t):
        data = words_to_bytes(e.a.get("d0", []))[:e.a.get("len", 0)]
        if not data:
            return
        mt = data[0]
        w = [int.from_bytes(data[i:i + 4], "little") for i in range(0, len(data) - len(data) % 4, 4)]
        name = self.en("htt_t2h_msg_type", mt, "HTT_T2H_MSG_TYPE_")
        extra = ""
        if mt in (0x3, 0x4, 0x1E, 0x1F, 0x29, 0x2B) and len(data) >= 10:
            self.mac(data[4:8] + data[8:10])  # peer map/unmap (incl. MLO): the address at bytes 4-9, masked from here on
        if mt == 0 and w:
            extra = f" version {bits(w[0], 16, 8)}.{bits(w[0], 8, 8)}"
        elif mt in (0x3, 0x1E, 0x2B) and len(w) >= 3:
            # htt_t2h_peer_map_event: info (vdev 15:8, peer 31:16), mac_addr_l32, info1 (mac h16 15:0, hw_peer_id 31:16
            # for map/map2), info2 (map2: ast_hash 15:0, next_hop 16; map3: hw_peer_id 15:0, ast_hash 31:16)
            macb = data[4:8] + data[8:10]
            w3 = w[3] if len(w) > 3 else 0
            if mt == 0x2B:
                hw, ah = bits(w3, 0, 16), bits(w3, 16, 16)
            else:
                hw, ah = bits(w[2], 16, 16), bits(w3, 0, 16)
            extra = (f" vdev {bits(w[0], 8, 8)} peer {bits(w[0], 16, 16)} mac {self.mac(macb)} hw_peer_id {hw}"
                     f" ast_hash {ah}" + (f" next_hop {bits(w3, 16, 1)}" if mt == 0x1E else ""))
        elif mt in (0x4, 0x1F) and w:
            extra = f" peer {bits(w[0], 8, 16)}"
        self.p(f"{t}  HTT<  {name} len {len(data)}{extra}")
        if mt not in (0x1D,):
            self.hexdump(data, hide=[(4, len(data))] if mt == 0xB else [(16, len(data))] if mt == 0x8 else [])

    # ---- TX
    def tcl(self, e, t):
        d = e.a.get("desc", [])
        ti = words_to_bytes(e.a.get("ti", []))
        if len(d) < 8:
            self.p(f"{t}  TCL   (descriptor missing)")
            return
        self.p(f"{t}  TCL   descriptor words 0-7: {' '.join(f'{x:08x}' for x in d)}")
        self.p(f"      (our log's words 1-7: {' '.join(f'{x:08x}' for x in d[1:])})")
        w1, i0, i1, i2, i3, i4, i5 = d[1:8]
        md = bits(i1, 16, 16)
        mdt = bits(md, 0, 2)
        mds = (f"type {mdt} valid_htt {bits(md, 2, 1)} " + (f"vdev {bits(md, 3, 8)} pdev {bits(md, 11, 2)}"
                                                           f" host_inspected {bits(md, 13, 1)}" if mdt == 1 else
                                                           f"peer {bits(md, 3, 13)}" if mdt == 0 else
                                                           f"gsn {bits(md, 3, 12)}"))
        self.p(f"      buf {bits(w1, 0, 8):#x}:{d[0]:08x} rbm {bits(w1, 8, 4)} cookie {bits(w1, 12, 20):#x};"
               f" cmd_type {bits(i0, 0, 1)} desc_type {bits(i0, 1, 1)} bank {bits(i0, 2, 6)}"
               f" tx_notify {bits(i0, 8, 3)} hdr_len_sel {bits(i0, 11, 1)} ts_valid {bits(i0, 31, 1)}")
        self.p(f"      metadata {md:#06x} ({mds}); len {bits(i2, 0, 16)} cksum {bits(i2, 16, 5):#x}"
               f" to_fw {bits(i2, 21, 1)} pkt_offset {bits(i2, 23, 9)}")
        self.p(f"      tid_overwrite {bits(i3, 0, 1)} flow_override_en {bits(i3, 1, 1)} classify {bits(i3, 2, 2)}"
               f" tid {bits(i3, 4, 4)} flow_override {bits(i3, 8, 1)} pmac {bits(i3, 9, 2)}"
               f" msdu_color {bits(i3, 11, 2)} vdev {bits(i3, 24, 8)}; search_index {bits(i4, 0, 20)}"
               f" cache_set {bits(i4, 20, 4)} idx_lookup_override {bits(i4, 24, 1)}; ring_id {bits(i5, 20, 8)}"
               f" looping {bits(i5, 28, 4)}")
        if ti:
            fs = self.fields("hal_tx_info", ti, skip=())
            fd = dict(fs)
            if "encap_type" in fd:
                fs.append(("ENCAP", self.en("hal_tcl_encap_type", fd["encap_type"], "HAL_TCL_ENCAP_TYPE_")))
            if "encrypt_type" in fd:
                fs.append(("ENCRYPT", self.en("hal_encrypt_type", fd["encrypt_type"], "HAL_ENCRYPT_TYPE_")))
            self.p("      hal_tx_info: " + self.fmt_fields(fs))

    @staticmethod
    def ret_str(a):
        r = a.get("_ret")
        return "" if r is None else (f" -> ret {r}" if r else " -> ok")

    def bank(self, v):
        return " ".join(f"{n} {bits(v, lo, w)}" for n, lo, w in BANK_BITS) + \
            f" (encap {self.en('hal_tcl_encap_type', bits(v, 1, 2), 'HAL_TCL_ENCAP_TYPE_')})"

    def tx_status(self, ts):
        fs = self.fields("hal_tx_status", words_to_bytes(ts), skip=())
        d = dict(fs)
        fs.append(("SRC", self.en("hal_wbm_rel_src_module", d.get("buf_rel_source", -1), "HAL_WBM_REL_SRC_MODULE_")))
        fs.append(("STATUS", self.en("hal_wbm_tqm_rel_reason", d.get("status", -1), "HAL_WBM_TQM_REL_REASON_")))
        return self.fmt_fields(fs)

    # ---- rings
    def ring_label(self, rid):
        r = self.rings.get(rid, {})
        tn = r.get("type")
        return f"ring {rid}" + (f" {self.en('hal_ring_type', tn, 'HAL_')}#{r.get('num')}" if tn is not None else "")

    def hw_init(self, e, t, kind):
        s = e.a.get("s", [])
        if len(s) < 20:
            return
        raw = words_to_bytes(s, 8)
        mem = e.a.get("mem")
        self.mem = mem
        f = dict(self.fields("hal_srng", raw, skip=("lock", "lock_key")))
        rid = f.get("ring_id", -1)
        r = self.rings.setdefault(rid, {})
        hw = [int.from_bytes(raw[0x54 + 4 * i:0x58 + 4 * i], "little") for i in range(2)]
        r.update(kind=kind, entries=f.get("num_entries"), esz=f.get("entry_size"), base=f.get("ring_base_paddr"),
                 flags=f.get("flags"), msi=f.get("msi_addr"), msi_data=f.get("msi_data"), r0=hw[0], r2=hw[1],
                 batch=f.get("intr_batch_cntr_thres_entries"), timer=f.get("intr_timer_thres_us"))
        if kind == "src":
            hp, tp = f.get("u.src_ring.hp_addr", 0), f.get("u.src_ring.tp_addr", 0)
        else:
            hp, tp = f.get("u.dst_ring.hp_addr", 0), f.get("u.dst_ring.tp_addr", 0)

        def where(addr):
            if mem and 0 <= addr - mem < 0x2000000:
                off = addr - mem
                if SHADOW_BASE <= off < SHADOW_BASE + 160:
                    return f"shadow[{(off - SHADOW_BASE) // 4}] reg {off:#x}"
                return f"reg {off:#x}"
            return "host memory"
        r["hp"], r["tp"] = where(hp), where(tp)
        names = SRC_R0 if kind == "src" else DST_R0
        for o, n in names.items():
            self.reg_ctx[hw[0] + o] = f"{self.ring_label(rid)} R0 {n}"
        self.reg_ctx[hw[1]] = f"{self.ring_label(rid)} R2 HP"
        self.reg_ctx[hw[1] + 4] = f"{self.ring_label(rid)} R2 TP"
        self.p(f"{t}  RING  {kind} hw_init {self.ring_label(rid)}: {r['entries']} x {r['esz']} words at {r['base']:#x},"
               f" flags {r['flags']:#x}, msi {r['msi']:#x}/{r['msi_data']:#x}, R0 {hw[0]:#x} R2 {hw[1]:#x},"
               f" HP at {r['hp']}, TP at {r['tp']}")

    def reg_name(self, off):
        if SHADOW_BASE <= off < SHADOW_BASE + 160:
            i = (off - SHADOW_BASE) // 4
            tgt = self.shadow[i] if i < len(self.shadow) else None
            return f"SHADOW[{i}]" + (f" -> {tgt:#x} {self.reg_ctx.get(tgt, FIXED_REGS.get(tgt, ''))}".rstrip()
                                     if tgt is not None else "")
        return self.reg_ctx.get(off) or FIXED_REGS.get(off) or (
            "WBM+%#x" % (off - WBM) if WBM <= off < WBM + 0x4000 else
            "REO+%#x" % (off - REO) if REO <= off < REO + 0x4000 else
            "TCL+%#x" % (off - TCL) if TCL <= off < TCL + 0x4000 else "")

    # ---- driver
    def run(self, evs):
        if not evs:
            self.p("no events")
            return
        # pair returns with calls (same task, innermost open call), join wmi_x to its wmi (same task, cmd and length,
        # either order: both probes sit on the same instruction)
        pend, wmis, xs = {}, {}, {}

        def who(e):  # the task; the idle task (pid 0) and unknown ones are per CPU
            return e.pid if e.pid > 0 else (e.pid, e.cpu)
        self.who = who
        for e in evs:
            base = e.name[:-4] if e.name.endswith("_ret") else None
            if e.name in ("l1_wmi", "l1_htc", "l1_dp_tx", "l1_hal_srng"):
                pend.setdefault((who(e), e.name), []).append(e)
            elif base in ("l1_wmi", "l1_htc", "l1_dp_tx", "l1_hal_srng"):
                lst = pend.get((who(e), base), [])
                for c in reversed(lst):
                    if base != "l1_wmi" or c.a.get("cmd") == e.a.get("cmd"):
                        r = e.a.get("ret")
                        c.a["_ret"] = r if isinstance(r, int) and -(1 << 31) <= r < (1 << 31) else "<withheld>"
                        lst.remove(c)
                        break
            if e.name == "l1_wmi_ret":  # the call is over: its halves can no longer be joined
                for d in (wmis, xs):
                    for k in [k for k in d if k[0] == who(e)]:
                        del d[k]
            if e.name in ("l1_wmi", "l1_wmi_x"):
                key = (who(e), e.cpu, e.a.get("cmd"), e.a.get("len"))
                mine, other = (wmis, xs) if e.name == "l1_wmi" else (xs, wmis)
                cand = [o for o in other.get(key, []) if abs(o.ts - e.ts) < 0.001]  # the same call: same instant
                if cand:
                    o = cand[0]
                    other[key].remove(o)
                    w, x = (e, o) if e.name == "l1_wmi" else (o, e)
                    w.extra = words_to_bytes(sum((x.a.get(f"e{i}", []) for i in range(4)), []))
                else:
                    mine.setdefault(key, []).append(e)
            if e.name == "l1_wmi":
                self.wmi_eids.add(e.a.get("eid"))
        # MAC addresses first, so the hex dumps can hide them everywhere
        saved_out = self.out
        self.out = []
        brief = self.brief
        self.brief = True
        for e in evs:
            if e.name == "l1_wmi":
                self.wmi_cmd(e, "")
            elif e.name == "l1_wmirx":
                self.wmi_evt(e, "")
            elif e.name == "l1_t2h":
                self.t2h(e, "")
            elif e.name == "l1_htc":
                self.htc(e, "")
        self.out, self.brief = saved_out, brief
        self.rings = {}
        t0 = next((e.ts for e in evs if e.name == "tracing_mark_write" and re.search(r"L1 (bind|module reload)",
                                                                                      e.a["text"])), None)
        what = "the bind mark" if t0 is not None else "the first event"
        t0 = evs[0].ts if t0 is None else t0
        self.p(f"# ath12k trace, {len(evs)} events, t=0 at {what} ({t0:.6f}), times in ms")
        counts = {}
        link = []
        tcls = []
        last_dptx = {}
        idle = {}
        for e in evs:
            counts[e.name] = counts.get(e.name, 0) + 1
            t = f"{(e.ts - t0) * 1000:+11.3f}"
            a = e.a
            n = e.name
            if a.get("unparsed"):
                self.p(f"{t}  {n}: payload line redacted whole (did not parse)")
            elif n not in ("l1_wmi", "l1_wmi_x", "l1_htc", "l1_wmirx", "l1_t2h", "tracing_mark_write") and self.holds_mac(a):
                self.p(f"{t}  {n}: withheld (its arrays hold a known MAC address)")
            elif n == "tracing_mark_write":
                ok = re.fullmatch(r"L1 (bind [0-9a-f]{4}:[0-9a-f]{2}:[0-9a-f]{2}\.[0-7]|interface up after \d+ s|nmcli connection up|"
                                  r"interface state: (connected|activating|idle)|ping gateway rc=\d+|ping 223\.5\.5\.5 rc=\d+|end|\(marker withheld\))",
                                  a["text"].strip())
                self.p(f"{t}  ---- {a['text'].strip() if ok else 'L1 (marker withheld)'}")
            elif n == "l1_wmi":
                self.wmi_cmd(e, t)
            elif n == "l1_wmirx":
                self.wmi_evt(e, t)
            elif n == "l1_htc":
                self.htc(e, t)
            elif n == "l1_t2h":
                self.t2h(e, t)
            elif n == "l1_tcl":
                self.tcl(e, t)
                st = last_dptx.get(self.who(e))
                tcls.append((t, e, st[-1] if st else None))
            elif n == "l1_dp_tx":
                last_dptx.setdefault(self.who(e), []).append(e)
                proto = a.get("proto", 0)
                proto = ((proto & 0xFF) << 8) | (proto >> 8)
                self.p(f"{t}  TX    dp_tx len {a.get('len')} ethertype {proto:#06x}"
                       f"{' (EAPOL)' if proto == 0x888E else ''} vdev {a.get('vdev')} mcast {a.get('mcast')}"
                       f"{self.ret_str(a)}")
            elif n == "l1_tx_comp":
                self.p(f"{t}  TXC   ring {a.get('ring')}: {self.tx_status(a.get('ts', []))}")
            elif n == "l1_bank_cfg":
                self.p(f"{t}  BANK  vdev {a.get('vdev')} config {a.get('cfg', 0):#x}: {self.bank(a.get('cfg', 0))}")
            elif n == "l1_bank_wr":
                self.p(f"{t}  BANK  write bank {a.get('bank')} = {a.get('cfg', 0):#x} (reg {0xA4408C + 4 * a.get('bank', 0):#x})")
            elif n == "l1_dp_srng":
                self.p(f"{t}  SRNG  dp_srng_setup {self.en('hal_ring_type', a.get('rtype', -1), 'HAL_')}#{a.get('num')}"
                       f" mac {a.get('mac_id')} entries {a.get('n')} -> ret {a.get('ret')} ring_id {a.get('ring_id')}"
                       f" paddr {a.get('paddr', 0):#x} size {a.get('size')}")
            elif n == "l1_hal_srng":
                prm = words_to_bytes(a.get("prm", []))
                fs = self.fields("hal_srng_params", prm, skip=("ring_base_vaddr",))
                self.p(f"{t}  SRNG  hal_srng_setup {self.en('hal_ring_type', a.get('rtype', -1), 'HAL_')}#{a.get('num')}"
                       f" mac {a.get('mac_id')} -> ring_id {a.get('_ret')}: {self.fmt_fields(fs)}")
                rid = a.get("_ret")
                if isinstance(rid, int) and rid >= 0:
                    self.rings.setdefault(rid, {}).update(type=a.get("rtype"), num=a.get("num"), mac=a.get("mac_id"))
            elif n in ("l1_src_init", "l1_dst_init"):
                self.hw_init(e, t, "src" if n == "l1_src_init" else "dst")
            elif n == "l1_shadow":
                regs = a.get("regs", [])
                cnt = a.get("n", 0)
                self.shadow = regs[:cnt]
                i = cnt - 1
                if 0 <= i < len(regs):
                    self.p(f"{t}  SHDW  shadow[{i}] (reg {SHADOW_BASE + 4 * i:#x}) -> {regs[i]:#x} for"
                           f" {self.en('hal_ring_type', a.get('rtype', -1), 'HAL_')}#{a.get('num')}"
                           f" -> ret {a.get('ret')}")
            elif n == "l1_htt_srng":
                self.p(f"{t}  SRNG  htt_srng_setup ring_id {a.get('ring_id')} mac {a.get('mac_id')}"
                       f" type {self.en('hal_ring_type', a.get('rtype', -1), 'HAL_')}")
            elif n == "l1_link_desc":
                idle.update(setup=a, t=t)
                self.p(f"{t}  IDLE  link_desc_setup ring_type {self.en('hal_ring_type', a.get('rtype', -1), 'HAL_')}"
                       f" n_link_desc {a.get('n')} ring {a.get('ring_id')} entries {a.get('ents')} x {a.get('esz')}"
                       f" words base {a.get('base', 0):#x}")
            elif n == "l1_link_desc_ret":
                b = a.get("banks", [])
                banks = [(b[i + 3], b[i + 4] & 0xFFFFFFFF) for i in range(0, len(b) - 4, 5) if b[i + 3]]
                idle.setdefault("banks", banks)
                self.p(f"{t}  IDLE  link_desc_setup -> ret {a.get('ret')}; banks (paddr, size):"
                       f" {', '.join(f'{p:#x}/{s:#x}' for p, s in banks)}")
                if link:
                    self.p(f"{t}  IDLE  ... {len(link)} link descriptor(s) written in this set-up")
                    idle.setdefault("links", []).extend(link)
                    link = []
            elif n == "l1_link_addr":
                link.append(a)
            elif n == "l1_idle_list":
                idle["scatter"] = a
                sb = a.get("sbuf", [])
                self.p(f"{t}  IDLE  scatter idle list: nsbufs {a.get('nsbufs')} tot_link_desc {a.get('tot')}"
                       f" end_offset {a.get('end')}; buffers {', '.join(f'{sb[i]:#x}' for i in range(0, min(2 * max(a.get('nsbufs', 0), 0), len(sb)), 2))}")
            elif n == "l1_idle_rbm":
                idle["rbm"] = a.get("rbm")
                self.p(f"{t}  IDLE  idle-link RBM {a.get('rbm')}"
                       f" ({self.en('hal_rx_buf_return_buf_manager', a.get('rbm', -1), 'HAL_RX_BUF_RBM_')}) device {a.get('dev')}")
            elif n == "l1_reo_setup":
                self.p(f"{t}  REO   hw_setup ring_hash_map {a.get('map', 0):#x}")
            elif n == "l1_cc_cfg":
                self.p(f"{t}  CC    cookie conversion config")
            elif n == "l1_w32":
                if self.w32:
                    off = a.get("off", 0)
                    self.p(f"{t}  W32   {off:#08x} = {a.get('val', 0):#010x}  {self.reg_name(off)}")
            elif n == "l1_dp_tx_ret":
                st = last_dptx.get(self.who(e))
                if st:
                    st.pop()
            elif n.endswith("_ret") or n in ("l1_wmi_x",):
                pass
            elif n.startswith("l1_"):
                self.p(f"{t}  {n} {a}")
        if link:
            idle.setdefault("links", []).extend(link)
        self.summaries(counts, tcls, idle)
        self.final_mask()

    def final_mask(self):
        """last guard over every printed line: its hex digits, run together, must not spell a known address in either byte
        order (separators such as ':' or ' ' could split one across fields); such a line is withheld"""
        if self.show_mac:
            return
        pats = set()
        for m in self.macs:
            if m in (b"\0" * 6, b"\xff" * 6):
                continue
            pats.add(m.hex())
            pats.add(m[::-1].hex())
        if not pats:
            return
        out = []
        for line_ in self.out:
            digits = re.sub(r"0x", "", line_.lower())
            digits = re.sub(r"[^0-9a-f]", "", digits)
            out.append("      (line withheld: it could spell a known MAC address)" if any(p in digits for p in pats) else line_)
        self.out = out

    def summaries(self, counts, tcls, idle):
        self.p("")
        self.p("## Rings (hal_srng_setup / hw_init)")
        for rid in sorted(k for k in self.rings if isinstance(k, int)):
            r = self.rings[rid]
            if "entries" not in r:
                continue
            self.p(f"  {self.ring_label(rid):32s} {r.get('kind', '?')} {r['entries']:5d} x {r['esz']:2d} words"
                   f" base {r['base']:#011x} flags {r['flags']:#x} batch {r.get('batch')} timer {r.get('timer')}"
                   f" msi {r['msi']:#x}/{r['msi_data']:#x} HP {r['hp']} TP {r['tp']}")
        if self.shadow:
            self.p("## Shadow registers (index: register -> shadowed register)")
            for i, tgt in enumerate(self.shadow):
                self.p(f"  [{i:2d}] {SHADOW_BASE + 4 * i:#05x} -> {tgt:#x} {self.reg_ctx.get(tgt, '')}")
        self.p("## WBM idle link set-up")
        if "setup" in idle:
            a = idle["setup"]
            self.p(f"  n_link_desc {a.get('n')} (ring type {self.en('hal_ring_type', a.get('rtype', -1), 'HAL_')}),"
                   f" ring {a.get('ring_id')}: {a.get('ents')} entries x {a.get('esz')} words, base {a.get('base', 0):#x}")
        for p_, s in idle.get("banks", []):
            self.p(f"  bank paddr {p_:#x} size {s:#x} ({s // 128} descriptors of 128 bytes)")
        if "scatter" in idle:
            a = idle["scatter"]
            self.p(f"  scatter list: {a.get('nsbufs')} buffers, tot_link_desc {a.get('tot')}, end_offset {a.get('end')}")
        else:
            self.p("  no scatter list (the link descriptors went into the WBM idle link ring itself)")
        links = idle.get("links", [])
        if links:
            self.p(f"  {len(links)} link descriptor(s); rbm {sorted(set(x.get('rbm') for x in links))};"
                   " cookie = ((id + 0x4000) << 3) | bank, id counting down per bank")
            show = links[:4] + ([None] if len(links) > 8 else []) + links[-4:] if len(links) > 8 else links
            for x in show:
                if x is None:
                    self.p("    ...")
                    continue
                c, pa, rbm = x.get("cookie", 0), x.get("paddr", 0), x.get("rbm", 0)
                w0 = pa & 0xFFFFFFFF
                w1 = (pa >> 32 & 0xFF) | (rbm & 0xF) << 8 | (c & 0xFFFFF) << 12
                self.p(f"    desc {x.get('desc', 0):#x}: cookie {c:#x} (id {(c >> 3) - 0x4000:#x} bank {c & 7})"
                       f" paddr {pa:#x} rbm {rbm} -> entry words {w0:08x} {w1:08x}")
        self.p("## TCL descriptors (one per transmitted frame)")
        for t, e, dp in tcls:
            d = e.a.get("desc", [])
            ctx = ""
            if dp is not None:
                pr = dp.a.get("proto", 0)
                pr = ((pr & 0xFF) << 8) | (pr >> 8)
                ctx = f" len {dp.a.get('len')} ethertype {pr:#06x}{' EAPOL' if pr == 0x888E else ''}"
            self.p(f"  {t}{ctx}: {' '.join(f'{x:08x}' for x in d)}")
        self.p("## Events per probe")
        for k in sorted(counts):
            self.p(f"  {k:24s} {counts[k]}")
        if self.macs and not self.show_mac:
            self.p(f"## {len(self.macs)} MAC address(es) shown as MAC#n (--show-mac for the real ones)")


def main(argv):
    args = [a for a in argv[1:] if not a.startswith("--")]
    opts = [a for a in argv[1:] if a.startswith("--")]
    lay = os.path.join(os.path.dirname(os.path.abspath(__file__)), "ath12k-btf-layouts.json")
    for i, a in enumerate(argv):
        if a == "--layouts" and i + 1 < len(argv):
            lay = argv[i + 1]
            args = [x for x in args if x != lay]
    if not args:
        print(__doc__)
        return 2
    with open(lay) as f:
        layouts = json.load(f)
    with open(args[0], errors="replace") as f:
        evs = parse(f)
    d = Decoder(layouts, show_mac="--show-mac" in opts, brief="--brief" in opts, w32="--no-w32" not in opts)
    d.run(evs)
    sys.stdout.write("\n".join(d.out) + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
