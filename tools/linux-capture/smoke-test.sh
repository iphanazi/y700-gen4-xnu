#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# smoke-test.sh BTF_DIR SYNTH_TRACE: runs ath12k-kprobe-capture.sh against a fake root (L1_TEST_ROOT): fake tracefs, sysfs
# driver bind/unbind, NetworkManager, ip, ping, dmesg; a background loop plays the kernel's part. No root, no real device.
# Cases: a full run; SIGTERM right after the unbind (the device must be bound again, probes and lock removed); a refused unbind
# (nothing done). Needs dash or another POSIX sh, coreutils timeout, awk. Run it in a throwaway container, e.g.
#   docker run --rm --network none -v "$PWD":/w:ro -v BTFDIR:/btf:ro ubuntu:24.04 sh /w/smoke-test.sh /btf /w/synth-raw.txt
set -u
BTF=$1; SYNTH=$2
HERE=$(cd "$(dirname "$0")" && pwd)
SCRIPT=$HERE/ath12k-kprobe-capture.sh
FAILS=0
fail() { echo "FAIL: $*"; FAILS=$((FAILS + 1)); }
DEV=0000:01:00.0

setup() {
	R=$(mktemp -d); export L1_TEST_ROOT=$R
	T=$R/sys/kernel/tracing; DRV=$R/sys/bus/pci/drivers/ath12k_wifi7_pci; I=$T/instances/l1cap
	mkdir -p "$R/bin" "$R/run" "$R/var/tmp" "$T/instances" "$R/sys/kernel/btf" "$DRV" "$R/sys/bus/pci/devices/$DEV/net/wlan0"
	for c in 0 1 2 3 4 5 6 7; do mkdir -p "$T/per_cpu/cpu$c"; done
	: > "$T/kprobe_events"; : > "$T/error_log"; : > "$T/kprobe_profile"
	cp "$BTF/btf-vmlinux.bin" "$R/sys/kernel/btf/vmlinux"; cp "$BTF/btf-ath12k.bin" "$R/sys/kernel/btf/ath12k"
	cp "$BTF/btf-ath12k_wifi7.bin" "$R/sys/kernel/btf/ath12k_wifi7"
	ln -s "../../devices/$DEV" "$DRV/$DEV"; : > "$DRV/bind"; : > "$DRV/unbind"
	mkdir -p "$R/sys/class/net/wlan0"; echo "aa:bb:cc:dd:ee:01" > "$R/sys/class/net/wlan0/address"
	cat > "$R/bin/nmcli" <<EOF
#!/bin/sh
case "\$*" in
*UUID,TYPE*) echo "u1:802-11-wireless"; echo "u2:802-11-wireless"; echo "u3:ethernet" ;;
*connection.id*) echo tnet ;;
*802-11-wireless.ssid*u2*) echo OtherNet ;;
*802-11-wireless.ssid*) echo tnet-home5 ;;
*GENERAL.STATE*) [ -f $R/up ] && echo "100 (connected)" || echo "30 (disconnected)" ;;
*GENERAL.CONNECTION*) [ -f $R/up ] && echo tnet ;;
*"connection up"*) touch $R/up ;;
esac
exit 0
EOF
	printf '#!/bin/sh\ncase "$*" in *route*) echo "default via 192.0.2.1 dev wlan0";; *) echo "wlan0 UP 192.0.2.9/24";; esac\n' > "$R/bin/ip"
	printf '#!/bin/sh\necho "3 packets transmitted, 3 received"\n' > "$R/bin/ping"
	cat > "$R/bin/dmesg" <<EOF
#!/bin/sh
echo "[0.5] boot"
[ -f $R/dmesg-later ] && { echo "[1.0] ath12k_wifi7_pci $DEV: joined tnet-home5"; echo "[1.1] usb 1-1: unrelated"; echo "[1.2] wlan0: OtherNet AA:BB:CC:DD:EE:01"; echo "[1.3] wlan0: Aa-Bb-cC-dd-ee-01 aaBBccddee01"; echo "[1.4] wlan0: 01 ee dd cc bb aa"; }
touch $R/dmesg-later
EOF
	printf '#!/bin/sh\necho "ath12k_wifi7 1 0"\necho "ath12k 1 1"\n' > "$R/bin/lsmod"
	# tracefs removes an instance with its files; a plain directory needs rm -r
	printf '#!/bin/sh\ncase "$1" in */instances/*) rm -rf "$1";; *) /bin/rmdir "$@";; esac\n' > "$R/bin/rmdir"
	chmod +x "$R/bin/"*
	mkdir -p "$R/events-template/l1"; : > "$R/events-template/l1/enable"
	for n in $(sh "$SCRIPT" --print-probes | cut -d';' -f2); do
		mkdir -p "$R/events-template/l1/l1_$n"; : > "$R/events-template/l1/l1_$n/enable"; : > "$R/events-template/l1/l1_$n/filter"
	done
	(   # the kernel: bind/unbind, the instance's files, the probe events
		while [ ! -f "$R.stop" ]; do
			if [ -s "$DRV/unbind" ]; then
				[ -f "$R/refuse-unbind" ] || { rm -f "$DRV/$DEV"; rm -rf "$R/sys/bus/pci/devices/$DEV/net"; }
				: > "$DRV/unbind"
			fi
			if [ -s "$DRV/bind" ]; then
				: > "$DRV/bind"; ln -sf "../../devices/$DEV" "$DRV/$DEV"; mkdir -p "$R/sys/bus/pci/devices/$DEV/net/wlan0"
			fi
			# once per run (a second time would race the script's own removal of the instance)
			if [ -d "$I" ] && [ ! -d "$I/events" ] && [ ! -f "$R/instance-made" ]; then
				: > "$R/instance-made"
				mkdir -p "$I/options"
				for c in 0 1 2 3 4 5 6 7; do mkdir -p "$I/per_cpu/cpu$c"; printf 'overrun: 0\ndropped events: 0\n' > "$I/per_cpu/cpu$c/stats"; done
				cp "$SYNTH" "$I/trace"
				cp -r "$R/events-template" "$I/events.tmp" && mv "$I/events.tmp" "$I/events"
				for n in wmi htc tcl; do printf '  l1_%s  7  0\n' "$n" >> "$T/kprobe_profile"; done
			fi
			sleep 0.01
		done
	) &
	KPID=$!
}
teardown() { : > "$R.stop"; wait "$KPID" 2>/dev/null; rm -rf "$R" "$R.stop"; }

# 1. a full run
setup
sh "$SCRIPT" tnet > "$R/out.txt" 2>&1; rc=$?
O=$(ls -d "$R"/var/tmp/ath12k-kcap-* | head -1)
[ "$rc" = 0 ] || fail "full run: exit $rc"
[ -e "$DRV/$DEV" ] || fail "full run: device not bound at the end"
[ -d "$R/run/l1-ath12k-cap.lock" ] && fail "full run: lock left"
[ -s "$O/trace.txt" ] || fail "full run: no trace.txt"
# the key's bytes ("SECR" "ETKE" as little-endian words) must not be in any array
grep -qiE '0x52434553|0x454b5445' "$O/trace.txt" && fail "full run: key in trace"
grep -qiE '0x52434553|0x454b5445' "$SYNTH" || fail "full run: the synthetic trace has no key to find"
[ -d "$I" ] && fail "full run: trace instance left"
grep -q 'tnet' "$O/run.log" "$O/dmesg.txt" && fail "full run: a name in run.log or dmesg.txt"
grep -q '<ssid>' "$O/dmesg.txt" || fail "full run: dmesg name not masked"
grep -q 'unrelated' "$O/dmesg.txt" && fail "full run: unrelated dmesg line kept"
grep -qi 'OtherNet\|aa:bb:cc:dd:ee:01\|aa-bb-cc-dd-ee-01\|aabbccddee01' "$O/dmesg.txt" && fail "full run: another name or the MAC in dmesg.txt"
grep -q '<mac>' "$O/dmesg.txt" || fail "full run: dmesg MAC not masked"
grep -qi '01 ee dd cc bb aa' "$O/dmesg.txt" && fail "full run: a reversed, spaced MAC in dmesg.txt"
grep -q "$(hostname)" "$O/kernel.txt" && [ -n "$(hostname)" ] && fail "full run: the host name in kernel.txt"
for n in wmi tcl w32; do grep -q "^$n num\$" "$O/probes.txt" || fail "full run: probe $n not num/enabled"; done
grep -q 'l1/l1_wmi ath12k:ath12k_wmi_cmd_send eid=+8($arg1):u32' "$T/kprobe_events" || fail "full run: wmi definition"
grep -q -- '-:l1/l1_wmi$' "$T/kprobe_events" || fail "full run: wmi not removed"
grep -q 'w32-nofilter' "$O/probes.txt" && fail "full run: w32 filter refused"
awk '/binding|bind 0000|saving the trace|all probes removed|WARNING|DONE/' "$O/run.log" | sed 's/^/  /'
grep -q 'nmcli connection up: rc 0' "$O/run.log" || fail "full run: no connection up"
grep -q 'ping gateway rc=0' "$O/run.log" || fail "full run: the ping's status not 0"
grep -q 'other saved Wi-Fi names masked: 1' "$O/run.log" || fail "full run: the other saved name not collected"
grep -q 'MAC addresses to pseudonymize: 1' "$O/run.log" || fail "full run: the interface MAC not collected"
[ "$(stat -c %a "$O")" = 700 ] || fail "full run: output mode $(stat -c %a "$O")"
find "$O" -type f ! -perm 600 | grep -q . && fail "full run: a file not 0600"
echo "full run: rc $rc, $(wc -l < "$O/trace.txt") trace lines, $(( $(date +%s) - $(stat -c %Y "$O") )) s since start"
teardown

# 2. SIGTERM just after the unbind
setup
sh "$SCRIPT" tnet > "$R/out.txt" 2>&1 & SP=$!
n=0; while ! grep -q 'unbinding' "$R"/var/tmp/*/run.log 2>/dev/null && [ $n -lt 1000 ]; do sleep 0.01; n=$((n + 1)); done
rm -f "$DRV/$DEV"   # as if the unbind had just happened
kill -TERM $SP; wait $SP; rc=$?
O=$(ls -d "$R"/var/tmp/ath12k-kcap-* | head -1)
sleep 0.2
[ -e "$DRV/$DEV" ] || fail "SIGTERM: device left unbound"
[ -d "$R/run/l1-ath12k-cap.lock" ] && fail "SIGTERM: lock left"
grep -q -- '-:l1/l1_tcl$' "$T/kprobe_events" || fail "SIGTERM: probes not removed"
echo "SIGTERM: rc $rc; $(grep -c . "$O/run.log") log lines; last: $(tail -n 1 "$O/run.log")"
teardown

# 3. unbind refused: nothing done, probes removed
setup
touch "$R/refuse-unbind"
sh "$SCRIPT" tnet > "$R/out.txt" 2>&1; rc=$?
O=$(ls -d "$R"/var/tmp/ath12k-kcap-* | head -1)
[ "$rc" = 1 ] || fail "refused unbind: exit $rc"
grep -q 'unbind refused: nothing done' "$O/run.log" || fail "refused unbind: no message"
grep -q 'binding .* again' "$O/run.log" && fail "refused unbind: tried to bind"
grep -q -- '-:l1/l1_w32$' "$T/kprobe_events" || fail "refused unbind: probes not removed"
echo "refused unbind: rc $rc"
teardown

# 4. a connection that does not exist: nothing at all is changed
setup
sed -i 's/\*connection.id\*) echo tnet ;;/*connection.id*) ;;/' "$R/bin/nmcli"
sh "$SCRIPT" tnet > "$R/out.txt" 2>&1; rc=$?
[ "$rc" = 1 ] && [ ! -s "$T/kprobe_events" ] && [ ! -d "$I" ] || fail "unknown connection: rc $rc or something changed"
echo "unknown connection: rc $rc"
teardown

# 4b. the saved connections cannot be listed: nothing done
setup
sed -i 's/^\*UUID,TYPE\*) .*/*UUID,TYPE*) exit 8 ;;/' "$R/bin/nmcli"
sh "$SCRIPT" tnet > "$R/out.txt" 2>&1; rc=$?
O=$(ls -d "$R"/var/tmp/ath12k-kcap-* | head -1)
grep -q 'cannot list the saved connections: nothing done' "$O/run.log" && [ "$rc" = 1 ] && [ ! -d "$I" ] || fail "failed listing: rc $rc or not stopped"
echo "failed listing: rc $rc"
teardown

# 5. a 32-byte network name of two equal halves (od would print "*" for the second row without -v)
setup
sed -i 's/echo tnet-home5/echo abcdefghijklmnopabcdefghijklmnop/' "$R/bin/nmcli"
sh "$SCRIPT" tnet > "$R/out.txt" 2>&1; rc=$?
O=$(ls -d "$R"/var/tmp/ath12k-kcap-* | head -1)
grep -q 'network name: 32 bytes' "$O/run.log" || fail "32-byte name: not read exactly"
[ "$rc" = 0 ] || fail "32-byte name: exit $rc"
echo "32-byte name: rc $rc"
teardown

# 6. a second run while one holds the lock
setup
sh "$SCRIPT" tnet > "$R/out1.txt" 2>&1 & SP=$!
sleep 1
sh "$SCRIPT" tnet > "$R/out2.txt" 2>&1; rc=$?
grep -q 'another capture is running' "$R/out2.txt" && [ "$rc" = 1 ] || fail "lock: second run not refused (rc $rc)"
wait $SP
echo "lock: second run rc $rc"
teardown

# 8. the worker killed outright (no cleanup) after the unbind: the supervisor recovers for it
setup
sh "$SCRIPT" tnet > "$R/out.txt" 2>&1 & SP=$!
n=0; while ! grep -q 'unbinding' "$R"/var/tmp/*/run.log 2>/dev/null && [ $n -lt 1000 ]; do sleep 0.01; n=$((n + 1)); done
sleep 0.5
W=$(pgrep -P "$SP" -f ath12k-kprobe-capture)
kill -KILL $W; wait $SP; rc=$?
O=$(ls -d "$R"/var/tmp/ath12k-kcap-* | head -1)
sleep 0.3
grep -q 'without its cleanup; recovering' "$R/out.txt" || fail "killed worker: no recovery"
grep -q 'bound again' "$R/out.txt" || fail "killed worker: the recovery bind not confirmed"
[ -e "$DRV/$DEV" ] || fail "killed worker: device unbound"
[ -d "$I" ] && fail "killed worker: instance left"
grep -q -- '-:l1/l1_tcl$' "$T/kprobe_events" || fail "killed worker: probes not removed"
echo "killed worker ($W): rc $rc"
teardown

# 7. a hung child (ping that never returns): SIGTERM at 105 s is deferred, the supervisor kills the group at 140 s and recovers
if [ "${L1_SMOKE_QUICK:-0}" != 1 ]; then
	setup
	printf '#!/bin/sh\nexec sleep 1000\n' > "$R/bin/ping"
	t0=$(date +%s)
	sh "$SCRIPT" tnet > "$R/out.txt" 2>&1; rc=$?
	dt=$(( $(date +%s) - t0 ))
	O=$(ls -d "$R"/var/tmp/ath12k-kcap-* | head -1)
	sleep 0.3
	grep -q 'watchdog: 140 s' "$R/out.txt" || fail "hung child: no recovery"
	[ -e "$DRV/$DEV" ] || fail "hung child: device unbound"
	[ -d "$I" ] && fail "hung child: instance left"
	grep -q -- '-:l1/l1_tcl$' "$T/kprobe_events" || fail "hung child: probes not removed"
	[ "$dt" -lt 180 ] || fail "hung child: took $dt s"
	pgrep -f 'sleep 1000' > /dev/null && fail "hung child: its processes survived"
	echo "hung child: rc $rc after $dt s; $(grep -c . "$O/trace.txt" 2>/dev/null || echo no) trace"
	teardown
fi

[ "$FAILS" = 0 ] && echo "smoke test passed" || { echo "smoke test: $FAILS failure(s)"; exit 1; }
