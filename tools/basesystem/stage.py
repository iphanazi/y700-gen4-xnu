#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Analyze a Y700 macOS BaseSystem kernel log (KLOG) and report where boot stopped.

Usage:
  python3 -I tools/basesystem/stage.py KLOG [--json]

Aligned with docs/basesystem.md §2 (stages 0..8). Tolerates garbled bytes from
tablet DRAM decay and logdec.py middle gaps. Never reports success without
positive evidence: explicitly prints "看不出来" when evidence is missing.
"""
from __future__ import annotations

import argparse
import json
import re
import sys
from collections import OrderedDict
from pathlib import Path

GAP_MARKER = "----- latest part of the log -----"

STAGES = [
    (0, "0. 内核启动", "Darwin Kernel Version / boot-args"),
    (1, "0b. 根盘挂载", "APFS ramdisk mount-complete"),
    (2, "0c. launchd 交接", "load_init_program /sbin/launchd"),
    (3, "1. mount-phase-1", "mount -P 1 / apfs_boot_util"),
    (4, "2. data-protection", "init_data_protection"),
    (5, "3. restore-datapartition", "rc.temporaryDataVolume / mount_tmpfs"),
    (6, "4. rc.cdrom", "rc.cdrom"),
    (7, "5. early-boot 完成", "Early boot complete / bootstrap mode"),
    (8, "6. 核心守护进程", "LaunchDaemons spawned"),
    (9, "7. 图形触发", "InstallerProgress / recoveryosd / WindowServer"),
    (10, "8. WindowServer 第一帧", "first swap + first copy into framebuffer"),
]

# Boot-task / shell utility executables that run BEFORE LaunchDaemons start;
# seeing `exec: pid N bash` or `ditto` during rc.temporaryDataVolume must NOT
# be misread as stage 6 (LaunchDaemons spawned).
BOOT_HELPER_EXECS = {
    "launchd",
    "xpcproxy",
    "rc_script_wrappe",
    "rc_script_wrapper",
    "sh",
    "bash",
    "zsh",
    "sysctl",
    "grep",
    "sed",
    "awk",
    "umount",
    "mount",
    "mount.real",
    "mount_tmpfs",
    "mount_apfs",
    "ditto",
    "mkdir",
    "chmod",
    "chown",
    "rm",
    "cp",
    "mv",
    "ln",
    "ls",
    "cat",
    "date",
    "stat",
    "plutil",
    "sleep",
    "true",
    "false",
    "cc_fips_test",
    "init_featureflag",
    "init_featureflags",
    "init_data_protec",
    "init_data_protection",
    "auearlyboot",
    "aidearlyboot",
    "bs-early-tasks",
    "bs-data-tasks",
    "prebootensurer",
    "BootCacheControl",
    "seputil",
    "apfs_boot_util",
}

KNOWN_DAEMON_EXECS = {
    "WindowServer",
    "Installer Progr",
    "Installer Progress",
    "launchprogresswi",
    "launchprogresswindow",
    "recoveryosd",
    "logd",
    "notifyd",
    "cfprefsd",
    "configd",
    "opendirectoryd",
    "diskarbitrationd",
    "fskitd",
    "hidd",
    "displaypolicyd",
    "coreservicesd",
    "launchservicesd",
    "runningboardd",
    "distnoted",
    "containermanager",
    "containermanagerd_system",
    "systemstatusd",
    "pboard",
    "syslogd",
    "appleh16camerad",
    "appleh13camerad",
    "mobileactivationd",
    "mobileassetd",
    "softwareupdated",
}

# Patterns matching real macOS 27.3 launchd + Reference A kernel exec-log/stderr-log output
RE_BOOT_ARGS = re.compile(r"Kernel boot args:\s*(.*)")
RE_LAUNCHD_SPAWN = re.compile(
    r"\((?:system|pid)/([^\s\[]+?)\s*\[(\d+)\]\).*?(?:xpcproxy spawned with pid (\d+)|internal event:\s*SPAWNED|job state = running|service state: running)"
)
RE_LAUNCHD_EXIT = re.compile(
    r"\((?:system|pid)/([^\s\[]+?)\s*\[(\d+)\]\).*?exited due to\s+([^,\r\n]+)"
)
RE_LAUNCHD_EXITED_CODE = re.compile(
    r"\((?:system|pid)/([^\s\[]+?)\s*\[(\d+)\]\).*?internal event:\s*EXITED,\s*code\s*=\s*(-?\d+)"
)
RE_LAUNCHD_BOOT_TASK = re.compile(
    r"com\.apple\.xpc\.launchd\|[^\n]*?\(([A-Za-z0-9._-]+)\)\s*<[^>]+>:\s*(Doing boot task|Skipping boot-task|optional boot task not present)"
)
RE_KERNEL_EXEC = re.compile(r"\bexec:\s*pid\s+(\d+)\s+(?:uid\s+\d+\s+)?(\S+)")
RE_KERNEL_EXIT = re.compile(r"\b(exit|crash|abort):\s*pid\s+(\d+)\b(.*)")
RE_FIRST_SWAP = re.compile(r"NativeGopDisplay:\s*first swap submitted(?:\s+by pid\s+(\d+)\s+(\S+))?")
RE_FIRST_COPY = re.compile(r"NativeGopDisplay:\s*first copy\s+(\d+x\d+)\s+format\s+(\S+)\s+into the framebuffer")
RE_STATUS_ZERO = re.compile(r"\bstatus\s+0x0*\b|\bstatus\s+0\b|\bexit\(0\)|\bcode\s*=\s*0\b")

RE_ERROR_CANDIDATES = [
    ("kernel-panic", re.compile(r"panic\(")),
    ("ignition-halt", re.compile(r"libignition:.*halt after stage")),
    ("amfi-reject", re.compile(r"AMFI:.*(?:reject|denied|kill|invalid|fail|error|untrusted|constraint|violation|not allowed)|Code Signature Invalid|not in trust cache|CS_KILL", re.I)),
    ("display-refused", re.compile(r"NativeGopDisplay:.*(?:refused|cannot map|unusable framebuffer|failed)", re.I)),
    ("soft-metal-abort", re.compile(r"NativeSoftMetal:.*(?:abort|terminate|SIG[A-Z]+|exception)", re.I)),
    ("mount-failure", re.compile(r"(?:mount_tmpfs|apfs_boot_util|rc\.temporaryDataVolume).*(?:fail|error|timed out|Operation not permitted|No such)", re.I)),
    ("service-crash", re.compile(r"exited due to\s+(?!exit\(0\))([^,\r\n]+)")),
    ("kernel-crash-line", re.compile(r"\b(?:crash|abort):\s*pid\s+\d+")),
    ("signal-death", re.compile(r"\b(SIGABRT|SIGSEGV|SIGBUS|SIGILL|SIGTRAP|SIGKILL|EXC_CRASH)\b")),
]


def _boot_arg_int(args_str: str | None, key: str) -> int | None:
    if not args_str:
        return None
    val = None
    for tok in args_str.split():
        k, eq, v = tok.partition("=")
        if k == key:
            try:
                val = int(v, 0) if eq else 1
            except ValueError:
                val = -1
    return val


def _clean_line(raw: str) -> str:
    return "".join(ch if (ch >= " " or ch == "\t") else " " for ch in raw).strip()


def _normalize_service_name(name: str) -> str:
    if "/" in name:
        return name.rsplit("/", 1)[-1]
    return name


def _is_windowserver(name: str) -> bool:
    n = _normalize_service_name(name)
    return n in ("WindowServer", "com.apple.WindowServer")


def _is_ui_service(name: str) -> bool:
    n = _normalize_service_name(name)
    return (
        _is_windowserver(n)
        or n in (
            "com.apple.InstallerProgress",
            "Installer Progress",
            "Installer Progr",
            "com.apple.recoveryosd",
            "recoveryosd",
            "com.y700.launchprogresswindow",
            "launchprogresswindow",
            "launchprogresswi",
            "Boot Picker",
            "Language Chooser",
            "Recovery Springboard",
        )
    )


def _is_clean_exit(reason: str) -> bool:
    if "crash" in reason.lower() or "abort" in reason.lower() or "SIG" in reason:
        return False
    return bool(RE_STATUS_ZERO.search(reason))


def analyze_log(text: str) -> dict:
    raw_lines = text.replace("\r\n", "\n").replace("\r", "\n").split("\n")
    lines = [_clean_line(l) for l in raw_lines]

    has_gap = False
    gap_line_idx: int | None = None
    boot_args: str | None = None
    stage_reached: int = -1
    stage_evidence: dict[int, str] = {}
    ign_seen = False
    ign_halted = False
    panicked = False

    # service_name -> tracking record; distinct PIDs prevent same-PID exec chains
    # (e.g. rc_script_wrapper -> sh -> bash) from being miscounted as restarts/crash-loops.
    services: OrderedDict[str, dict] = OrderedDict()
    pid_to_service: dict[str, str] = {}
    pid_launchd_label: dict[str, str] = {}
    # Deduplicate launchd exit + kernel exit for the exact same (service, pid)
    recorded_exits: set[tuple[str, str]] = set()
    recorded_bad_pids: dict[str, set[str]] = {}

    def touch_service(name: str, pid: str | None = None, is_launchd_label: bool = False) -> dict:
        key = _normalize_service_name(name)
        if key not in services:
            services[key] = {
                "name": key,
                "pids": [],
                "starts": 0,
                "exits": 0,
                "bad_exits": 0,
                "exit_reasons": [],
            }
        rec = services[key]
        if pid:
            if is_launchd_label:
                pid_launchd_label[pid] = key
                pid_to_service[pid] = key
            elif pid not in pid_launchd_label:
                pid_to_service[pid] = key
            if pid not in rec["pids"]:
                rec["pids"].append(pid)
                rec["starts"] = len(rec["pids"])
        return rec

    def record_exit(name: str, pid: str, reason: str, prefer_overwrite: bool = False) -> None:
        key = pid_launchd_label.get(pid) or _normalize_service_name(name)
        rec = touch_service(key, pid)
        bad = not _is_clean_exit(reason)
        pair = (key, pid)
        if pair not in recorded_exits:
            recorded_exits.add(pair)
            rec["exits"] += 1
            rec["exit_reasons"].append(f"pid {pid}: {reason}")
        elif prefer_overwrite:
            # Replace terse kernel status with richer launchd reason if same (service, pid)
            for i in range(len(rec["exit_reasons"]) - 1, -1, -1):
                if rec["exit_reasons"][i].startswith(f"pid {pid}:"):
                    rec["exit_reasons"][i] = f"pid {pid}: {reason}"
                    break
        if bad:
            s = recorded_bad_pids.setdefault(key, set())
            if pid not in s:
                s.add(pid)
                rec["bad_exits"] = len(s)

    def mark_stage(idx: int, evidence: str):
        nonlocal stage_reached
        if idx not in stage_evidence:
            stage_evidence[idx] = evidence[:160]
        if idx > stage_reached:
            stage_reached = idx

    first_error: dict | None = None
    ws_started_line: int | None = None
    ws_pids: list[str] = []
    ws_exits: list[str] = []
    ws_swap_line: int | None = None
    ws_swap_pid: str | None = None
    ws_swap_proc: str | None = None
    ws_copy_line: int | None = None
    ws_copy_desc: str | None = None
    garbled_lines = 0

    for idx, line in enumerate(lines, 1):
        if not line:
            continue
        if "\ufffd" in line:
            garbled_lines += 1
        if GAP_MARKER in line:
            has_gap = True
            if gap_line_idx is None:
                gap_line_idx = idx
            continue

        # Under stderr-log=1, launchd prints every log line once to console AND once as
        # "fd2: pid 1 launchd: ..."; skip the duplicate fd2 echo to avoid double counting.
        if line.startswith("fd2: pid 1 launchd:"):
            continue

        # Boot args
        m_args = RE_BOOT_ARGS.search(line)
        if m_args and boot_args is None:
            boot_args = m_args.group(1).strip()
            mark_stage(0, line)

        if "Darwin Kernel Version" in line:
            mark_stage(0, line)
        if "apfs_vfsop_mountroot" in line or "mount-complete volume" in line:
            mark_stage(1, line)
        if "load_init_program: attempting to load /sbin/launchd" in line or "launchd logging initialized" in line:
            mark_stage(2, line)
        if "Darwin Ignition Sequence" in line:
            ign_seen = True
            mark_stage(2, line)
        if "libignition:" in line and "halt after stage" in line:
            ign_halted = True

        # launchd boot tasks
        m_bt = RE_LAUNCHD_BOOT_TASK.search(line)
        if m_bt:
            task, action = m_bt.group(1), m_bt.group(2)
            if action == "Doing boot task":
                if task == "mount-phase-1":
                    mark_stage(3, line)
                elif task == "data-protection":
                    mark_stage(4, line)
                elif task == "restore-datapartition":
                    mark_stage(5, line)
                elif task == "rc.cdrom":
                    mark_stage(6, line)
                elif task == "fips":
                    mark_stage(7, line)

        if "apfs_boot_util" in line:
            mark_stage(3, line)
        if "rc.temporaryDataVolume" in line or "y700-min rc.temporaryDataVolume" in line or "mount_tmpfs" in line:
            mark_stage(5, line)
        if "rc.cdrom" in line and "Skipping boot-task" not in line:
            mark_stage(6, line)
        if "Early boot complete. Continuing system boot." in line or "entering bootstrap mode" in line:
            mark_stage(7, line)

        # Service spawns & exits (launchd)
        m_sp = RE_LAUNCHD_SPAWN.search(line)
        if m_sp:
            label = m_sp.group(1)
            pid = m_sp.group(3) or m_sp.group(2)
            touch_service(label, pid, is_launchd_label=True)
            mark_stage(8, line)
            if _is_ui_service(label):
                mark_stage(9, line)
            if _is_windowserver(label):
                if ws_started_line is None:
                    ws_started_line = idx
                if pid not in ws_pids:
                    ws_pids.append(pid)

        m_ex = RE_LAUNCHD_EXIT.search(line)
        if m_ex:
            label, pid, reason = m_ex.group(1), m_ex.group(2), m_ex.group(3).strip()
            touch_service(label, pid, is_launchd_label=True)
            record_exit(label, pid, reason, prefer_overwrite=True)
            if _is_windowserver(label):
                ws_exits.append(f"line {idx}: pid {pid} {reason}")

        m_ec = RE_LAUNCHD_EXITED_CODE.search(line)
        if m_ec:
            label, pid, code = m_ec.group(1), m_ec.group(2), m_ec.group(3)
            touch_service(label, pid, is_launchd_label=True)
            record_exit(label, pid, f"code={code}", prefer_overwrite=False)
            if _is_windowserver(label) and not any(f"pid {pid}" in x for x in ws_exits):
                ws_exits.append(f"line {idx}: pid {pid} code={code}")

        # Kernel exec-log=1 lines
        m_kex = RE_KERNEL_EXEC.search(line)
        if m_kex:
            pid, prog = m_kex.group(1), _normalize_service_name(m_kex.group(2))
            if prog != "xpcproxy":
                # If launchd already named this PID, attribute to that service rather than splitting
                sname = pid_launchd_label.get(pid, prog)
                touch_service(sname, pid)
                # Only real daemons (NOT boot-script helpers like bash/ditto/mount_tmpfs) count as stage 6
                if prog not in BOOT_HELPER_EXECS and (stage_reached >= 7 or prog in KNOWN_DAEMON_EXECS):
                    mark_stage(8, line)
                if _is_ui_service(prog):
                    mark_stage(9, line)
                if _is_windowserver(prog):
                    if ws_started_line is None:
                        ws_started_line = idx
                    if pid not in ws_pids:
                        ws_pids.append(pid)

        m_kexit = RE_KERNEL_EXIT.search(line)
        if m_kexit:
            kind, pid, rest = m_kexit.group(1), m_kexit.group(2), m_kexit.group(3).strip()
            # Note: under exec-log=1, when PID 4 execs sh -> bash, the kernel logs
            # "exit: pid 4 sh status 0" for the old image (status 0). Never treat that as a crash.
            rest_toks = rest.split()
            prog_in_line = rest_toks[0].strip("()") if rest_toks and not rest_toks[0].startswith("status") else None
            sname = pid_launchd_label.get(pid) or pid_to_service.get(pid) or (
                "WindowServer" if "WindowServer" in rest else (prog_in_line or f"pid/{pid}")
            )
            reason = f"{kind} {rest}".strip()
            # Skip clean image-replacement exit lines where the SAME pid already exec'd a new program
            if not (kind == "exit" and _is_clean_exit(reason) and prog_in_line in BOOT_HELPER_EXECS and sname != prog_in_line):
                record_exit(sname, pid, reason, prefer_overwrite=False)
            if (_is_windowserver(sname) or pid in ws_pids or "WindowServer" in rest) and not any(
                f"pid {pid}" in x for x in ws_exits
            ):
                ws_exits.append(f"line {idx}: pid {pid} {reason}")

        # NativeGopDisplay first swap & first copy
        m_swap = RE_FIRST_SWAP.search(line)
        if m_swap and ws_swap_line is None:
            ws_swap_line = idx
            ws_swap_pid = m_swap.group(1)
            ws_swap_proc = m_swap.group(2)
            if ws_swap_proc and _is_windowserver(ws_swap_proc):
                mark_stage(9, line)
                if ws_started_line is None:
                    ws_started_line = idx
                if ws_swap_pid and ws_swap_pid not in ws_pids:
                    ws_pids.append(ws_swap_pid)

        m_copy = RE_FIRST_COPY.search(line)
        if m_copy and ws_copy_line is None:
            ws_copy_line = idx
            ws_copy_desc = f"{m_copy.group(1)} format {m_copy.group(2)}"

        if "panic(" in line:
            panicked = True

        # First high-signal error
        if first_error is None:
            for kind, pat in RE_ERROR_CANDIDATES:
                if pat.search(line):
                    first_error = {"line": idx, "kind": kind, "text": line[:200]}
                    break

    exec_log = _boot_arg_int(boot_args, "exec-log")
    stderr_log = _boot_arg_int(boot_args, "stderr-log")
    dyld_flags = _boot_arg_int(boot_args, "dyld_flags")

    # Stage 8 (first frame) ONLY when positive evidence holds: WindowServer submitted first swap,
    # driver copied it, exec-log=1 confirms exits would be logged, no exit observed, and no gap after swap.
    ws_frame_submitted = bool(ws_swap_line is not None and ws_swap_proc == "WindowServer")
    ws_frame_copied = bool(ws_frame_submitted and ws_copy_line is not None and ws_copy_line >= ws_swap_line)
    gap_after_swap = bool(has_gap and gap_line_idx is not None and ws_swap_line is not None and gap_line_idx >= ws_swap_line)
    if ws_frame_copied and not ws_exits and not panicked and (exec_log is not None and exec_log >= 1) and not gap_after_swap:
        mark_stage(10, f"line {ws_swap_line}: WindowServer pid {ws_swap_pid} -> line {ws_copy_line}: first copy {ws_copy_desc}")

    # Crash-loop: strictly requires >= 2 DISTINCT PIDs of a real service (not shell/boot-script
    # utilities like grep/bash returning non-zero exit codes) exiting with non-zero status / signal.
    crash_loops = [
        rec for rec in services.values()
        if rec["bad_exits"] >= 2 and rec["name"] not in BOOT_HELPER_EXECS
    ]

    # Strict honest WindowServer assessment ("看不出来" whenever evidence is missing!)
    if stage_reached < 0:
        ws_started_status = "看不出来（日志中无可识别启动记录）"
        ws_exited_status = "看不出来"
        ws_frame_status = "看不出来"
    else:
        if ws_started_line is not None:
            ws_started_status = f"是（首次出现于第 {ws_started_line} 行，pid={','.join(ws_pids) or '?'}）"
        elif has_gap:
            ws_started_status = "看不出来（日志中段有空洞且未见 WindowServer 记录）"
        elif stage_reached < 8:
            ws_started_status = f"否（未到图形阶段，停在 {STAGES[stage_reached][1]}）"
        else:
            ws_started_status = "否（已进入守护进程阶段，但日志中未见 WindowServer 启动）"

        if ws_exits:
            ws_exited_status = f"是（共 {len(ws_exits)} 次：{'; '.join(ws_exits[:3])}）"
        elif ws_started_line is None:
            ws_exited_status = "看不出来（未确认 WindowServer 启动）" if has_gap else "不适用（未启动）"
        elif has_gap and gap_line_idx is not None and gap_line_idx >= ws_started_line:
            ws_exited_status = "看不出来（WindowServer 启动后日志有中段空洞，退出事件可能丢失）"
        elif exec_log is None or exec_log < 1:
            ws_exited_status = "看不出来（启动参数未确认 exec-log=1，无法证明未退出）"
        else:
            ws_exited_status = "未见退出（已确认 exec-log=1 且启动后日志无空洞）"

        if ws_frame_copied:
            if ws_exits:
                ws_frame_status = f"曾提交并复制（{ws_copy_desc}），但 WindowServer 随后退出"
            elif gap_after_swap:
                ws_frame_status = f"曾提交并复制（{ws_copy_desc}），但之后日志有空洞（存活状态看不出来）"
            elif exec_log is None or exec_log < 1:
                ws_frame_status = f"曾提交并复制（{ws_copy_desc}），但未确认 exec-log=1（是否存活看不出来）"
            else:
                ws_frame_status = f"是（WindowServer pid {ws_swap_pid} 第 {ws_swap_line} 行提交，第 {ws_copy_line} 行复制 {ws_copy_desc}）"
        elif ws_swap_line is not None and ws_swap_proc != "WindowServer":
            ws_frame_status = f"否（首次 swap 来自 {ws_swap_proc or '未知进程'}，不是 WindowServer）"
        elif ws_frame_submitted:
            ws_frame_status = f"未完成（WindowServer 第 {ws_swap_line} 行提交 swap，但未见 NativeGopDisplay first copy）"
        elif has_gap:
            ws_frame_status = "看不出来（日志中段有空洞且未见 first swap / first copy）"
        else:
            ws_frame_status = "否（未见 NativeGopDisplay first swap / first copy）"

    furthest_name = (
        f"{STAGES[stage_reached][1]}（{STAGES[stage_reached][2]}）"
        if stage_reached >= 0
        else "看不出来（日志缺少可识别阶段证据）"
    )
    if ign_seen and ign_halted and stage_reached <= 2:
        furthest_name += " [停在 libignition，缺 dyld_flags=8]"

    return {
        "furthest_stage_index": stage_reached,
        "furthest_stage": furthest_name,
        "stage_evidence": {STAGES[k][1]: v for k, v in sorted(stage_evidence.items())},
        "boot_args": boot_args,
        "exec_log": exec_log,
        "stderr_log": stderr_log,
        "dyld_flags": dyld_flags,
        "has_gap": has_gap,
        "panicked": panicked,
        "garbled_lines": garbled_lines,
        "services": list(services.values()),
        "crash_loops": crash_loops,
        "first_error": first_error,
        "windowserver": {
            "started": ws_started_status,
            "exited": ws_exited_status,
            "first_frame": ws_frame_status,
            "pids": ws_pids,
        },
    }


def format_report(res: dict, path: str) -> str:
    out = [f"=== BaseSystem 启动阶段分析: {path} ==="]
    out.append(f"最远阶段: {res['furthest_stage']}")
    if res["boot_args"] is not None:
        out.append(
            f"启动参数: exec-log={res['exec_log']} stderr-log={res['stderr_log']} dyld_flags={res['dyld_flags']}"
        )
    else:
        out.append("启动参数: 看不出来（未见 Kernel boot args 行）")
    flags = []
    if res["has_gap"]:
        flags.append("日志中段有空洞（----- latest part of the log -----）")
    if res["panicked"]:
        flags.append("检测到内核 panic")
    if res["garbled_lines"]:
        flags.append(f"含 {res['garbled_lines']} 行乱码/坏字节（已容错跳过）")
    if flags:
        out.append("日志提示: " + "；".join(flags))

    if res["first_error"]:
        fe = res["first_error"]
        out.append(f"首个报错: [第 {fe['line']} 行 / {fe['kind']}] {fe['text']}")
    else:
        out.append("首个报错: 未发现（若日志被截断或未开 stderr-log=1/exec-log=1，可能看不出来）")

    ws = res["windowserver"]
    out.append("WindowServer 状态:")
    out.append(f"  - 是否拉起: {ws['started']}")
    out.append(f"  - 是否退出: {ws['exited']}")
    out.append(f"  - 第一帧:   {ws['first_frame']}")

    if res["crash_loops"]:
        out.append(f"反复崩溃服务 ({len(res['crash_loops'])}):")
        for c in res["crash_loops"]:
            out.append(
                f"  - {c['name']}: starts={c['starts']} bad_exits={c['bad_exits']} pids={','.join(c['pids'][:8])}{'...' if len(c['pids']) > 8 else ''} ({'; '.join(c['exit_reasons'][:4])})"
            )
    else:
        out.append("反复崩溃服务: 无")

    if res["services"]:
        out.append(f"已识别服务/进程 ({len(res['services'])}):")
        for s in res["services"]:
            tail = f" | 退出: {'; '.join(s['exit_reasons'][:3])}" if s["exit_reasons"] else ""
            pids_s = ",".join(s["pids"][:6]) + ("..." if len(s["pids"]) > 6 else "")
            out.append(f"  - {s['name']}: starts={s['starts']} exits={s['exits']} bad_exits={s['bad_exits']} pids={pids_s}{tail}")
    else:
        out.append("已识别服务/进程: 看不出来（日志中未见 launchd/exec 进程记录）")

    return "\n".join(out)


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("klog", help="path to decoded kernel log text file (e.g. klog.txt or restore-*.txt)")
    ap.add_argument("--json", action="store_true", help="output machine-readable JSON")
    args = ap.parse_args()

    p = Path(args.klog)
    if not p.is_file():
        sys.exit(f"stage.py: file not found: {p}")
    raw = p.read_bytes().decode("utf-8", errors="replace")
    res = analyze_log(raw)
    if args.json:
        print(json.dumps(res, ensure_ascii=False, indent=2))
    else:
        print(format_report(res, str(p)))


if __name__ == "__main__":
    main()
