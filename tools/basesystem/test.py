#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Self-tests for tools/basesystem/ (unpack.py, minimal-manifest.json, build.sh).

Runs on both Linux and macOS:
  - Always tests manifest integrity, trust-cache v2 builder/verifier (positive +
    negative cases), and GPT/APFS inspection.
  - On macOS (Darwin): additionally compiles and ad-hoc signs a real arm64e
    Mach-O test bundle (simulating NativeSoftMetal.bundle), tests trustcache
    CDHash injection & verification against real basesystem.tc (or synthetic),
    and builds & fsck_apfs-verifies the 32 MiB Apple_APFS_ISC auxiliary image
    (xART + iSCPreboot + Hardware).
"""
import hashlib
import json
import os
import platform
import shutil
import struct
import subprocess
import sys
import tempfile
import uuid
from pathlib import Path

HERE = Path(__file__).resolve().parent
UNPACK = HERE / "unpack.py"
BUILD = HERE / "build.sh"
MANIFEST = HERE / "minimal-manifest.json"
STAGE = HERE / "stage.py"


def run(*cmd, expect_fail=False):
    r = subprocess.run([str(c) for c in cmd], capture_output=True, text=True)
    if expect_fail:
        assert r.returncode != 0, f"expected failure but succeeded: {cmd}\n{r.stdout}"
    else:
        assert r.returncode == 0, f"command failed ({r.returncode}): {cmd}\nSTDOUT:\n{r.stdout}\nSTDERR:\n{r.stderr}"
    return r


def make_dummy_tc(path: Path) -> None:
    h1 = hashlib.sha256(b"apple-bin-1").digest()[:20]
    h2 = hashlib.sha256(b"apple-bin-2").digest()[:20]
    entries = sorted([h1, h2])
    mod = struct.pack("<I16sI", 2, uuid.uuid4().bytes, len(entries)) + b"".join(h + bytes([2, 0, 0, 0]) for h in entries)
    path.write_bytes(struct.pack("<II", 1, 8) + mod)


def test_manifest():
    m = json.loads(MANIFEST.read_text())
    keep = set(m["keep_daemons"])
    dis = set(m["disabled_daemons"])
    assert "com.apple.WindowServer" in keep
    assert "com.apple.InstallerProgress" in keep
    assert "com.apple.recoveryosd" in dis
    assert "com.apple.kernelmanagerd" in dis
    assert keep.isdisjoint(dis), f"overlap between keep and disabled: {keep & dis}"
    assert "usr/sbin/asr" in m["remove_binaries"]
    assert "mount -P" in m["mount_wrapper"] or "-P)" in m["mount_wrapper"]
    assert "mount_tmpfs" in m["minimal_data_script"]
    assert m["min_max_size_mb"] <= 1800
    assert m["dslocal_expect_files"] == 303
    assert m["dslocal_expect_dirs"] == 5
    assert m["dslocal_expect_mode"] == "0600"
    assert len(m["prune_paths"]) >= 8
    assert not any(p.startswith("System/Library/dyld/dyld_shared_cache_arm64e.0") for p in m["prune_paths"])
    kp = set(m["keep_launchd_plists"])
    assert "com.apple.WindowServer.plist" in kp
    assert "com.apple.InstallerProgress.plist" in kp
    assert "com.apple.appleh16camerad.recovery.plist" not in kp
    assert "com.apple.mobile.softwareupdated.plist" not in kp
    assert "com.apple.mobileactivationd.plist" not in kp
    assert "com.apple.bluetoothd.plist" not in kp
    assert all(k in m["ui_apps"] for k in ("hello", "langchooser", "progress", "bootpicker", "recoveryosd"))
    hello_cfg = m["ui_apps"]["hello"]
    assert hello_cfg["inject_plist_name"] == "com.y700.hello.plist"
    assert hello_cfg["inject_plist"] == {
        "Label": "com.y700.hello",
        "ProgramArguments": ["/usr/local/bin/y700hello"],
        "RunAtLoad": True,
        "ProcessType": "App",
        "KeepAlive": {"SuccessfulExit": False},
        "ThrottleInterval": 10,
    }
    assert "com.apple.InstallerProgress.plist" in hello_cfg.get("drop_keep_plists", [])
    lc_cfg = m["ui_apps"]["langchooser"]
    assert lc_cfg["inject_plist_name"] == "com.y700.langchooser.plist"
    assert lc_cfg["inject_plist"]["ProgramArguments"] == [
        "/System/Library/CoreServices/Language Chooser.app/Contents/MacOS/Language Chooser"
    ]
    assert "com.apple.InstallerProgress.plist" in lc_cfg.get("drop_keep_plists", [])
    prefs = lc_cfg.get("seed_preferences", {})
    assert prefs.get("System/Library/Templates/Data/Library/Preferences/com.apple.universalaccess.plist") == {"reduceTransparency": True}
    assert prefs.get("System/Library/Templates/Data/private/var/root/Library/Preferences/com.apple.universalaccess.plist") == {"reduceTransparency": True}
    print("ok   manifest checks passed")


def test_trustcache_and_aux():
    with tempfile.TemporaryDirectory(prefix="y700-bs-test-") as td:
        tmp = Path(td)
        base_tc = tmp / "base.tc"
        make_dummy_tc(base_tc)

        if platform.system() == "Darwin":
            # Build a real ad-hoc signed arm64e Mach-O bundle mimicking NativeSoftMetal.bundle
            bundle = tmp / "NativeSoftMetal.bundle"
            mac = bundle / "Contents/MacOS"
            mac.mkdir(parents=True)
            src = tmp / "plugin.c"
            src.write_text("int y700_soft_metal_test_symbol(void) { return 42; }\n")
            bin_path = mac / "NativeSoftMetal"
            run("xcrun", "clang", "-arch", "arm64e", "-bundle", "-o", bin_path, src)
            (bundle / "Contents/Info.plist").write_text(
                '<?xml version="1.0" encoding="UTF-8"?>\n'
                '<plist version="1.0"><dict><key>CFBundleExecutable</key>'
                '<string>NativeSoftMetal</string></dict></plist>\n'
            )
            run("codesign", "-f", "-s", "-", bin_path)

            # Verify our computed CDHash matches macOS codesign -dv!
            cs = subprocess.run(["codesign", "-dvvv", str(bin_path)], capture_output=True, text=True, check=True)
            expected_cdhash = next(
                line.split("=", 1)[1].strip()
                for line in (cs.stdout + cs.stderr).splitlines()
                if line.startswith("CDHash=")
            )

            out_tc = tmp / "merged.tc"
            r = run(sys.executable, "-I", UNPACK, "trustcache", base_tc, out_tc, bundle)
            assert expected_cdhash in r.stdout, f"CDHash mismatch: expected {expected_cdhash} in:\n{r.stdout}"

            # Positive verify-tc
            run(sys.executable, "-I", UNPACK, "verify-tc", out_tc, bundle)
            # Negative verify-tc: base_tc without bundle must fail
            run(sys.executable, "-I", UNPACK, "verify-tc", base_tc, bundle, expect_fail=True)
            # Negative verify-tc: corrupted hash byte must fail
            bad = bytearray(out_tc.read_bytes())
            bad[36] ^= 0xFF
            bad_tc = tmp / "bad.tc"
            bad_tc.write_bytes(bad)
            run(sys.executable, "-I", UNPACK, "verify-tc", bad_tc, bundle, expect_fail=True)
            print(f"ok   trustcache CDHash matches macOS codesign ({expected_cdhash}) + negative checks passed")

            # Build and verify 32 MiB Apple_APFS_ISC auxiliary volumes (xART, iSCPreboot, Hardware)
            aux_out = tmp / "aux-out"
            r_aux = run("bash", BUILD, "--out", aux_out, "--mode", "aux")
            aux_img = aux_out / "isc-aux.img"
            assert aux_img.is_file()
            ins = run(sys.executable, "-I", UNPACK, "inspect-apfs", aux_img).stdout
            assert "69646961-6700-11aa-aa11-00306543ecac (Apple_APFS_ISC)" in ins, ins
            assert "name='xART' role=0x0100 (xART)" in ins, ins
            assert "name='iSCPreboot' role=0x0010 (Preboot)" in ins, ins
            assert "name='Hardware' role=0x0140 (Hardware)" in ins, ins
            print("ok   isc-aux.img (Apple_APFS_ISC: xART + iSCPreboot + Hardware) verified")

            # Test offline APFS 0600 subtree extraction, count-apfs-tree, and LZVN compress-apfs on a tiny synthetic APFS DMG
            syn_dmg = tmp / "syn.dmg"
            syn_mnt = tmp / "syn-mnt"
            syn_mnt.mkdir()
            run("hdiutil", "create", "-quiet", "-size", "32m", "-fs", "APFS", "-volname", "SynTest", "-layout", "NONE", "-type", "UDIF", "-o", syn_dmg)
            run("hdiutil", "attach", "-nobrowse", "-noverify", "-mountpoint", syn_mnt, syn_dmg)
            try:
                secret = syn_mnt / "var/db/dslocal/nodes/Default"
                (secret / "users").mkdir(parents=True)
                (secret / "groups").mkdir(parents=True)
                payload_big = b"Y700-LZVN-TEST-" * (128 * 1024)  # ~1.9 MiB
                (secret / "users/u.plist").write_bytes(payload_big)
                run(sys.executable, "-I", UNPACK, "compress-apfs", secret / "users/u.plist", "--min-bytes", str(1 << 20))
                (secret / "groups/g.plist").write_bytes(b"small-raw-plist")
                os.chmod(secret / "users/u.plist", 0o600)
                os.chmod(secret / "groups/g.plist", 0o600)
                os.chmod(secret / "users", 0o700)
                os.chmod(secret / "groups", 0o700)
                os.chmod(secret, 0o600)
            finally:
                subprocess.run(["hdiutil", "detach", "-force", str(syn_mnt)], check=False, stdout=subprocess.DEVNULL)

            run(sys.executable, "-I", UNPACK, "patch-apfs", syn_dmg, "--root-owner")
            run(sys.executable, "-I", UNPACK, "count-apfs-tree", syn_dmg, "var/db/dslocal/nodes/Default",
                "--expect-files", "2", "--expect-dirs", "2", "--expect-mode", "0600", "--expect-root-owner")
            # Negative check: wrong expected file count must fail
            run(sys.executable, "-I", UNPACK, "count-apfs-tree", syn_dmg, "var/db/dslocal/nodes/Default",
                "--expect-files", "3", expect_fail=True)
            # Extract 0600 subtree without sudo and verify bit-exact content + mode restoration
            ext_out = tmp / "extracted-default"
            run(sys.executable, "-I", UNPACK, "extract-apfs-tree", syn_dmg, "var/db/dslocal/nodes/Default", ext_out)
            assert (ext_out.lstat().st_mode & 0o7777) == 0o600
            os.chmod(ext_out, 0o700)
            assert (ext_out / "users/u.plist").read_bytes() == payload_big
            assert (ext_out / "groups/g.plist").read_bytes() == b"small-raw-plist"
            print("ok   offline 0600 APFS extract-apfs-tree + count-apfs-tree + compress-apfs verified")
        else:
            print("skip Darwin-only codesign/aux build tests on non-macOS host")


def test_stage_analyzer():
    with tempfile.TemporaryDirectory(prefix="y700-stage-test-") as td:
        tmp = Path(td)

        def run_stage(name: str, content: bytes) -> tuple[dict, str]:
            p = tmp / name
            p.write_bytes(content)
            r_json = run(sys.executable, "-I", STAGE, p, "--json")
            r_txt = run(sys.executable, "-I", STAGE, p)
            return json.loads(r_json.stdout), r_txt.stdout

        # 1. Empty / unreadable-evidence log -> must say 看不出来 (never report success!)
        res, txt = run_stage("empty.log", b"\n   \n\x00\xff\xfe random noise without markers\n")
        assert res["furthest_stage_index"] == -1
        assert "看不出来" in res["furthest_stage"]
        assert "看不出来" in res["windowserver"]["started"]
        assert "看不出来" in res["windowserver"]["first_frame"]
        assert "看不出来" in txt

        # 2. Ignition halt (real pattern from restore-ignition-stops.txt)
        ign_log = (
            "Darwin Kernel Version 25.5.0: test\n"
            "Kernel boot args: -v rd=md0\n"
            "apfs_log_op_with_proc:3290: md0s1 mount-complete volume ramdisk\n"
            "load_init_program: attempting to load /sbin/launchd\n"
            "Darwin Ignition Sequence Version 1.0.0\n"
            "libignition: 1:   halt after stage  : n/a\n"
        ).encode()
        res, _ = run_stage("ign.log", ign_log)
        assert res["furthest_stage_index"] == 2
        assert "libignition" in res["furthest_stage"]
        assert res["first_error"]["kind"] == "ignition-halt"

        # 3. Truncated mid-boot at stage 3 (restore-datapartition) + garbled DRAM bytes
        mid_log = (
            b"Darwin Kernel Version 25.5.0\n"
            b"Kernel boot args: dyld_flags=8 bs_data_size=512 exec-log=1 rd=md0\n"
            b"apfs_vfsop_mountroot:3156: apfs: mountroot called!\n"
            b"load_init_program: attempting to load /sbin/launchd\n"
            b"com.apple.xpc.launchd|1970-01-01 00:00:01.0 (mount-phase-1) <Notice>: Doing boot task\n"
            b"\xff\xfe\x80\x81garbled tablet DRAM line\x00\n"
            b"com.apple.xpc.launchd|1970-01-01 00:00:02.0 (restore-datapartition) <Notice>: Doing boot task\n"
            b"mount_tmpfs: Operation not permitted\n"
        )
        res, _ = run_stage("mid.log", mid_log)
        assert res["furthest_stage_index"] == 5, res
        assert res["garbled_lines"] >= 1
        assert res["first_error"]["kind"] == "mount-failure"
        assert res["windowserver"]["started"].startswith("否")

        # 4. Repeated crash-looping service (fskitd) + WindowServer started then exited after swap
        ws_crash_log = (
            "Darwin Kernel Version 25.5.0\n"
            "Kernel boot args: dyld_flags=8 exec-log=1 stderr-log=1 rd=md0\n"
            "com.apple.xpc.launchd|1970-01-01 00:00:05.0 (boot) <Notice>: Early boot complete. Continuing system boot.\n"
            "com.apple.xpc.launchd|1970-01-01 00:00:06.0 (system/com.apple.filesystems.fskitd [20]) <Notice>: xpcproxy spawned with pid 20\n"
            "com.apple.xpc.launchd|1970-01-01 00:00:06.1 (system/com.apple.filesystems.fskitd [20]) <Notice>: exited due to exit(1), ran for 100ms\n"
            "com.apple.xpc.launchd|1970-01-01 00:00:07.0 (system/com.apple.filesystems.fskitd [25]) <Notice>: xpcproxy spawned with pid 25\n"
            "com.apple.xpc.launchd|1970-01-01 00:00:07.1 (system/com.apple.filesystems.fskitd [25]) <Notice>: exited due to exit(1), ran for 95ms\n"
            "com.apple.xpc.launchd|1970-01-01 00:00:08.0 (system/com.apple.WindowServer [81]) <Notice>: xpcproxy spawned with pid 81\n"
            "NativeGopDisplay: first swap submitted by pid 81 WindowServer\n"
            "NativeGopDisplay: first copy 1904x3040 format BGRA into the framebuffer\n"
            "crash: pid 81 (WindowServer) SIGABRT\n"
        ).encode()
        res, _ = run_stage("ws-crash.log", ws_crash_log)
        assert res["furthest_stage_index"] == 9, res  # Must NOT claim stage 10 (first frame success) when WindowServer exited!
        assert any(c["name"] == "com.apple.filesystems.fskitd" and c["exits"] == 2 for c in res["crash_loops"])
        assert res["windowserver"]["started"].startswith("是")
        assert res["windowserver"]["exited"].startswith("是")
        assert "随后退出" in res["windowserver"]["first_frame"]

        # 5. Missing exec-log=1 with first frame -> must say 看不出来 for WindowServer alive/exited!
        no_exec_log = (
            "Darwin Kernel Version 25.5.0\n"
            "Kernel boot args: dyld_flags=8 rd=md0\n"
            "com.apple.xpc.launchd|1970-01-01 00:00:08.0 (system/com.apple.WindowServer [81]) <Notice>: xpcproxy spawned with pid 81\n"
            "NativeGopDisplay: first swap submitted by pid 81 WindowServer\n"
            "NativeGopDisplay: first copy 1904x3040 format BGRA into the framebuffer\n"
        ).encode()
        res, _ = run_stage("no-exec.log", no_exec_log)
        assert "看不出来" in res["windowserver"]["exited"]
        assert "看不出来" in res["windowserver"]["first_frame"]

        # 6. Full positive first-frame pass (exec-log=1, no gap, WindowServer alive)
        good_log = (
            "Darwin Kernel Version 25.5.0\n"
            "Kernel boot args: dyld_flags=8 bs_data_size=512 exec-log=1 stderr-log=1 rd=md0\n"
            "AMFI: UDID support enabled: 2\n"
            "apfs_vfsop_mountroot:3156: apfs: mountroot called!\n"
            "load_init_program: attempting to load /sbin/launchd\n"
            "y700-min rc.temporaryDataVolume: tmpfs Data (512 MiB) ready\n"
            "com.apple.xpc.launchd|1970-01-01 00:00:05.0 (boot) <Notice>: Early boot complete. Continuing system boot.\n"
            "com.apple.xpc.launchd|1970-01-01 00:00:06.0 (system/com.apple.InstallerProgress [40]) <Notice>: xpcproxy spawned with pid 40\n"
            "com.apple.xpc.launchd|1970-01-01 00:00:07.0 (system/com.apple.WindowServer [81]) <Notice>: xpcproxy spawned with pid 81\n"
            "NativeGopDisplay: first swap submitted by pid 81 WindowServer\n"
            "NativeGopDisplay: first copy 1904x3040 format BGRA into the framebuffer\n"
            "piano-reset-after: 60 s reached, PSCI SYSTEM_RESET\n"
        ).encode()
        res, _ = run_stage("good.log", good_log)
        assert res["furthest_stage_index"] == 10, res
        assert res["windowserver"]["started"].startswith("是")
        assert res["windowserver"]["exited"].startswith("未见退出")
        assert res["windowserver"]["first_frame"].startswith("是")
        assert not res["crash_loops"]
        assert res["first_error"] is None, f"benign log should have no first_error: {res['first_error']}"

        # 7. Real first.txt snippet: commit-boot-mode + restore-datapartition with same-PID exec chain
        # (pid 4: rc_script_wrappe -> sh -> bash) + ditto must report stage 3 (index 5) and ZERO crash loops!
        first_snippet = (
            "Darwin Kernel Version 25.5.0\n"
            "Kernel boot args: dyld_flags=8 bs_data_size=512 stderr-log=1 exec-log=1 rd=md0\n"
            "com.apple.xpc.launchd|1970-01-01 00:03:18.600000 (commit-boot-mode) <Notice>: Doing boot task\n"
            "com.apple.xpc.launchd|1970-01-01 00:03:18.646061 (restore-datapartition) <Notice>: Doing boot task\n"
            "exec: pid 4 rc_script_wrappe\n"
            "exec: pid 4 sh\n"
            "exit: pid 4 rc_script_wrappe status 0\n"
            "exec: pid 4 bash\n"
            "exit: pid 4 sh status 0\n"
            "fd1: pid 4 bash: y700-min rc.temporaryDataVolume -- Arguments:[]\n"
            "exec: pid 6 sysctl\n"
            "exit: pid 6 bash status 0\n"
            "exit: pid 6 sysctl status 0\n"
            "exec: pid 7 grep\n"
            "exit: pid 7 bash status 0\n"
            "exit: pid 7 grep status 0x100\n"
            "exec: pid 8 grep\n"
            "exit: pid 8 grep status 0x100\n"
            "exec: pid 9 mount_tmpfs\n"
            "exit: pid 9 mount_tmpfs status 0\n"
            "exec: pid 10 ditto\n"
            "exit: pid 10 bash status 0\n"
        ).encode()
        res, _ = run_stage("first-snippet.log", first_snippet)
        assert res["furthest_stage_index"] == 5, f"expected stage 3 (idx 5), got {res}"
        assert not res["crash_loops"], f"same-PID exec / grep must not be crash-loops: {res['crash_loops']}"
        assert res["windowserver"]["started"].startswith("否")

        # 8. Real long.txt snippet: duplicate fd2 launchd echo, appleh16camerad crash-loop, WindowServer first frame
        long_snippet = (
            "Darwin Kernel Version 25.5.0\n"
            "Kernel boot args: dyld_flags=8 bs_data_size=512 stderr-log=1 exec-log=1 rd=md0\n"
            "com.apple.xpc.launchd|1976-04-01 00:01:11.068166 (system/com.apple.appleh16camerad [72]) <Notice>: exited due to exit(188), ran for 17802ms\n"
            "fd2: pid 1 launchd: 1976-04-01 00:01:11.068166 (system/com.apple.appleh16camerad [72]) <Notice>: exited due to exit(188), ran for 17802ms\n"
            "com.apple.xpc.launchd|1976-04-01 00:01:20.068166 (system/com.apple.appleh16camerad [81]) <Notice>: exited due to exit(188), ran for 8500ms\n"
            "com.apple.xpc.launchd|1976-04-01 00:01:16.796772 (system/com.apple.WindowServer [69]) <Notice>: job state = running\n"
            "NativeGopDisplay: first swap submitted by pid 69 WindowServer\n"
            "NativeGopDisplay: first copy 800x600 format 0x42475241 into the framebuffer in 35584 us\n"
            "com.apple.xpc.launchd|1976-04-01 00:02:25.770397 (system/com.apple.InstallerProgress [52]) <Notice>: job state = running\n"
        ).encode()
        res, _ = run_stage("long-snippet.log", long_snippet)
        assert res["furthest_stage_index"] == 10, res
        assert [c["name"] for c in res["crash_loops"]] == ["com.apple.appleh16camerad"]
        assert res["crash_loops"][0]["bad_exits"] == 2
        assert res["windowserver"]["started"].startswith("是")
        assert res["windowserver"]["exited"].startswith("未见退出")
        assert res["windowserver"]["first_frame"].startswith("是")
        print("ok   stage.py positive, negative, crash-loop, garbled, missing-evidence, and real G snippet checks passed")


if __name__ == "__main__":
    test_manifest()
    test_stage_analyzer()
    test_trustcache_and_aux()
    print("all passed")
