#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# ath12k-kprobe-capture.sh CONNECTION: on the tablet's Linux (Armbian 7.3.4-edge-sm8750), as root, detached. Records what the
# working ath12k driver sends the WCN7860 during a WPA2 join, with runtime kprobes only (no module rebuild, no packages):
#   - every WMI command (id, length, first 1024 bytes) and its return code; every WMI event (id, first 512 bytes, see privacy);
#   - every HTC send (HTT H2T messages: SRNG set-up, version request, ...) and every HTT T2H message (first 64 bytes);
#   - every TCL data descriptor (all 8 words, read back after ath12k_wifi7_hal_tx_cmd_desc_setup) with its hal_tx_info, each
#     ath12k_wifi7_dp_tx (length, ethertype, vdev) and its return code, every TX completion status;
#   - the TCL bank configuration (computed value and the register write);
#   - the ring set-up (ath12k_dp_srng_setup, ath12k_hal_srng_setup with its params, the hw_init of every UMAC ring with its
#     hal_srng, the shadow register map), the WBM idle link set-up (link_desc_setup with its banks, every link descriptor's
#     cookie/address/RBM, the scatter list, the idle-link RBM), REO hw set-up, cookie conversion;
#   - register writes (ath12k_pci_write32) to the shadow registers (0x8fc-0x99f) and the UMAC DP units WBM/REO/TCL
#     (0xa30000-0xa4ffff); L1_W32_ALL=1 records every register write instead.
# Nothing is changed until every check passes (root, tracefs, the connection and its network name, the device bound, this
# kernel's BTF the one the offsets were checked against, a private trace instance, the essential probes enabled). Then the PCI
# function is unbound from ath12k_wifi7_pci and bound again (the same as a module reload), so the whole start-up is in the trace;
# NetworkManager joins CONNECTION, the gateway and 223.5.5.5 are pinged over it; then the device is checked bound, the trace saved
# (redacted), every probe and the instance removed (also on error or SIGTERM). Wi-Fi is down about 15-25 s; the run takes about
# 30-60 s. A watchdog sends SIGTERM at 100 s and, if the run is still alive at 160 s, kills it and recovers by itself.
#
# Run:   sudo systemd-run --unit=l1-ath12k-cap --collect /bin/sh /tmp/ath12k-kprobe-capture.sh <connection>
# Watch: journalctl -fu l1-ath12k-cap     Result: /var/tmp/ath12k-kcap-<time>/ (root only, 0700/0600)
# Offline (no root): sh ath12k-kprobe-capture.sh --print-probes        the probe table, as it would be written
#                    L1_SSID_HEX=.. sh ath12k-kprobe-capture.sh --redact < raw > redacted   the privacy filter alone
#                    sh ath12k-kprobe-capture.sh --redact-program      its awk program (tests run it with other awks)
#
# Privacy, applied in memory before anything reaches the disk (the raw ring buffer is never written out). The filter fails
# closed: a payload line that does not parse exactly keeps only its header, an unknown line with an array is dropped.
#   - payload bytes past each message's own length are zeroed (the probes read whole 256-byte blocks);
#   - WMI_VDEV_INSTALL_KEY: the fixed fields (TLV header .. group_key_id, 108 bytes) kept, the key array zeroed;
#     WMI_PDEV_UPDATE_PMK_CACHE, WMI_PDEV_UPDATE_FILS_HLP_PKT, WMI_VDEV_ENCRYPT_DECRYPT_DATA_REQ and WMI_GTK_OFFLOAD zeroed
#     but for the first TLV header; HTC sends on a WMI endpoint keep only the WMI header (the payload is in l1_wmi);
#   - WMI events: the full payload only for an allowlist (ready/service/vdev/peer/regulatory/mgmt-tx completion); others keep
#     their first TLV (fixed fields) only, so management frames (beacons, EAPOL never comes this way) are dropped;
#     GTK offload status and encrypt/decrypt responses zeroed;
#   - HTT T2H: SEC_IND zeroed, PKTLOG and PPDU_STATS cut to 16 bytes;
#   - the network name (SSID of CONNECTION, from NetworkManager; the run stops if it cannot be read) zeroed wherever its bytes
#     appear (3+ bytes), as an information element or a wmi_ssid (any length), and its pieces at a captured block's edge;
#   - run.log never has the connection's or the network's name; dmesg.txt keeps only driver lines, the name masked;
#   - TX: descriptors only (the frame's IOVA, length and fields), never frame contents; no EAPOL payload is read at all.
#   - management frames in WMI_MGMT_TX keep only their frame control (addresses and body zeroed); START_SCAN's name and BSSID
#     lists and IEs, VDEV_START's ssid zeroed; every saved Wi-Fi network's name masked, not only CONNECTION's;
# MAC addresses stay in the root-only trace; decode-ath12k-trace.py prints them as pseudonyms.
set -u
# L1_TEST_ROOT (offline smoke test only): a directory standing in for /, with fake tools in its bin/
R=${L1_TEST_ROOT:-}
PATH=${R:+$R/bin:}/usr/sbin:/usr/bin:/sbin:/bin
GROUP=l1
DRVNAME=ath12k_wifi7_pci
# sha256 of /sys/kernel/btf/{vmlinux,ath12k,ath12k_wifi7} the numeric offsets below were checked against (decode side: btf.py)
BTF_VMLINUX=4adffa3a4aed1cb90c08d4ebd04c43960ec4f8c1e7473173bfa8d78cf072f297
BTF_ATH12K=72ae385e62548d383d77bcf0f239f44e1fe179f6761e46369da22cf3057a009c
BTF_WIFI7=0708bb3ebc1eddd74bc8a509633d03602bebd1192e3287e893749f6c79308562

# The probes. One per line: kind;name;place;BTF form;numeric form;filter. Array fields always last (the redaction relies on it).
# Offsets (BTF of 7.3.4-edge-sm8750): sk_buff len 112, data 200, protocol 176; ath12k_wmi_pdev eid 8; ath12k_base mem 4888,
# hal.shadow_reg_addr 41044, hal.num_shadow_reg_configured 41204; ath12k_link_vif vdev_id 0; dp_srng paddr 24, size 32,
# ring_id 36; hal_srng ring_id 0, ring_base_paddr 8, num_entries 24, entry_size 36 (whole struct 160 bytes).
probe_table() {
	cat <<'EOF'
p;wmi;ath12k:ath12k_wmi_cmd_send;eid=wmi->eid:u32 cmd=cmd_id:x32 len=skb->len:u32 d0=+0(skb->data):x32[64] d1=+256(skb->data):x32[64] d2=+512(skb->data):x32[64] d3=+768(skb->data):x32[64];eid=+8($arg1):u32 cmd=$arg3:x32 len=+112($arg2):u32 d0=+0(+200($arg2)):x32[64] d1=+256(+200($arg2)):x32[64] d2=+512(+200($arg2)):x32[64] d3=+768(+200($arg2)):x32[64];
r;wmi_ret;ath12k:ath12k_wmi_cmd_send;ret=$retval:s32 cmd=cmd_id:x32;ret=$retval:s32 cmd=$arg3:x32;
p;htc;ath12k:ath12k_htc_send;eid=eid:u32 len=skb->len:u32 d0=+0(skb->data):x32[64];eid=$arg2:u32 len=+112($arg3):u32 d0=+0(+200($arg3)):x32[64];
r;htc_ret;ath12k:ath12k_htc_send;ret=$retval:s32 eid=eid:u32;ret=$retval:s32 eid=$arg2:u32;
p;wmirx;ath12k:ath12k_wmi_op_rx;len=skb->len:u32 d0=+0(skb->data):x32[64] d1=+256(skb->data):x32[64];len=+112($arg2):u32 d0=+0(+200($arg2)):x32[64] d1=+256(+200($arg2)):x32[64];
p;t2h;ath12k:ath12k_dp_htt_htc_t2h_msg_handler;len=skb->len:u32 d0=+0(skb->data):x32[16];len=+112($arg2):u32 d0=+0(+200($arg2)):x32[16];
p;htt_srng;ath12k:ath12k_dp_tx_htt_srng_setup;ring_id=ring_id:u32 mac_id=mac_id:s32 rtype=ring_type:s32;ring_id=$arg2:u32 mac_id=$arg3:s32 rtype=$arg4:s32;
r;dp_srng;ath12k:ath12k_dp_srng_setup;ret=$retval:s32 rtype=type:s32 num=ring_num:s32 mac_id=mac_id:s32 n=num_entries:s32 paddr=ring->paddr:x64 size=ring->size:s32 ring_id=ring->ring_id:u32;ret=$retval:s32 rtype=$arg3:s32 num=$arg4:s32 mac_id=$arg5:s32 n=$arg6:s32 paddr=+24($arg2):x64 size=+32($arg2):s32 ring_id=+36($arg2):u32;
p;hal_srng;ath12k:ath12k_hal_srng_setup;rtype=type:s32 num=ring_num:s32 mac_id=mac_id:s32 prm=+0(params):x32[18];rtype=$arg2:s32 num=$arg3:s32 mac_id=$arg4:s32 prm=+0($arg5):x32[18];
r;hal_srng_ret;ath12k:ath12k_hal_srng_setup;ret=$retval:s32 rtype=type:s32 num=ring_num:s32 mac_id=mac_id:s32;ret=$retval:s32 rtype=$arg2:s32 num=$arg3:s32 mac_id=$arg4:s32;
p;src_init;ath12k_wifi7:ath12k_wifi7_hal_srng_src_hw_init;mem=ab->mem:x64 s=+0(srng):x64[20];mem=+4888($arg1):x64 s=+0($arg2):x64[20];
p;dst_init;ath12k_wifi7:ath12k_wifi7_hal_srng_dst_hw_init;mem=ab->mem:x64 s=+0(srng):x64[20];mem=+4888($arg1):x64 s=+0($arg2):x64[20];
r;shadow;ath12k_wifi7:ath12k_wifi7_hal_srng_update_shadow_config;;ret=$retval:s32 rtype=$arg2:s32 num=$arg3:s32 n=+41204($arg1):s32 regs=+41044($arg1):x32[40];
r;bank_cfg;ath12k_wifi7:ath12k_wifi7_dp_tx_get_vdev_bank_config;cfg=$retval:x32 vdev=arvif->vdev_id:u32;cfg=$retval:x32 vdev=+0($arg2):u32;
p;bank_wr;ath12k_wifi7:ath12k_wifi7_hal_tx_configure_bank_register;cfg=bank_config:x32 bank=bank_id:u8;cfg=$arg2:x32 bank=$arg3:u8;
p;dp_tx;ath12k_wifi7:ath12k_wifi7_dp_tx;len=skb->len:u32 proto=skb->protocol:x16 vdev=arvif->vdev_id:u32 mcast=is_mcast:u8;len=+112($arg4):u32 proto=+176($arg4):x16 vdev=+0($arg2):u32 mcast=$arg7:u8;
r;dp_tx_ret;ath12k_wifi7:ath12k_wifi7_dp_tx;ret=$retval:s32;ret=$retval:s32;
r;tcl;ath12k_wifi7:ath12k_wifi7_hal_tx_cmd_desc_setup;desc=+0(tcl_cmd):x32[8] ti=+0(ti):x32[16];desc=+0($arg2):x32[8] ti=+0($arg3):x32[16];
p;tx_comp;ath12k_wifi7:ath12k_wifi7_dp_tx_complete_msdu;ring=ring:s32 ts=+0(ts):x32[11];ring=$arg4:s32 ts=+0($arg3):x32[11];
p;link_desc;ath12k:ath12k_dp_link_desc_setup;rtype=ring_type:u32 n=n_link_desc:u32 ring_id=srng->ring_id:u8 ents=srng->num_entries:u32 esz=srng->entry_size:u32 base=srng->ring_base_paddr:x64;rtype=$arg3:u32 n=$arg5:u32 ring_id=+0($arg4):u8 ents=+24($arg4):u32 esz=+36($arg4):u32 base=+8($arg4):x64;
r;link_desc_ret;ath12k:ath12k_dp_link_desc_setup;ret=$retval:s32 rtype=ring_type:u32 banks=+0(link_desc_banks):x64[40];ret=$retval:s32 rtype=$arg3:u32 banks=+0($arg2):x64[40];
p;idle_list;ath12k_wifi7:ath12k_wifi7_hal_setup_link_idle_list;nsbufs=nsbufs:u32 tot=tot_link_desc:u32 end=end_offset:u32 sbuf=+0(sbuf):x64[32];nsbufs=$arg3:u32 tot=$arg4:u32 end=$arg5:u32 sbuf=+0($arg2):x64[32];
p;link_addr;ath12k_wifi7:ath12k_wifi7_hal_set_link_desc_addr;desc=desc:x64 cookie=cookie:x32 paddr=paddr:x64 rbm=rbm:u32;desc=$arg1:x64 cookie=$arg2:x32 paddr=$arg3:x64 rbm=$arg4:u32;
r;idle_rbm;ath12k_wifi7:ath12k_wifi7_hal_get_idle_link_rbm;rbm=$retval:u32 dev=device_id:u8;rbm=$retval:u32 dev=$arg2:u8;
p;reo_setup;ath12k_wifi7:ath12k_wifi7_hal_reo_hw_setup;map=ring_hash_map:x32;map=$arg2:x32;
p;cc_cfg;ath12k_wifi7:ath12k_wifi7_hal_cc_config;mem=ab->mem:x64;mem=+4888($arg1):x64;
p;w32;ath12k:ath12k_pci_write32;off=offset:x32 val=value:x32;off=$arg2:x32 val=$arg3:x32;W32FILTER
EOF
}
W32FILTER='(off >= 0x8fc && off < 0x9a0) || (off >= 0xa30000 && off < 0xa50000)'
ESSENTIAL="wmi htc tcl"   # without these the run is not worth taking Wi-Fi down for

# The privacy filter (POSIX awk: mawk, busybox, BSD; string operations only). Reads the raw trace, writes the redacted one.
# Fails closed: a payload line that does not parse exactly keeps only its header; an unknown line with an array is dropped.
REDACT_AWK='
function rep(c, n,   s) { s = ""; while (n > 0) { s = s c; n-- } return s }
function pad8(h) { h = tolower(h); sub(/^0x/, "", h); if (h !~ /^[0-9a-f]+$/) return ""; while (length(h) < 8) h = "0" h; return length(h) > 8 ? "" : h }
function norm(h) { h = tolower(h); sub(/^0x/, "", h); sub(/^0+/, "", h); return h == "" ? "0" : h }
function hexval(h,   i, v, c) { h = norm(h); v = 0; for (i = 1; i <= length(h); i++) { c = index("0123456789abcdef", substr(h, i, 1)); if (!c) return 0; v = v * 16 + c - 1 } return v }
# HEAD0 = the line up to the event name, HEAD = with the probe location, BD = the event'"'"'s own fields (never the task name)
function field(name) { if (match(BD, " " name "=[^ ]*")) return substr(BD, RSTART + length(name) + 2, RLENGTH - length(name) - 2); return "" }
function byte(o) { return (2 * o < length(B)) ? substr(B, 2 * o + 1, 2) : "00" }
function zero_from(o) { if (o < 0) o = 0; if (2 * o < length(B)) B = substr(B, 1, 2 * o) rep("0", length(B) - 2 * o) }
function zero_range(a, n) { if (n > 0) B = substr(B, 1, 2 * a) rep("0", 2 * n) substr(B, 2 * (a + n) + 1) }
# the arrays pfx0..pfx(narr-1), each of nw words; anything else is a parse failure
function load(pfx, narr, nw,   k, hdr, body, n, w, i, x) {
	B = ""; CUT = 0
	for (k = 0; k < narr; k++) {
		if (!match(BD, " " pfx k "=[{][^}]*[}]")) return 0
		if (CUT == 0) CUT = RSTART
		hdr = length(pfx) + 3
		body = substr(BD, RSTART + hdr + 1, RLENGTH - hdr - 2)
		n = split(body, w, ",")
		if (n != nw) return 0
		for (i = 1; i <= n; i++) { x = pad8(w[i]); if (x == "") return 0; B = B substr(x, 7, 2) substr(x, 5, 2) substr(x, 3, 2) substr(x, 1, 2) }
	}
	if (match(BD, " " pfx narr "=")) return 0
	if (index(substr(BD, 1, CUT - 1), "{")) return 0
	NARR = narr; NWORDS = nw
	return 1
}
function store(pfx,   out, k, i, p, s) {
	out = HEAD substr(BD, 1, CUT - 1); p = 1
	for (k = 0; k < NARR; k++) {
		s = ""
		for (i = 1; i <= NWORDS; i++) { s = s (i > 1 ? "," : "") "0x" substr(B, p + 6, 2) substr(B, p + 4, 2) substr(B, p + 2, 2) substr(B, p, 2); p += 8 }
		out = out " " pfx k "={" s "}"
	}
	emit(out)
}
function mask_pat(P,   start, p, q, L) {
	L = length(P); start = 1
	while ((p = index(substr(B, start), P)) > 0) {
		q = start + p - 1
		if ((q - 1) % 2 == 0) { B = substr(B, 1, q - 1) rep("0", L) substr(B, q + L); NSSID++; start = q + L }
		else start = q + 1
	}
}
# the network name: as a whole (3+ bytes), as an information element (00 len name), as a wmi_ssid (le32 len, name);
# a part of it (or a whole short one whose length byte was in the block before) at the edge of a captured block
function ssid_mask(trunc_end, cut_start,   i) {
	for (i = 1; i <= NS; i++) { SSID = SS[i]; ssid_mask1(trunc_end, cut_start) }
	# the known MAC addresses: replaced by 02:00:00:00:00:<n> (n = its place in L1_MAC_HEX), pieces at block edges zeroed
	for (i = 1; i <= NM; i++) { replace_pat(MM[i], PSEUDO[i]); SSID = MM[i]; ssid_mask1(trunc_end, cut_start) }
	# a known address put together again by neighbouring replacements: the whole payload goes
	for (i = 1; i <= NM; i++) if (aligned(MM[i]) || aligned(RV[i])) { zero_from(0); NMACZ++; break }   # (either byte order)
}
function aligned(P) { return aligned_in(P, B) }
# P at a byte boundary (an even position) anywhere in S: every occurrence is tried
function aligned_in(P, S,   start, p, q) {
	start = 1
	while ((p = index(substr(S, start), P)) > 0) { q = start + p - 1; if ((q - 1) % 2 == 0) return 1; start = q + 1 }
	return 0
}
function replace_pat(P, NEW,   start, p, q, L) {
	L = length(P); start = 1
	while ((p = index(substr(B, start), P)) > 0) {
		q = start + p - 1
		if ((q - 1) % 2 == 0) { B = substr(B, 1, q - 1) NEW substr(B, q + L); NMAC++; start = q + L }
		else start = q + 1
	}
}
function ssid_mask1(trunc_end, cut_start,   k, L, P, q, j, x) {
	L = length(SSID) / 2
	if (L >= 3) mask_pat(SSID)
	mask_pat("00" sprintf("%02x", L) SSID)
	mask_pat(sprintf("%02x", L) "000000" SSID)
	if (trunc_end) for (k = L; k >= 1; k--) if (substr(B, length(B) - 2 * k + 1) == substr(SSID, 1, 2 * k)) { zero_range(length(B) / 2 - k, k); NSSID++; break }
	if (cut_start) {
		# a length prefix split by the block edge: the rest of the prefix, then the name, at the start of this block
		P[1] = "00" sprintf("%02x", L); P[2] = sprintf("%02x", L) "000000"
		for (q = 1; q <= 2; q++) for (j = 1; 2 * j < length(P[q]); j++) {
			x = substr(P[q], 2 * j + 1) SSID
			if (substr(B, 1, length(x)) == x) { zero_range(0, length(x) / 2); NSSID++ }
		}
	}
	if (cut_start) for (k = L; k >= 1; k--) if (substr(B, 1, 2 * k) == substr(SSID, length(SSID) - 2 * k + 1)) { zero_range(0, k); NSSID++; break }
}
# every TLV after the first whose tag is in tags (" 17 19 " = ARRAY_BYTE, ARRAY_FIXED_STRUCT): its contents past keep bytes zeroed
function byte0(o) { return (2 * o < length(B0)) ? substr(B0, 2 * o + 1, 2) : "00" }
# (the TLVs are walked in B0, the payload as it came, so an earlier rule zeroing a header cannot hide a TLV from a later one)
function zero_tlvs(tags, keep,   o, n, tg, L, a, c) {
	o = 0; n = length(B0) / 2
	while (o + 4 <= n) {
		tg = hexval(byte0(o + 3) byte0(o + 2)); L = hexval(byte0(o + 1) byte0(o))
		if (o > 0 && index(tags, " " tg " ") && L > keep) { a = o + 4 + keep; c = L - keep; if (a + c > n) c = n - a; if (c > 0) zero_range(a, c) }
		o += 4 + L
	}
}
# the network-name fields of a WMI command laid out in B from offset 0
function name_fields(cmd) {
	if (cmd == "3001") zero_tlvs(" 17 19 ", 0)          # START_SCAN: the SSID and BSSID lists, the probe request IEs
	else if (cmd == "7008" || cmd == "7006") zero_tlvs(" 17 ", 2)    # MGMT_TX: the frame past its frame control (addresses too)
	else if (cmd == "5003" || cmd == "5004") zero_range(28, 32)   # VDEV_START/RESTART: wmi_ssid.ssid (the length stays)
	NNAME++
}
# a hex scalar (x32/x64: printed most significant first) whose little-endian bytes hold a known MAC address
function scalar_has_mac(   rest, x, s, k, i) {
	if (NM == 0) return 0
	rest = BD
	while (match(rest, /=0x[0-9a-fA-F]+/)) {
		x = tolower(substr(rest, RSTART + 3, RLENGTH - 3)); rest = substr(rest, RSTART + RLENGTH)
		while (length(x) < 16) x = "0" x
		B = ""; for (k = length(x) - 1; k >= 1; k -= 2) B = B substr(x, k, 2)
		for (i = 1; i <= NM; i++) if (aligned(MM[i]) || aligned(RV[i])) { NMACZ++; return 1 }
		B = x; for (i = 1; i <= NM; i++) if (aligned(MM[i]) || aligned(RV[i])) { NMACZ++; return 1 }   # as written too
	}
	return 0
}
# the arrays of a non-payload probe (x32 or x64 words) as bytes: does a known MAC address sit in them?
function plain_has_mac(   rest, body, n, w, i, x, s, k, nm, wd) {
	if (NM == 0) return 0
	B = ""; rest = BD
	while (match(rest, / [a-z0-9_]+=[{][^}]*[}]/)) {
		body = substr(rest, RSTART + 1, RLENGTH - 2); rest = substr(rest, RSTART + RLENGTH)
		nm = substr(body, 1, index(body, "=") - 1); body = substr(body, index(body, "=") + 2)
		wd = (nm == "s" || nm == "banks" || nm == "sbuf") ? 16 : 8   # the x64 arrays of src_init/dst_init, link_desc_ret, idle_list
		n = split(body, w, ",")
		for (i = 1; i <= n; i++) {
			x = tolower(w[i]); sub(/^0x/, "", x)
			if (x !~ /^[0-9a-f]+$/ || length(x) > wd) return 1
			while (length(x) < wd) x = "0" x
			for (k = 1; k <= NM; k++) if (aligned_in(MM[k], x)) { NMACZ++; return 1 }   # as written
			s = ""; for (k = length(x) - 1; k >= 1; k -= 2) s = s substr(x, k, 2)
			B = B s
		}
	}
	if (index(rest, "{") || index(rest, "}")) return 1   # an array cut short (no closing brace): not checked, not kept
	for (i = 1; i <= NM; i++) if (aligned(MM[i]) || aligned(RV[i])) { NMACZ++; return 1 }
	return 0
}
# every line goes out through here: if its hex digits, run together, spell a known address in either byte order (split across
# words, or written most significant byte first), the line is replaced
function emit(l,   d, i) {
	if (NM) {
		d = tolower(l); gsub(/0x/, "", d); gsub(/[^0-9a-f]/, "", d)
		for (i = 1; i <= NM; i++) if (index(d, MM[i]) || index(d, RV[i])) { print "REDACTED-MAC-LINE"; NMACZ++; return }
	}
	print l
}
function fail() {
	emit(HEAD0 "REDACTED-UNPARSED")
	NUNP++
}
BEGIN {
	# L1_SSID_HEX: the network names to mask, hex, separated by spaces (the joined one first, then every other saved one)
	NS = 0; n = split(tolower(ENVIRON["L1_SSID_HEX"]), a, " ")
	for (i = 1; i <= n; i++) if (a[i] ~ /^([0-9a-f][0-9a-f])+$/ && length(a[i]) <= 64) SS[++NS] = a[i]
	# L1_MAC_HEX: MAC addresses (12 hex digits each, spaces between): this device'"'"'s, its permanent one, the access points seen
	NM = 0; n = split(tolower(ENVIRON["L1_MAC_HEX"]), a, " ")
	for (i = 1; i <= n; i++) if (a[i] ~ /^[0-9a-f]+$/ && length(a[i]) == 12 && a[i] != "000000000000" && a[i] != "ffffffffffff") { MM[++NM] = a[i]; KNOWN[a[i]] = 1 }
	# pseudonyms 02:00:00:00:00:01.. skipping any value that is itself a known address
	j = 0; for (i = 1; i <= NM; i++) { do { j++; ps = "02" sprintf("%010x", j) } while (ps in KNOWN); PSEUDO[i] = ps }
	for (i = 1; i <= NM; i++) { RV[i] = ""; for (k = 11; k >= 1; k -= 2) RV[i] = RV[i] substr(MM[i], k, 2) }
	# commands that carry network names or frames: zeroed whole (after the first TLV header) or in their name/frame fields
	split("18001 7003 7007 d004 2c009 2c001 2b002", a, " "); for (i in a) DENY[a[i]] = 1
	split("3001 7008 7006 5003 5004", a, " "); for (i in a) NAMES[a[i]] = 1
	# the same commands by their first TLV tag (a wrong command id must not take the rules off)
	split("5b 29d 29f 249 90 67 68 12f 188 129", a, " "); for (i in a) TAGDENY[a[i]] = 1
	# and every roaming, PMK, GTK, FILS and key-material TLV (roam offload carries keys and network names)
	split("10a 148 149 14a 14b 14c 14d 15e 166 184 185 192 1ab 1af 1c4 1f0 268 298 29a 29c 29d 29e 29f 2a0 2a1 2a2 2ad 2b0 2b2 2e1 2e2 30 344 3b 3c 49 5b 6f 70 71 72 ae cd", a, " "); for (i in a) TAGDENY[a[i]] = 1
	TAGNAME["4d"] = "3001"; TAGNAME["1a6"] = "7008"; TAGNAME["9f"] = "7006"; TAGNAME["58"] = "5003"
	split("402e 402f 501a 19001", a, " "); for (i in a) DENY[a[i]] = 1
	split("1 2 3 4009 4022 401b 5001 5002 5003 5006 6001 6005 6006 6007 7006 3a001 3a002 3a003", a, " "); for (i in a) RXKEEP[a[i]] = 1
	split("5007 19001", a, " "); for (i in a) RXDENY[a[i]] = 1
	# each probe'"'"'s own fields (from the probe table) and the scalar ones'"'"' types (x hex, u/s decimal)
	FTYPE["l1_wmi eid"] = "u32"
	FTYPE["l1_wmi cmd"] = "x32"
	FTYPE["l1_wmi len"] = "u32"
	FTYPE["l1_wmi_ret ret"] = "s32"
	FTYPE["l1_wmi_ret cmd"] = "x32"
	FTYPE["l1_htc eid"] = "u32"
	FTYPE["l1_htc len"] = "u32"
	FTYPE["l1_htc_ret ret"] = "s32"
	FTYPE["l1_htc_ret eid"] = "u32"
	FTYPE["l1_wmirx len"] = "u32"
	FTYPE["l1_t2h len"] = "u32"
	FTYPE["l1_htt_srng ring_id"] = "u32"
	FTYPE["l1_htt_srng mac_id"] = "s32"
	FTYPE["l1_htt_srng rtype"] = "s32"
	FTYPE["l1_dp_srng ret"] = "s32"
	FTYPE["l1_dp_srng rtype"] = "s32"
	FTYPE["l1_dp_srng num"] = "s32"
	FTYPE["l1_dp_srng mac_id"] = "s32"
	FTYPE["l1_dp_srng n"] = "s32"
	FTYPE["l1_dp_srng paddr"] = "x64"
	FTYPE["l1_dp_srng size"] = "s32"
	FTYPE["l1_dp_srng ring_id"] = "u32"
	FTYPE["l1_hal_srng rtype"] = "s32"
	FTYPE["l1_hal_srng num"] = "s32"
	FTYPE["l1_hal_srng mac_id"] = "s32"
	FTYPE["l1_hal_srng_ret ret"] = "s32"
	FTYPE["l1_hal_srng_ret rtype"] = "s32"
	FTYPE["l1_hal_srng_ret num"] = "s32"
	FTYPE["l1_hal_srng_ret mac_id"] = "s32"
	FTYPE["l1_src_init mem"] = "x64"
	FTYPE["l1_dst_init mem"] = "x64"
	FTYPE["l1_shadow ret"] = "s32"
	FTYPE["l1_shadow rtype"] = "s32"
	FTYPE["l1_shadow num"] = "s32"
	FTYPE["l1_shadow n"] = "s32"
	FTYPE["l1_bank_cfg cfg"] = "x32"
	FTYPE["l1_bank_cfg vdev"] = "u32"
	FTYPE["l1_bank_wr cfg"] = "x32"
	FTYPE["l1_bank_wr bank"] = "u8"
	FTYPE["l1_dp_tx len"] = "u32"
	FTYPE["l1_dp_tx proto"] = "x16"
	FTYPE["l1_dp_tx vdev"] = "u32"
	FTYPE["l1_dp_tx mcast"] = "u8"
	FTYPE["l1_dp_tx_ret ret"] = "s32"
	FTYPE["l1_tx_comp ring"] = "s32"
	FTYPE["l1_link_desc rtype"] = "u32"
	FTYPE["l1_link_desc n"] = "u32"
	FTYPE["l1_link_desc ring_id"] = "u8"
	FTYPE["l1_link_desc ents"] = "u32"
	FTYPE["l1_link_desc esz"] = "u32"
	FTYPE["l1_link_desc base"] = "x64"
	FTYPE["l1_link_desc_ret ret"] = "s32"
	FTYPE["l1_link_desc_ret rtype"] = "u32"
	FTYPE["l1_idle_list nsbufs"] = "u32"
	FTYPE["l1_idle_list tot"] = "u32"
	FTYPE["l1_idle_list end"] = "u32"
	FTYPE["l1_link_addr desc"] = "x64"
	FTYPE["l1_link_addr cookie"] = "x32"
	FTYPE["l1_link_addr paddr"] = "x64"
	FTYPE["l1_link_addr rbm"] = "u32"
	FTYPE["l1_idle_rbm rbm"] = "u32"
	FTYPE["l1_idle_rbm dev"] = "u8"
	FTYPE["l1_reo_setup map"] = "x32"
	FTYPE["l1_cc_cfg mem"] = "x64"
	FTYPE["l1_w32 off"] = "x32"
	FTYPE["l1_w32 val"] = "x32"
	FIELDS["l1_wmi"] = " eid cmd len d0 d1 d2 d3 "
	FIELDS["l1_wmi_ret"] = " ret cmd "
	FIELDS["l1_htc"] = " eid len d0 "
	FIELDS["l1_htc_ret"] = " ret eid "
	FIELDS["l1_wmirx"] = " len d0 d1 "
	FIELDS["l1_t2h"] = " len d0 "
	FIELDS["l1_htt_srng"] = " ring_id mac_id rtype "
	FIELDS["l1_dp_srng"] = " ret rtype num mac_id n paddr size ring_id "
	FIELDS["l1_hal_srng"] = " rtype num mac_id prm "
	FIELDS["l1_hal_srng_ret"] = " ret rtype num mac_id "
	FIELDS["l1_src_init"] = " mem s "
	FIELDS["l1_dst_init"] = " mem s "
	FIELDS["l1_shadow"] = " ret rtype num n regs "
	FIELDS["l1_bank_cfg"] = " cfg vdev "
	FIELDS["l1_bank_wr"] = " cfg bank "
	FIELDS["l1_dp_tx"] = " len proto vdev mcast "
	FIELDS["l1_dp_tx_ret"] = " ret "
	FIELDS["l1_tcl"] = " desc ti "
	FIELDS["l1_tx_comp"] = " ring ts "
	FIELDS["l1_link_desc"] = " rtype n ring_id ents esz base "
	FIELDS["l1_link_desc_ret"] = " ret rtype banks "
	FIELDS["l1_idle_list"] = " nsbufs tot end sbuf "
	FIELDS["l1_link_addr"] = " desc cookie paddr rbm "
	FIELDS["l1_idle_rbm"] = " rbm dev "
	FIELDS["l1_reo_setup"] = " map "
	FIELDS["l1_cc_cfg"] = " mem "
	FIELDS["l1_w32"] = " off val "
	split("wmi wmi_ret htc htc_ret wmirx t2h htt_srng dp_srng hal_srng hal_srng_ret src_init dst_init shadow bank_cfg bank_wr dp_tx dp_tx_ret tcl tx_comp link_desc link_desc_ret idle_list link_addr idle_rbm reo_setup cc_cfg w32", a, " "); for (i in a) KNOWN["l1_" a[i]] = 1
	# the probes whose arrays hold no payload (descriptors, ring and idle-link set-up, register values)
	split("tcl tx_comp hal_srng src_init dst_init shadow link_desc_ret idle_list", a, " "); for (i in a) PLAIN["l1_" a[i]] = 1
}
{
	# the event: "-<pid> [<cpu>] <flags> <timestamp>: l1_<name>: (", whole (a task name, at most 15 characters, cannot hold it,
	# and a match cannot start in the task name and end with a timestamp and event name of its own)
	# the task name (comm) is never kept: any text could be in it
	# (the first "-<pid> [<cpu>] <flags> <timestamp>: <event>: ", which a comm of at most 15 characters cannot hold)
	if (match($0, /-[0-9]+ +[[][0-9]+[]] +[^ ]+ +[0-9]+[.][0-9]+: [a-z0-9_]+: /)) {
		# rebuilt from its parts: task-<pid> [<cpu>] ..... <timestamp>: (the flags column is not kept either)
		hd = substr($0, RSTART, RLENGTH); rest0 = substr($0, RSTART + RLENGTH)
		split(hd, hp, " ")
		$0 = "task" hp[1] " " hp[2] " ..... " hp[4] " " hp[5] " " rest0; BODY_SEEN = 1
	}
	else if ($0 ~ /^#/) next                                 # ftrace'"'"'s header comments: dropped (a task name could fake one)
	else if ($0 ~ /^CPU:[0-9]+ [[]LOST [0-9]+ EVENTS[]]$/) { emit($0); next }
	else { if (length($0)) { print "REDACTED-UNKNOWN-LINE"; NUNP++ }; next }
	# trace markers: only this script'"'"'s own, in their exact forms
	if (match($0, /^task-[0-9]+ +[[][0-9]+[]] +[^ ]+ +[0-9]+[.][0-9]+: tracing_mark_write: /)) {
		mk = substr($0, RSTART + RLENGTH)
		if (mk !~ /^L1 (bind [0-9a-f][0-9a-f][0-9a-f][0-9a-f]:[0-9a-f][0-9a-f]:[0-9a-f][0-9a-f][.][0-7]|interface up after [0-9]+ s|nmcli connection up|interface state: (connected|activating|idle)|ping gateway rc=[0-9]+|ping 223[.]5[.]5[.]5 rc=[0-9]+|end)$/) { $0 = substr($0, 1, RSTART + RLENGTH - 1) "L1 (marker withheld)"; NUNP++ }
		emit($0); next
	}
	if (!match($0, /^task-[0-9]+ +[[][0-9]+[]] +[^ ]+ +[0-9]+[.][0-9]+: l1_[a-z0-9_]+: [(]/)) {
		print "REDACTED-UNKNOWN-LINE"; NUNP++   # only l1 events (and the markers above) are ever kept
		next
	}
	HEAD0 = substr($0, 1, RSTART + RLENGTH - 2); rest = substr($0, RSTART + RLENGTH - 1)
	EV = HEAD0; sub(/: $/, "", EV); sub(/^.* /, "", EV)   # the last word before ": (": the event name (l1_w32 too)
	if (!(EV in KNOWN)) { print "REDACTED-UNKNOWN-LINE"; NUNP++; next }   # its very name could be anything
	p = index(rest, ") ")
	# the probe location is not kept (any text could sit between its parentheses): "()" stands for it
	if (p) { HEAD = HEAD0 "()"; BD = " " substr(rest, p + 2) } else if (rest ~ /^[(][^()]*[)]$/) { HEAD = HEAD0 "()"; BD = "" } else { fail(); next }
	# only this script'"'"'s probes, and a body of name=number or name={numbers} fields only
	if ($0 ~ /[\t\r\v\f]/) { fail(); next }   # spaces only: other whitespace could hide a field from the checks
	nb = split(BD, tok, " ")
	split("", seen)
	for (i = 1; i <= nb; i++) {
		# a scalar (hex or decimal) or an array of hex words only (the MAC checks read arrays as hex)
		if (tok[i] !~ /^[a-z0-9_]+=(0x[0-9a-fA-F]+|-?[0-9]+|[{](0x[0-9a-fA-F]+(,0x[0-9a-fA-F]+)*)?[}])$/) { fail(); next }
		fn = tok[i]; sub(/=.*/, "", fn); fv = tok[i]; sub(/^[^=]*=/, "", fv)
		if (!index(FIELDS[EV], " " fn " ")) { fail(); next }   # only the fields this probe defines
		if (fn in seen) { fail(); next }                       # each once
		seen[fn] = 1
		# and in its own type: hex fields as 0x.., decimal ones (u8/u32/s32: at most 4 bytes) as 10 digits at most
		ft = FTYPE[EV " " fn]; fk = substr(ft, 1, 1); fw = substr(ft, 2) + 0
		if (fk == "x" && (fv !~ /^0x[0-9a-fA-F]+$/ || length(fv) - 2 > fw / 4)) { fail(); next }   # within its width
		if ((fk == "u" || fk == "s") && (fv !~ /^-?[0-9]+$/ || length(fv) > 11)) { fail(); next }
		if (ft == "" && fv !~ /^[{]/) { fail(); next }   # an array field: only as an array of hex words
	}
	if (EV != "l1_wmi" && EV != "l1_wmi_x" && EV != "l1_htc" && EV != "l1_wmirx" && EV != "l1_t2h") {
		if (scalar_has_mac()) fail()
		else if (!index(BD, "{")) emit(HEAD BD)
		else if ((EV in PLAIN) && !plain_has_mac()) emit(HEAD BD)
		else fail()
		next
	}
	if (scalar_has_mac()) { fail(); next }
	len = field("len")
	if (len !~ /^[0-9]+$/) { fail(); next }
	len += 0
	if (EV == "l1_wmi" || EV == "l1_wmi_x") {
		cmd = field("cmd"); if (cmd !~ /^0x[0-9a-fA-F]+$/) { fail(); next }
		cmd = norm(cmd)
	}
	if (EV == "l1_wmi") {
		if (!load("d", 4, 64)) { fail(); next }
		e = field("eid"); if (e !~ /^[0-9]+$/) { fail(); next }
		WMIEID[e] = 1
		zero_from(len)
		# by its command id and by its first TLV'"'"'s tag, whichever says more (an install key is tag 0x60)
		# all that apply, cumulatively (each only zeroes)
		B0 = B; t = norm(byte(3) byte(2))
		if ((cmd in DENY) || (t in TAGDENY) || cmd ~ /^(b|19)[0-9a-f][0-9a-f][0-9a-f]$/) { zero_from(4); NDENY++ }   # + the ROAM and GTK groups
		if (cmd == "5009" || t == "60") { zero_from(KEYCUT); NKEY++ }
		if (cmd in NAMES) name_fields(cmd)
		if (t in TAGNAME) name_fields(TAGNAME[t])
		ssid_mask(len > 1024, 0); store("d")
	} else if (EV == "l1_wmi_x") {
		if (!load("e", 4, 64)) { fail(); next }
		zero_from(len - 1024)
		zero_from(0)   # bytes 1024-2047: never kept (their command cannot be judged from this half alone)
		ssid_mask(len > 2048, 1); store("e")
	} else if (EV == "l1_htc") {
		if (!load("d", 1, 64)) { fail(); next }
		e = field("eid"); if (e !~ /^[0-9]+$/) { fail(); next }
		zero_from(len); c = norm(byte(2) byte(1) byte(0))
		# all that apply, cumulatively, by the command id of the header and by the tag of the first TLV
		t = norm(byte(7) byte(6))
		if (e in WMIEID) zero_from(4)
		if (c == "5009" || t == "60") { zero_from(4 + KEYCUT); NKEY++ }
		if ((c in DENY) || (c in NAMES) || (t in TAGDENY) || (t in TAGNAME) || c ~ /^(b|19)[0-9a-f][0-9a-f][0-9a-f]$/) { zero_from(8); NDENY++ }
		ssid_mask(len > 256, 0); store("d")
	} else if (EV == "l1_wmirx") {
		if (!load("d", 2, 64)) { fail(); next }
		zero_from(len); id = norm(byte(2) byte(1) byte(0))
		# denied: by id, the ROAM and GTK event groups, or a first TLV that is a roaming/PMK/GTK/FILS/key-material one
		if ((id in RXDENY) || id ~ /^(b|19)[0-9a-f][0-9a-f][0-9a-f]$/ || (norm(byte(7) byte(6)) in TAGDENY) || norm(byte(7) byte(6)) == "60") { zero_from(4); NDENY++ }
		else if (!(id in RXKEEP)) zero_from(8 + hexval(byte(5) byte(4)))
		ssid_mask(len > 512, 0); store("d")
	} else {
		if (!load("d", 1, 16)) { fail(); next }
		zero_from(len); t = norm(byte(0))
		if (t == "b") zero_from(4); else if (t == "8" || t == "1d") zero_from(16)
		ssid_mask(len > 64, 0); store("d")
	}
}
END { printf "redaction: %d install-key, %d denied command/event, %d network-name match(es) (%d name(s)), %d MAC(s) replaced (%d known, %d payload(s) dropped), %d unparsed line(s) dropped\n", NKEY, NDENY, NSSID, NS, NMAC, NM, NMACZ, NUNP > "/dev/stderr" }
'
# WMI_VDEV_INSTALL_KEY: keep the TLV header and wmi_vdev_install_key_cmd's fields (104 bytes) and the key array's TLV header
KEYCUT=108

redact() { LC_ALL=C awk -v KEYCUT="$KEYCUT" "$REDACT_AWK"; }

case "${1:-}" in
--print-probes)
	probe_table | while IFS= read -r l; do case $l in *W32FILTER) l="${l%W32FILTER}$W32FILTER";; esac; printf '%s\n' "$l"; done
	exit 0 ;;
--redact-program)
	printf '%s\n' "$REDACT_AWK"
	exit 0 ;;
--redact)
	redact
	exit $? ;;
""|-*)
	sed -n '3,/^set -u/p' "$0" | sed '$d'
	exit 2 ;;
esac
CON=$1

[ "$(id -u)" = 0 ] || [ -n "$R" ] || { echo "run as root"; exit 1; }
umask 077
T=$R/sys/kernel/tracing
[ -f "$T/kprobe_events" ] || mount -t tracefs nodev "$T" 2>/dev/null
[ -f "$T/kprobe_events" ] || T=$R/sys/kernel/debug/tracing
I=$T/instances/l1cap
DRV=$R/sys/bus/pci/drivers/$DRVNAME
LOCK=$R/run/l1-ath12k-cap.lock
STATE=$R/run/l1-ath12k-cap.state
MACS=""; SSID_OTHERS=""; DEV=""; OUT=""; UNBOUND=0; DUMPED=0; OWN_I=0; DMESG0=0; SSID_HEX=""; DUMP_FAILED=0; LOG=/dev/null
# error output of commands goes to descriptor 8: once open it cannot fail, so a lost log never stops a recovery step
# (opened only by the worker, at its start, before anything is changed; the supervisor keeps /dev/null)
logfd() { if ( : >> "$LOG" ) 2>/dev/null; then exec 8>> "$LOG"; else exec 8> /dev/null; fi; }
exec 8> /dev/null
log() { printf '%s %s\n' "$(date +%T.%N | cut -c1-12)" "$*" | tee -a "$LOG"; }

# ---- recovery, in this order: tracing off, the device bound, the trace saved, probes and instance removed, the lock released
rebind() {
	if [ "$UNBOUND" = 1 ] && [ -n "$DEV" ] && [ ! -e "$DRV/$DEV" ]; then
		log "binding $DEV again"
		timeout --foreground -k 3 20 sh -c 'echo "$1" > "$2/bind"' sh "$DEV" "$DRV" 2>&8 || log "bind failed: modprobe -r ath12k_wifi7 ath12k; modprobe ath12k_wifi7 (or reboot)"
	fi
}
# l1 probes still defined (tracefs lists only live ones; a "-:" line, in the smoke test's plain file, cancels its probe)
probes_left() {
	awk -v g="$GROUP" 'index($0, "-:" g "/") == 1 { gone[substr($0, 3)] = 1; next }
		{ n = $1; sub(/^[^:]*:/, "", n); if (index(n, g "/") == 1) def[n] = 1 }
		END { for (k in def) if (!(k in gone)) c++; print c + 0 }' "$T/kprobe_events" 2>/dev/null
}
remove_probes() {
	[ "$OWN_I" = 1 ] && [ -f "$I/events/$GROUP/enable" ] && echo 0 > "$I/events/$GROUP/enable" 2>&8
	grep ":$GROUP/" "$T/kprobe_events" 2>/dev/null | while read -r l; do
		n=${l%% *}; n=${n#*:}
		printf '%s\n' "-:$n" >> "$T/kprobe_events" 2>&8 || log "could not remove $n"
	done
	[ "$OWN_I" = 1 ] && [ -d "$I" ] && { rmdir "$I" 2>&8 || log "could not remove the trace instance $I"; }
	left=$(probes_left)
	[ "${left:-0}" = 0 ] && log "all probes removed" || log "WARNING: $left probe(s) of group $GROUP still defined"
}
# ---- the supervisor: systemd's main process. It holds the lock, runs the capture as its child, sends it SIGTERM at 105 s and,
# if it is still alive at 140 s, kills it and recovers by itself (device bound, probes and instance removed; the trace is then
# lost, never written unredacted), so the whole run ends within 3 minutes even if the child hangs.
if [ "${L1_CHILD:-}" != 1 ]; then
	for c in flock setsid timeout; do command -v "$c" > /dev/null || { echo "missing $c"; exit 1; }; done
	exec 9> "$LOCK"
	flock -n 9 || { echo "another capture is running"; exit 1; }
	rm -f "$STATE"
	# the child leads its own process group (setsid execs in place: a background job of a non-interactive shell is no
	# group leader), so a kill reaches its timeout/echo/awk children too
	L1_CHILD=1 setsid sh "$0" "$@" &
	C=$!
	trap 'kill -TERM $C 2>/dev/null' TERM INT HUP
	recover() {
		CLEAN=0
		[ -f "$STATE" ] && . "$STATE"
		# (the supervisor logs to the journal only, never to run.log, and descriptor 8 stays /dev/null: no file that could
		# fail or block can stand in the way of the recovery)
		log "$1"
		OWN_I=1   # the instance name is this script's own: whatever is left of it goes
		[ -d "$I" ] && echo 0 > "$I/tracing_on" 2>/dev/null
		# the bind in the background with a hard 20 s limit: a bind stuck in the kernel must not hold the supervisor past 3 min
		# an unbind (or bind) the killed worker started may still be completing in the kernel: its writer stays in the
		# worker's process group until it returns, so wait (up to 15 s) for the group to empty before looking at the device
		k=0; while kill -0 "-$C" 2>/dev/null && [ "$k" -lt 15 ]; do sleep 1; k=$((k + 1)); done
		if kill -0 "-$C" 2>/dev/null; then
			# a kernel operation (unbind/bind) stuck: Wi-Fi matters more than the 3-minute bound, wait up to 60 s more
			log "a process of the run is still in the kernel after 15 s: waiting up to 60 s more (past the 3-minute bound)"
			k=0; while kill -0 "-$C" 2>/dev/null && [ "$k" -lt 60 ]; do sleep 1; k=$((k + 1)); done
		fi
		if [ -n "$DEV" ] && [ ! -e "$DRV/$DEV" ]; then
			log "binding $DEV again"
			sh -c 'echo "$1" > "$2/bind"' sh "$DEV" "$DRV" 2>&8 9>&- &   # without the lock's descriptor
			bp=$!; k=0
			while kill -0 "$bp" 2>/dev/null && [ "$k" -lt 20 ]; do sleep 1; k=$((k + 1)); done
			if kill -0 "$bp" 2>/dev/null; then
				kill -KILL "$bp" 2>/dev/null
				log "the bind did not return in 20 s: modprobe -r ath12k_wifi7 ath12k; modprobe ath12k_wifi7, or reboot"
			else
				wait "$bp"; brc=$?
				[ "$brc" = 0 ] && [ -e "$DRV/$DEV" ] && log "bound again" || log "the bind FAILED (status $brc): modprobe -r ath12k_wifi7 ath12k; modprobe ath12k_wifi7, or reboot"
			fi
		fi
		remove_probes
	}
	t=0; killed=0
	while kill -0 "$C" 2>/dev/null; do
		sleep 1; t=$((t + 1))
		[ "$t" = 105 ] && { log "watchdog: 105 s, stopping the run"; kill -TERM "$C" 2>/dev/null; }
		if [ "$t" -ge 140 ]; then
			kill -KILL "-$C" 2>/dev/null; kill -KILL "$C" 2>/dev/null   # dash: no "--" before a negative pid
			recover "watchdog: 140 s, the run killed; recovering"; killed=1
			break
		fi
	done
	# after the forced recovery no wait: a worker stuck in the kernel could block it for ever
	if [ "$killed" = 1 ]; then rc=137; else wait "$C" 2>/dev/null; rc=$?; fi
	# a worker that died without finishing its cleanup (killed, out of memory...): recover for it
	CLEAN=0; [ -f "$STATE" ] && . "$STATE"
	if [ "$killed" = 0 ] && [ "$CLEAN" != 1 ]; then
		kill -KILL "-$C" 2>/dev/null
		recover "the run ended (exit $rc) without its cleanup; recovering"
		[ "$rc" = 0 ] && rc=4
	fi
	rm -f "$STATE"
	exit "$rc"
fi
# the state file is replaced, never truncated in place, so a kill mid-write leaves the previous one for the supervisor
save_state() { printf "DEV='%s'\nOUT='%s'\nOWN_I='%s'\n%s" "$DEV" "$OUT" "$OWN_I" "${1:-}" > "$STATE.tmp" && mv -f "$STATE.tmp" "$STATE"; }
T0=$(date +%s)
OUT=$R/var/tmp/ath12k-kcap-$(date +%Y%m%d-%H%M%S)
mkdir -m 700 "$OUT" || exit 1
LOG=$OUT/run.log
logfd
save_state

cleanup() {
	rc=$?
	trap '' INT TERM HUP
	[ "$OWN_I" = 1 ] && echo 0 > "$I/tracing_on" 2>/dev/null
	rebind
	[ "$DUMPED" = 1 ] || dump
	remove_probes
	chmod -R go-rwx "$OUT" 2>/dev/null
	[ "$DUMP_FAILED" = 1 ] && [ "$rc" = 0 ] && rc=3
	log "DONE $OUT (exit $rc, $(( $(date +%s) - T0 )) s)"
	# clean only if it really is: the device bound (when it was unbound), no l1 probe, no instance; else the supervisor retries
	if { [ "$UNBOUND" != 1 ] || [ -z "$DEV" ] || [ -e "$DRV/$DEV" ]; } && [ "$(probes_left)" = 0 ] \
		&& [ ! -d "$I" ]; then
		save_state "CLEAN=1
"
	fi
	exit "$rc"
}
trap cleanup EXIT
trap 'log "signal: stopping"; exit 130' INT TERM HUP

# the MAC addresses to pseudonymize: the interface's, its permanent one, every access point NetworkManager has seen
collect_macs() {
	# the access points: a failed listing returns 1 (the caller decides)
	aps=$(timeout --foreground -k 3 10 nmcli -g BSSID device wifi list ifname "$1" --rescan no 2>/dev/null) || { aps=""; macs_rc=1; }
	for m in $(cat "$R/sys/class/net/$1/address" 2>/dev/null) \
		$(ip link show dev "$1" 2>/dev/null | awk '{ for (i = 1; i < NF; i++) if ($i == "permaddr") print $(i + 1) }') \
		$(printf '%s\n' "$aps" | sed 's/\\:/:/g'); do
		h=$(printf '%s' "$m" | tr -d ':' | tr 'A-F' 'a-f')
		case $h in *[!0-9a-f]*) continue;; esac
		[ ${#h} = 12 ] && case " $MACS " in *" $h "*) ;; *) MACS="$MACS $h";; esac
	done
}
dump() {
	DUMPED=1
	[ "$OWN_I" = 1 ] && [ -f "$I/trace" ] || return 0
	echo 0 > "$I/tracing_on" 2>/dev/null
	log "saving the trace (redacted)"
	# those seen during the run, added to the ones taken before the unbind (which include the access points seen then)
	macs_rc=0; [ -n "${IF:-}" ] && collect_macs "$IF"
	[ "$macs_rc" = 0 ] || log "WARNING: the access point list could not be read at the end; masked: those seen before the unbind"
	if LC_ALL=C L1_MAC_HEX="$MACS" L1_SSID_HEX="$SSID_HEX $SSID_OTHERS" timeout --foreground -k 3 60 awk -v KEYCUT="$KEYCUT" "$REDACT_AWK" < "$I/trace" > "$OUT/trace.tmp" 2> "$OUT/redaction.txt"; then
		mv "$OUT/trace.tmp" "$OUT/trace.txt" || { DUMP_FAILED=1; rm -f "$OUT/trace.tmp"; }
		log "trace.txt: $(wc -l < "$OUT/trace.txt") lines; $(cat "$OUT/redaction.txt")"
	else
		rm -f "$OUT/trace.tmp"; DUMP_FAILED=1; log "saving the trace FAILED: $(cat "$OUT/redaction.txt")"
	fi
	for c in "$I"/per_cpu/cpu*; do printf '%s: %s\n' "${c##*/}" "$(grep -E 'overrun|dropped' "$c/stats" | tr '\n' ' ')"; done > "$OUT/buffer-stats.txt" 2>/dev/null
	grep " l1_" "$T/kprobe_profile" > "$OUT/kprobe_profile.txt" 2>/dev/null
	grep ":$GROUP/" "$T/kprobe_events" > "$OUT/probes-accepted.txt" 2>/dev/null
	# the driver's own messages only, the network name masked as text
	# the driver's own messages only; every saved network name and every known MAC address masked as text
	dmesg 2>/dev/null | tail -n +"$((DMESG0 + 1))" | grep -iE 'ath12k|mhi|wlan|wlp|pci' | LC_ALL=C L1_SSID_HEX="$SSID_HEX $SSID_OTHERS" L1_MAC_HEX="$MACS" awk '
		function txt(h,   i, s) { s = ""; for (i = 1; i < length(h); i += 2) s = s sprintf("%c", index("0123456789abcdef", substr(h, i, 1)) * 16 + index("0123456789abcdef", substr(h, i + 1, 1)) - 17); return s }
		function mask(r, s, w,   o, p) { o = ""; while ((p = index(r, s)) > 0) { o = o substr(r, 1, p - 1) w; r = substr(r, p + length(s)) }; return o r }
		function maski(r, s, w,   o, p) { o = ""; while ((p = index(tolower(r), s)) > 0) { o = o substr(r, 1, p - 1) w; r = substr(r, p + length(s)) }; return o r }
		# each name as is and as the kernel log escapes it (bytes outside printable ASCII as \xNN)
		function esc(h,   i, b, s) { s = ""; for (i = 1; i < length(h); i += 2) { b = (index("0123456789abcdef", substr(h, i, 1)) - 1) * 16 + index("0123456789abcdef", substr(h, i + 1, 1)) - 1; s = s ((b < 32 || b > 126) ? sprintf("\\x%02x", b) : sprintf("%c", b)) }; return s }
		BEGIN { n = split(ENVIRON["L1_SSID_HEX"], a, " "); for (i = 1; i <= n; i++) if (length(a[i]) >= 2) { S[++NS] = txt(a[i]); S[++NS] = esc(a[i]) }
			n = split(ENVIRON["L1_MAC_HEX"], a, " "); for (i = 1; i <= n; i++) if (length(a[i]) == 12) { H[++NH] = tolower(a[i]); HR[NH] = ""; for (k = 11; k >= 1; k -= 2) HR[NH] = HR[NH] substr(H[NH], k, 2); M[++NM] = tolower(a[i]); m = ""; q = ""; for (k = 1; k <= 11; k += 2) { m = m (k > 1 ? ":" : "") substr(a[i], k, 2); q = q (k > 1 ? "-" : "") substr(a[i], k, 2) }; M[++NM] = tolower(m); M[++NM] = tolower(q) } }
		{ r = $0; for (i = 1; i <= NS; i++) r = mask(r, S[i], "<ssid>"); for (i = 1; i <= NM; i++) r = maski(r, M[i], "<mac>")
		  # as in the trace: a line whose hex digits, run together, still spell a known address in either order is dropped
		  d = tolower(r); gsub(/0x/, "", d); gsub(/[^0-9a-f]/, "", d)
		  for (i = 1; i <= NH; i++) if (index(d, H[i]) || index(d, HR[i])) { print "<line with a MAC address dropped>"; next }
		  print r }' > "$OUT/dmesg.txt"
	summary
}

summary() {
	log "probe summary (form: num = offsets checked against this kernel's BTF, btf = names resolved by the kernel)"
	{
		printf '%-14s %-8s %10s %8s %8s\n' probe form hits missed lines
		while read -r n f; do
			h=$(awk -v e="l1_$n" '$1 == e { print $2 " " $3 }' "$OUT/kprobe_profile.txt" 2>/dev/null)
			l=$(grep -c ": l1_$n: " "$OUT/trace.txt" 2>/dev/null)
			printf '%-14s %-8s %10s %8s %8s\n' "$n" "$f" "${h% *}" "${h#* }" "${l:-0}"
		done < "$OUT/probes.txt"
		echo "lost events (per-cpu overrun/dropped):"; cat "$OUT/buffer-stats.txt"
	} | tee -a "$LOG"
}

# ---- checks; nothing is changed until all pass
log "ath12k kprobe capture: $(uname -r), output $OUT"
[ -f "$T/kprobe_events" ] || { log "no tracefs with kprobe_events"; exit 1; }
# leftovers of an aborted run (we hold the lock, so they are not another run's): events off everywhere, our instance gone,
# the probes removed; if any of it stays, nothing is done
for x in "$T" "$T"/instances/*; do [ -f "$x/events/$GROUP/enable" ] && echo 0 > "$x/events/$GROUP/enable" 2>/dev/null; done
[ -d "$I" ] && { echo 0 > "$I/tracing_on" 2>/dev/null; rmdir "$I" 2>&8; }
remove_probes > /dev/null 2>&1
[ -d "$I" ] && { log "the trace instance of an earlier run cannot be removed: nothing done"; exit 1; }
[ "$(probes_left)" = 0 ] || { log "probes of an earlier run cannot be removed: nothing done"; exit 1; }
for c in nmcli timeout awk sha256sum od ip ping; do command -v "$c" > /dev/null || { log "missing $c"; exit 1; }; done
uname -srvmo > "$OUT/kernel.txt"   # (not -a: the host name is not kept); lsmod | grep -E '^ath12k' > "$OUT/lsmod.txt"
[ -n "$(timeout --foreground -k 3 10 nmcli -g connection.id connection show "$CON" 2>/dev/null)" ] || { log "no NetworkManager connection of that name: nothing done"; exit 1; }
# the network name, only to zero its bytes in the trace (never printed); nmcli -g escapes ':' and '\'
# (printable names only: for those the text is the bytes; anything else and the run stops)
SSID=$(timeout --foreground -k 3 10 nmcli -g 802-11-wireless.ssid connection show "$CON" 2>/dev/null | sed 's/\\\(.\)/\1/g')
case $SSID in *[[:cntrl:]]*) SSID="";; esac   # control characters: not exact through nmcli; UTF-8 names are fine
SSID_HEX=$(printf '%s' "$SSID" | od -v -An -tx1 | tr -d ' \n'); unset SSID
n=$(( ${#SSID_HEX} / 2 ))
case $SSID_HEX in ""|*[!0-9a-f]*) n=0;; esac
[ "$n" -ge 1 ] && [ "$n" -le 32 ] && [ $((n * 2)) = ${#SSID_HEX} ] || { log "cannot read the connection's network name exactly (needed to mask it): nothing done"; exit 1; }
log "network name: $n bytes, masked in the trace"
# NetworkManager may join another saved network after the rebind: every saved Wi-Fi name is masked too (printable ones
# exactly; the name fields of scans, frames and vdev starts are zeroed in any case)
# (a failed lookup or a name that cannot be read exactly stops the run: it could not be masked)
list=$(timeout --foreground -k 3 10 nmcli -g UUID,TYPE connection show 2>/dev/null) || { log "cannot list the saved connections: nothing done"; exit 1; }
for u in $(printf '%s\n' "$list" | awk -F: '$2 == "802-11-wireless" { print $1 }'); do
	o=$(timeout --foreground -k 3 10 nmcli -g 802-11-wireless.ssid connection show "$u" 2>/dev/null) || { log "cannot read a saved network's name: nothing done"; exit 1; }
	o=$(printf '%s' "$o" | sed 's/\\\(.\)/\1/g')
	case $o in "") log "a saved Wi-Fi connection has no network name to mask: nothing done"; exit 1;; *[[:cntrl:]]*) log "a saved network's name has control characters (cannot be masked exactly): nothing done"; exit 1;; esac
	h=$(printf '%s' "$o" | od -v -An -tx1 | tr -d ' \n')
	[ "$h" = "$SSID_HEX" ] || SSID_OTHERS="$SSID_OTHERS $h"
done
unset o
log "other saved Wi-Fi names masked: $(echo $SSID_OTHERS | wc -w)"
for d in "$DRV"/*:*; do [ -e "$d" ] && DEV=${d##*/}; done
[ -n "$DEV" ] || { log "no PCI function bound to $DRVNAME: nothing done"; exit 1; }
log "device $DEV"; save_state || { log "cannot record the recovery state: nothing done"; exit 1; }
# the addresses known now (the trace is saved with them masked even if the run stops before the interface comes back)
own=""; macs_rc=0
for n in "$R"/sys/bus/pci/devices/"$DEV"/net/*; do
	[ -e "$n" ] || continue
	collect_macs "${n##*/}"
	[ "$macs_rc" = 0 ] || { log "cannot list the access points (their addresses are masked): nothing done"; exit 1; }
	own=$(tr -d ':\n' < "$R/sys/class/net/${n##*/}/address" 2>/dev/null)
done
case $own in ????????????) ;; *) own="";; esac
case $own in *[!0-9a-fA-F]*) own="";; esac
[ -n "$own" ] || { log "cannot read the interface's MAC address (needed to mask it): nothing done"; exit 1; }
own=$(printf '%s' "$own" | tr 'A-F' 'a-f'); case " $MACS " in *" $own "*) ;; *) MACS="$MACS $own";; esac
log "MAC addresses to pseudonymize: $(echo $MACS | wc -w)"
for m in vmlinux:$BTF_VMLINUX ath12k:$BTF_ATH12K ath12k_wifi7:$BTF_WIFI7; do
	h=$(sha256sum "$R/sys/kernel/btf/${m%%:*}" 2>/dev/null | cut -c1-64)
	printf '%s %s\n' "${m%%:*}" "$h" >> "$OUT/btf-sha256.txt"
	# a different build: offsets, the install-key cut and the decoder's tables would all need checking again (btf.py export)
	[ "$h" = "${m#*:}" ] || { log "BTF of ${m%%:*} is not the one this script was checked against: nothing done"; exit 1; }
done
DMESG0=$(dmesg 2>/dev/null | wc -l)


# the buffer: our own instance; the global trace buffer and its settings stay untouched
# owned before it exists, so a signal right after the mkdir still has it removed
OWN_I=1; save_state || { log "cannot record the recovery state: nothing done"; exit 1; }
mkdir "$I" 2>&8 || { OWN_I=0; save_state; log "cannot create the trace instance $I: nothing done"; exit 1; }
for i in 1 2 3 4 5 6 7 8 9 10; do [ -d "$I/events" ] && break; sleep 0.2; done
NCPU=$(ls -d "$T"/per_cpu/cpu* 2>/dev/null | wc -l); [ "$NCPU" -gt 0 ] || NCPU=8
AVAIL=$(awk '/^MemAvailable:/ { print $2 }' /proc/meminfo)
TOTAL=262144; [ $((AVAIL / 4)) -lt $TOTAL ] && TOTAL=$((AVAIL / 4))
PER=$((TOTAL / NCPU)); [ $PER -ge 4096 ] || PER=4096
echo 0 > "$I/tracing_on"
echo "$PER" > "$I/buffer_size_kb" 2>&8 || log "buffer size $PER KiB refused"
echo 0 > "$I/options/overwrite" 2>&8   # a full buffer drops new events, so the start-up is never overwritten
log "buffer: $(cat "$I/buffer_size_kb") KiB per CPU x $NCPU (MemAvailable $AVAIL KiB)"

# ---- the probes; a rejected one is logged and skipped
[ "${L1_W32_ALL:-0}" = 1 ] && W32FILTER="" && log "L1_W32_ALL=1: every register write"
printf '' > "$OUT/probes.txt"
probe_table > "$OUT/probe-table.txt"
while IFS=';' read -r kind name place fbtf fnum filt; do
	[ -n "$kind" ] || continue
	ok=""
	for form in num btf; do
		# the name form needs the bare symbol: the kernel looks the BTF up by the probe's symbol text, "mod:sym" is not found
		if [ "$form" = num ]; then a=$fnum; at=$place; else a=$fbtf; at=${place#*:}; fi
		[ -n "$a" ] || continue
		( printf '' > "$T/error_log" ) 2>/dev/null
		if printf '%s\n' "$kind:$GROUP/l1_$name $at $a" >> "$T/kprobe_events" 2>/dev/null; then ok=$form; break; fi
		log "probe $name ($form) rejected: $(tail -n 2 "$T/error_log" 2>/dev/null | tr '\n' ' ')"
	done
	if [ -z "$ok" ]; then printf '%s FAILED\n' "$name" >> "$OUT/probes.txt"; continue; fi
	[ "$filt" = W32FILTER ] && filt=$W32FILTER
	if [ -n "$filt" ] && ! printf '%s\n' "$filt" > "$I/events/$GROUP/l1_$name/filter" 2>&8; then
		log "filter of $name refused: left disabled"; printf '%s %s-nofilter\n' "$name" "$ok" >> "$OUT/probes.txt"; continue
	fi
	if echo 1 > "$I/events/$GROUP/l1_$name/enable" 2>&8; then
		printf '%s %s\n' "$name" "$ok" >> "$OUT/probes.txt"
	else
		log "could not enable $name"; printf '%s %s-off\n' "$name" "$ok" >> "$OUT/probes.txt"
	fi
done <<EOF
$(probe_table)
EOF
for n in $ESSENTIAL; do
	grep -qE "^$n (num|btf)\$" "$OUT/probes.txt" || { log "essential probe $n not enabled: nothing done"; exit 1; }
done
log "probes: $(awk '$2 ~ /^(num|btf)$/ { n++ } END { print n + 0 }' "$OUT/probes.txt") of $(wc -l < "$OUT/probes.txt") enabled"

# ---- the run: unbind, trace on, bind, join, ping
mark() { printf 'L1 %s\n' "$*" > "$I/trace_marker" 2>/dev/null; log "$*"; }
log "unbinding $DEV (Wi-Fi goes down)"
save_state && grep -q "^DEV='$DEV'\$" "$STATE" || { log "cannot record the recovery state: nothing done"; exit 1; }
UNBOUND=1
timeout --foreground -k 3 30 sh -c 'echo "$1" > "$2/unbind"' sh "$DEV" "$DRV" 2>&8
for i in 1 2 3 4 5 6 7 8 9 10; do [ -e "$DRV/$DEV" ] || break; sleep 0.2; done
# UNBOUND stays 1: the cleanup binds the device whenever it finds it unbound
if [ -e "$DRV/$DEV" ]; then log "unbind refused: nothing done"; exit 1; fi
sleep 2
echo 1 > "$I/tracing_on"; mark "bind $DEV"
timeout --foreground -k 3 30 sh -c 'echo "$1" > "$2/bind"' sh "$DEV" "$DRV" 2>&8 || log "bind returned an error"
IF=""
for i in $(seq 1 30); do
	for n in "$R"/sys/bus/pci/devices/"$DEV"/net/*; do [ -e "$n" ] && IF=${n##*/}; done
	[ -n "$IF" ] && break
	sleep 1
done
[ -n "$IF" ] || { log "no network interface of $DEV after 30 s"; exit 1; }
mark "interface up after $i s"   # (its name is never written: it can contain the MAC address)
CONID=$(timeout --foreground -k 3 10 nmcli -g connection.id connection show "$CON" 2>/dev/null)
# connected = this interface is in state 100 with this connection
state() {
	st=$(timeout --foreground -k 3 10 nmcli -g GENERAL.STATE device show "$IF" 2>/dev/null); cn=$(timeout --foreground -k 3 10 nmcli -g GENERAL.CONNECTION device show "$IF" 2>/dev/null)
	case $st in 100*) [ "$cn" = "$CONID" ] && { echo connected; return; };; esac
	# NetworkManager device states 40-90: prepare .. secondaries (30 disconnected, 20 unavailable, 110+ deactivating/failed)
	case $st in [4-9]0*) echo activating;; *) echo idle;; esac
}
for i in $(seq 1 40); do
	s=$(state)
	[ "$s" = connected ] && break
	if [ "$i" = 6 ] && [ "$s" = idle ]; then
		mark "nmcli connection up"
		timeout --foreground -k 3 30 nmcli -w 25 connection up "$CON" ifname "$IF" > /dev/null 2>&1; log "nmcli connection up: rc $?"
	fi
	sleep 1
done
s=$(state); mark "interface state: $s"
if [ "$s" = connected ]; then
	GW=$(ip -4 route show default dev "$IF" 2>/dev/null | awk '{ print $3; exit }')
	# only the ping statistics are kept (the full output names the interface)
	if [ -n "$GW" ]; then
		p=$(ping -I "$IF" -c 3 -i 0.3 -W 2 -w 5 "$GW" 2>&1); prc=$?
		printf '%s\n' "$p" | grep -E 'packets transmitted|^rtt' > "$OUT/ping-gw.txt"; mark "ping gateway rc=$prc"
	fi
	p=$(ping -I "$IF" -c 3 -W 2 -w 6 223.5.5.5 2>&1); prc=$?
	printf '%s\n' "$p" | grep -E 'packets transmitted|^rtt' > "$OUT/ping.txt"; mark "ping 223.5.5.5 rc=$prc"; unset p
	sleep 2
fi
mark "end"
exit 0
