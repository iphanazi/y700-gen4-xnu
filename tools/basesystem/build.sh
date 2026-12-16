#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# One-command reproducible builder for Y700 macOS BaseSystem (26C5035r) artifacts:
#   - basesystem-raw.{img,tc,roothash}   stock bare APFS BaseSystem + trustcache + roothash
#   - isc-aux.img                        32 MiB GPT Apple_APFS_ISC image (xART, iSCPreboot, Hardware)
#   - basesystem-full.{img,tc}           Path 1 unsealed BaseSystem (optional NativeSoftMetal staged)
#   - basesystem-min.{img,tc}            Path 2 minimal WindowServer shortcut (<=1800 MiB, pruned LaunchDaemons)
#   - basesystem-ui.{img,tc}             Path 2 + visible UI app (<=1800 MiB, default: y700hello)
#
# Usage:
#   tools/basesystem/build.sh --input DIR --out DIR [--soft-metal BUNDLE] [--mode all|raw|aux|full|min|ui] [--ui-app hello|langchooser|progress|bootpicker|recoveryosd] [--hello-bin PATH] [--out-name NAME]
#   tools/basesystem/build.sh --raw-prefix PREFIX --out DIR [--soft-metal BUNDLE] [--mode all|aux|full|min|ui] [--ui-app hello|langchooser|progress|bootpicker|recoveryosd] [--hello-bin PATH] [--out-name NAME]
#
# Notes:
#   - On Linux: --mode raw works natively (pure Python).
#   - On macOS: all modes work natively using Apple's hdiutil/newfs_apfs/fsck_apfs
#     (no sudo, no third-party Linux APFS kernel module; matches tools/mkapfs.sh).
#   - Never writes anything inside --input or the git repository.
set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
REPO_ROOT=$(cd "$HERE/../.." && pwd)
UNPACK="$HERE/unpack.py"
MANIFEST="$HERE/minimal-manifest.json"

INPUT_DIR=""
RAW_PREFIX=""
OUT_DIR=""
SOFT_METAL=""
HELLO_BIN=""
OUT_NAME=""
MODE="all"
UI_APP="hello"
CLONE_SIZE_MB=2688
MIN_SIZE_MB=1664
AUX_SIZE_MB=32
SIZE_MB_SET=0

while [ $# -gt 0 ]; do
  case "$1" in
    --input)       INPUT_DIR=$2; shift 2 ;;
    --raw-prefix)  RAW_PREFIX=$2; shift 2 ;;
    --out)         OUT_DIR=$2; shift 2 ;;
    --soft-metal)  SOFT_METAL=$2; shift 2 ;;
    --hello-bin)   HELLO_BIN=$2; shift 2 ;;
    --out-name)    OUT_NAME=$2; shift 2 ;;
    --mode)        MODE=$2; shift 2 ;;
    --ui-app)      UI_APP=$2; shift 2 ;;
    --size-mb)     CLONE_SIZE_MB=$2; MIN_SIZE_MB=$2; SIZE_MB_SET=1; shift 2 ;;
    --min-size-mb) MIN_SIZE_MB=$2; shift 2 ;;
    --aux-size-mb) AUX_SIZE_MB=$2; shift 2 ;;
    -h|--help)     sed -n '3,19p' "$0"; exit 0 ;;
    *)             echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done

[ -n "$OUT_DIR" ] || { echo "error: --out DIR is required" >&2; exit 2; }
mkdir -p "$OUT_DIR"

if [ -n "$SOFT_METAL" ]; then
  [ -f "$SOFT_METAL/Contents/Info.plist" ] || { echo "error: --soft-metal must be a .bundle with Contents/Info.plist: $SOFT_METAL" >&2; exit 2; }
fi

case "$MODE" in
  all|raw|aux|full|min|ui) ;;
  *) echo "error: invalid --mode $MODE (expected all|raw|aux|full|min|ui)" >&2; exit 2 ;;
esac

case "$UI_APP" in
  hello|langchooser|progress|bootpicker|recoveryosd) ;;
  *) echo "error: invalid --ui-app $UI_APP (expected hello|langchooser|progress|bootpicker|recoveryosd)" >&2; exit 2 ;;
esac

if [ -n "$HELLO_BIN" ]; then
  [ -f "$HELLO_BIN" ] || { echo "error: --hello-bin not found: $HELLO_BIN" >&2; exit 2; }
fi

need_macos() {
  [ "$(uname -s)" = "Darwin" ] || {
    echo "error: mode '$1' requires macOS (hdiutil/newfs_apfs/fsck_apfs); run --mode raw on Linux or run build.sh on the Mac" >&2
    exit 1
  }
}

# 1. Raw BaseSystem unpack (works on Linux and macOS)
if [ -n "$INPUT_DIR" ]; then
  RAW_PREFIX="$OUT_DIR/basesystem-raw"
  if [ "$MODE" = "all" ] || [ "$MODE" = "raw" ] || [ ! -f "$RAW_PREFIX.img" ]; then
    echo "=== [1/4] Unpacking stock BaseSystem from $INPUT_DIR ==="
    PYTHONDONTWRITEBYTECODE=1 python3 -I "$UNPACK" unpack "$INPUT_DIR" "$RAW_PREFIX"
  fi
fi

if [ "$MODE" = "raw" ]; then
  if [ -n "$SOFT_METAL" ]; then
    PYTHONDONTWRITEBYTECODE=1 python3 -I "$UNPACK" trustcache "$RAW_PREFIX.tc" "$OUT_DIR/basesystem-raw+softmetal.tc" "$SOFT_METAL"
    PYTHONDONTWRITEBYTECODE=1 python3 -I "$UNPACK" verify-tc "$OUT_DIR/basesystem-raw+softmetal.tc" "$SOFT_METAL"
  fi
  echo "done: raw mode complete in $OUT_DIR"
  exit 0
fi

# 2. Auxiliary APFS container: xART (0x0100), iSCPreboot (0x0010), Hardware (0x0140)
build_aux() {
  need_macos aux
  echo "=== [2/4] Building ${AUX_SIZE_MB} MiB Apple_APFS_ISC auxiliary volumes (xART, iSCPreboot, Hardware) ==="
  PYTHONDONTWRITEBYTECODE=1 python3 -I - "$UNPACK" "$OUT_DIR/isc-aux.img" "$AUX_SIZE_MB" <<'PY'
import os, plistlib, shutil, subprocess, sys, tempfile
from pathlib import Path

unpack, out_gpt, sz_mb = Path(sys.argv[1]), Path(sys.argv[2]), int(sys.argv[3])
tmp = Path(tempfile.mkdtemp(prefix="y700-aux-", dir=str(out_gpt.parent)))
try:
    raw = tmp / "isc-bare.img"
    with raw.open("wb") as f:
        f.truncate(sz_mb * 1024 * 1024)

    def attach_raw():
        att = plistlib.loads(subprocess.check_output([
            "hdiutil", "attach", "-imagekey", "diskimage-class=CRawDiskImage",
            "-nomount", "-nobrowse", "-plist", str(raw)
        ]))
        return min([e["dev-entry"] for e in att["system-entities"]], key=len)

    whole = attach_raw()
    try:
        subprocess.run(["newfs_apfs", "-C", whole], check=True)
    finally:
        subprocess.run(["hdiutil", "detach", "-force", whole], check=False, stdout=subprocess.DEVNULL)

    # Bump nx_max_file_systems=4 so a compact 32 MiB container can hold 3 APFS volumes
    subprocess.run([sys.executable, "-I", str(unpack), "patch-apfs", str(raw), "--max-fs", "4"], check=True)

    whole = attach_raw()
    try:
        apfs_list = plistlib.loads(subprocess.check_output(["diskutil", "apfs", "list", "-plist"]))
        cref = next("/dev/" + c["ContainerReference"] for c in apfs_list["Containers"]
                    if whole.removeprefix("/dev/") in [s["DeviceIdentifier"] for s in c.get("PhysicalStores", [])])
        for name in ("xART", "iSCPreboot", "Hardware"):
            subprocess.run(["newfs_apfs", "-A", "-v", name, "-U", "0", "-G", "0", cref], check=True)
    finally:
        subprocess.run(["hdiutil", "detach", "-force", whole], check=False, stdout=subprocess.DEVNULL)

    # Set exact Apple APFS roles: xART=0x0100, iSCPreboot=0x0010, Hardware=0x0140
    subprocess.run([
        sys.executable, "-I", str(unpack), "patch-apfs", str(raw),
        "--role", "xART=0x0100",
        "--role", "iSCPreboot=0x0010",
        "--role", "Hardware=0x0140",
    ], check=True)

    # Verify bare container with Apple's own fsck_apfs
    whole = attach_raw()
    try:
        apfs_list = plistlib.loads(subprocess.check_output(["diskutil", "apfs", "list", "-plist"]))
        c = next(c for c in apfs_list["Containers"]
                 if whole.removeprefix("/dev/") in [s["DeviceIdentifier"] for s in c.get("PhysicalStores", [])])
        roles = {v["Name"]: v.get("Roles", []) for v in c["Volumes"]}
        assert roles == {"xART": ["xART"], "iSCPreboot": ["Preboot"], "Hardware": ["Hardware"]}, f"unexpected roles: {roles}"
        subprocess.run(["fsck_apfs", "-n", "-l", "/dev/" + c["ContainerReference"]], check=True, stdout=subprocess.DEVNULL)
    finally:
        subprocess.run(["hdiutil", "detach", "-force", whole], check=False, stdout=subprocess.DEVNULL)

    # Wrap in GPT with Apple_APFS_ISC type GUID (69646961-6700-11AA-AA11-00306543ECAC)
    subprocess.run([sys.executable, "-I", str(unpack), "patch-apfs", str(raw), "--wrap-gpt-isc", str(out_gpt)], check=True)
    subprocess.run([sys.executable, "-I", str(unpack), "inspect-apfs", str(out_gpt)], check=True)
finally:
    shutil.rmtree(tmp, ignore_errors=True)
PY
}

# 3 & 4. Build unsealed BaseSystem variant (Path 1 full, Path 2 min, or Path 2 ui)
build_variant() {
  local variant=$1
  local target_mb=$CLONE_SIZE_MB
  if [ "$variant" = "min" ] || [ "$variant" = "ui" ]; then
    target_mb=$MIN_SIZE_MB
  fi
  need_macos "$variant"
  [ -n "$RAW_PREFIX" ] && [ -f "$RAW_PREFIX.img" ] && [ -f "$RAW_PREFIX.tc" ] || {
    echo "error: --input DIR or --raw-prefix PREFIX (with .img and .tc) required for mode '$variant'" >&2
    exit 2
  }
  local out_stem="basesystem-$variant"
  if [ -n "$OUT_NAME" ] && [ "$MODE" = "$variant" ]; then
    out_stem=$OUT_NAME
  fi
  echo "=== Building BaseSystem variant '$variant' (${target_mb} MiB bare APFS, ui_app=${UI_APP}, out=${out_stem}) ==="
  PYTHONDONTWRITEBYTECODE=1 python3 -I - "$UNPACK" "$MANIFEST" "$RAW_PREFIX" "$OUT_DIR/$out_stem" "$variant" "$target_mb" "$SOFT_METAL" "$UI_APP" "$HELLO_BIN" "$REPO_ROOT" <<'PY'
import hashlib, json, os, plistlib, shutil, subprocess, sys, tempfile
from pathlib import Path

unpack, manifest_path, raw_prefix, out_prefix, variant, size_mb, soft_metal, ui_app, hello_bin_arg, repo_root = (
    Path(sys.argv[1]), Path(sys.argv[2]), Path(sys.argv[3]), Path(sys.argv[4]),
    sys.argv[5], int(sys.argv[6]), sys.argv[7], sys.argv[8], sys.argv[9], Path(sys.argv[10])
)
manifest = json.loads(manifest_path.read_text())
raw_img = Path(str(raw_prefix) + ".img")
raw_tc = Path(str(raw_prefix) + ".tc")
out_img = Path(str(out_prefix) + ".img")
out_tc = Path(str(out_prefix) + ".tc")
is_compact = variant in ("min", "ui")

if is_compact:
    max_mb = manifest.get("min_max_size_mb", 1800)
    if size_mb > max_mb:
        sys.exit(f"error: {variant} variant size {size_mb} MiB exceeds budget {max_mb} MiB")

tmp = Path(tempfile.mkdtemp(prefix=f"y700-bs-{variant}-", dir=str(out_img.parent)))
src_mnt = tmp / "src"
dst_mnt = tmp / "dst"
src_mnt.mkdir()
dst_mnt.mkdir()
dst_dmg = tmp / "dst.dmg"

def detach_quiet(target):
    subprocess.run(["hdiutil", "detach", "-force", str(target)], check=False, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

try:
    hello_bin = None
    if variant == "ui" and ui_app == "hello":
        if hello_bin_arg:
            hello_bin = Path(hello_bin_arg).resolve()
        else:
            hello_builder = repo_root / "tests/hello/build.sh"
            if not hello_builder.is_file():
                sys.exit(
                    f"error: --ui-app hello requires {hello_builder} (not present in this tree) or --hello-bin PATH"
                )
            hello_stage = tmp / "hello-build"
            subprocess.run(["bash", str(hello_builder), str(hello_stage)], check=True)
            hello_bin = hello_stage / "y700hello"
        if not hello_bin.is_file():
            sys.exit(f"error: y700hello binary not found: {hello_bin}")

    # Create fresh unsealed bare APFS container (no GPT, NXSB at offset 32)
    subprocess.run([
        "hdiutil", "create", "-quiet", "-size", f"{size_mb}m",
        "-fs", "APFS", "-volname", "macOS Base System", "-layout", "NONE", "-type", "UDIF",
        "-o", str(dst_dmg)
    ], check=True)
    subprocess.run(["hdiutil", "attach", "-readonly", "-nobrowse", "-noverify", "-mountpoint", str(src_mnt), str(raw_img)],
                   check=True, stdout=subprocess.DEVNULL)
    subprocess.run(["hdiutil", "attach", "-nobrowse", "-noverify", "-mountpoint", str(dst_mnt), str(dst_dmg)],
                   check=True, stdout=subprocess.DEVNULL)
    try:
        entries = [
            p.name for p in sorted(src_mnt.iterdir())
            if p.name not in (".file", ".vol", ".resolve", ".nofollow")
        ]
        dslocal_rel = manifest.get("dslocal_default_path", "System/Library/Templates/Data/private/var/db/dslocal/nodes/Default")
        prune_paths = manifest.get("prune_paths", []) if is_compact else []

        def run_clone(excludes, targets):
            tar_args = ["bsdtar", "-C", str(src_mnt), "--format", "cpio", "--no-fflags", "--no-mac-metadata"]
            for ex in excludes:
                tar_args.extend(["--exclude", ex])
            tar_args.extend(["-cf", "-", *targets])
            p1 = subprocess.Popen(tar_args, stdout=subprocess.PIPE)
            p2 = subprocess.Popen(["ditto", "--hfsCompression", "--noqtn", "-x", "-", str(dst_mnt)], stdin=p1.stdout)
            assert p1.stdout is not None
            p1.stdout.close()
            rc2 = p2.wait()
            rc1 = p1.wait()
            if rc1 != 0 or rc2 != 0:
                sys.exit(f"clone pipeline failed: bsdtar={rc1} ditto={rc2}")

        if is_compact:
            # Pass 1: copy System/Library/dyld files into a staging directory outside "System/Library/dyld"
            # (AppleFSCompression skips paths containing "dyld" by default), compress each with decmpfs
            # type 8 (LZVN), then atomically rename into System/Library/dyld (~1455 MiB -> ~494 MiB).
            src_dyld = src_mnt / "System/Library/dyld"
            dst_dyld = dst_mnt / "System/Library/dyld"
            stage_dyld = dst_mnt / ".y700-stage-c"
            stage_dyld.mkdir(parents=True, exist_ok=True)
            dyld_pruned = {Path(p).name for p in prune_paths if p.startswith("System/Library/dyld/")}
            for item in sorted(src_dyld.iterdir()):
                if item.name in dyld_pruned:
                    continue
                dst_item = stage_dyld / item.name
                if item.is_symlink():
                    os.symlink(os.readlink(item), dst_item)
                elif item.is_file():
                    shutil.copyfile(item, dst_item)
                    if dst_item.lstat().st_size >= (1 << 20):
                        subprocess.run([sys.executable, "-I", str(unpack), "compress-apfs", str(dst_item), "--min-bytes", str(1 << 20)], check=True)
                    os.chmod(dst_item, item.lstat().st_mode & 0o7777)
            dst_dyld.parent.mkdir(parents=True, exist_ok=True)
            stage_dyld.rename(dst_dyld)
            os.chmod(dst_dyld, src_dyld.stat().st_mode & 0o7777)
            df_p1 = subprocess.check_output(["df", "-h", str(dst_mnt)], text=True).splitlines()[-1]
            print(f"  after pass 1 (dyld LZVN): {df_p1}")

            # Pass 2: clone remaining BaseSystem excluding dyld, prune_paths, and 0600 dslocal interior
            excludes = [
                "System/Library/dyld",
                "System/Library/dyld/*",
                f"{dslocal_rel}/*",
            ]
            for p in prune_paths:
                excludes.append(p)
                excludes.append(f"{p}/*")
            run_clone(excludes, entries)
            # Re-compress any remaining uncompressed >= 1 MiB files (ditto skips >~20 MiB files)
            subprocess.run([sys.executable, "-I", str(unpack), "compress-apfs", str(dst_mnt), "--min-bytes", str(1 << 20)], check=True)
            print(f"  pruned {len(prune_paths)} path(s) for min variant")
        else:
            run_clone([f"{dslocal_rel}/*"], entries)

        # Restore full 0600 dslocal/nodes/Default subtree (5 subdirs + 303 plists) directly from sealed raw_img
        dslocal_dst = dst_mnt / dslocal_rel
        subprocess.run([
            sys.executable, "-I", str(unpack), "extract-apfs-tree",
            str(raw_img), dslocal_rel, str(dslocal_dst),
        ], check=True)
        df_line = subprocess.check_output(["df", "-h", str(dst_mnt)], text=True).splitlines()[-1]
        print(f"  cloned usage: {df_line}")

        # Defense-in-depth: remove destructive disk-erase utilities
        for rel in manifest["remove_binaries"]:
            p = dst_mnt / rel
            if p.exists() or p.is_symlink():
                p.unlink()
                print(f"  removed destructive binary: /{rel}")

        # Stage NativeSoftMetal.bundle into Templates/Data/Library/GPUBundles
        # (ditto in rc.temporaryDataVolume.sh copies it to /System/Volumes/Data/Library/GPUBundles = /Library/GPUBundles)
        if soft_metal:
            bundle = Path(soft_metal).resolve()
            gpu_dir = dst_mnt / "System/Library/Templates/Data/Library/GPUBundles"
            gpu_dir.mkdir(parents=True, exist_ok=True)
            dst_bundle = gpu_dir / bundle.name
            shutil.rmtree(dst_bundle, ignore_errors=True)
            shutil.copytree(bundle, dst_bundle, symlinks=True)
            for p in [gpu_dir, dst_bundle, *dst_bundle.rglob("*")]:
                if not p.is_symlink():
                    os.chmod(p, 0o755 if p.is_dir() or os.access(p, os.X_OK) else 0o644)
            subprocess.run(["xattr", "-cr", str(dst_bundle)], check=False)
            print(f"  staged {bundle.name} -> /System/Library/Templates/Data/Library/GPUBundles/{bundle.name}")

        if hello_bin is not None:
            usr_local_bin = dst_mnt / "usr/local/bin"
            usr_local_bin.mkdir(parents=True, exist_ok=True)
            dst_hello = usr_local_bin / "y700hello"
            shutil.copyfile(hello_bin, dst_hello)
            os.chmod(usr_local_bin.parent, 0o755)
            os.chmod(usr_local_bin, 0o755)
            os.chmod(dst_hello, 0o755)
            subprocess.run(["xattr", "-c", str(dst_hello)], check=False)
            print(f"  staged {hello_bin.name} -> /usr/local/bin/y700hello")

        if is_compact:
            # 1. Wrap /sbin/mount -> /sbin/mount.real so mount -P 1/2 succeeds on bare rd=md0
            mnt_bin = dst_mnt / "sbin/mount"
            mnt_real = dst_mnt / "sbin/mount.real"
            mnt_bin.rename(mnt_real)
            mnt_bin.write_text(manifest["mount_wrapper"])
            os.chmod(mnt_bin, 0o755)
            subprocess.run(["xattr", "-c", str(mnt_bin)], check=False)

            # 2. Replace /usr/libexec/rc.temporaryDataVolume.sh with minimal tmpfs setup
            rc_data = dst_mnt / "usr/libexec/rc.temporaryDataVolume.sh"
            if rc_data.exists():
                os.chmod(rc_data, 0o755)
            rc_data.write_text(manifest["minimal_data_script"])
            os.chmod(rc_data, 0o755)
            subprocess.run(["xattr", "-c", str(rc_data)], check=False)

            # 3. Prune noisy/unused LaunchDaemons directly from BOTH /System/Library/LaunchDaemons
            #    AND /System/Library/xpc/launchd.plist (so DisableAllowed=false daemons like
            #    softwareupdated and LaunchEvents crash-loopers like appleh16camerad /
            #    mobileactivationd never spawn at all).
            keep_plists = set(manifest["keep_launchd_plists"])
            ui_cfg = manifest.get("ui_apps", {}).get(ui_app, {}) if variant == "ui" else {}
            keep_plists.update(ui_cfg.get("extra_keep_plists", []))
            keep_plists.difference_update(ui_cfg.get("drop_keep_plists", []))

            ld_dir = dst_mnt / "System/Library/LaunchDaemons"
            removed_ld = 0
            for pl_file in sorted(ld_dir.glob("*.plist")):
                if pl_file.name not in keep_plists:
                    pl_file.unlink()
                    removed_ld += 1

            # Inject UI launcher plist (for --mode ui) or tweak recoveryosd not to reboot on failure
            injected_name = ui_cfg.get("inject_plist_name")
            injected_dict = ui_cfg.get("inject_plist")
            if injected_name and injected_dict:
                inj_path = ld_dir / injected_name
                inj_path.write_bytes(plistlib.dumps(injected_dict, fmt=plistlib.FMT_XML))
                os.chmod(inj_path, 0o644)
                subprocess.run(["xattr", "-c", str(inj_path)], check=False)
                keep_plists.add(injected_name)
                print(f"  injected UI LaunchDaemon: /System/Library/LaunchDaemons/{injected_name} -> {injected_dict['ProgramArguments']}")
            elif variant == "ui" and ui_app == "recoveryosd":
                ros_path = ld_dir / "com.apple.recoveryosd.plist"
                if ros_path.exists():
                    ros_d = plistlib.loads(ros_path.read_bytes())
                    env = dict(ros_d.get("EnvironmentVariables", {}))
                    env["ROS_SLEEP_ON_FAILURE_KEY"] = "1"
                    ros_d["EnvironmentVariables"] = env
                    ros_path.write_bytes(plistlib.dumps(ros_d, fmt=plistlib.FMT_XML))
                    os.chmod(ros_path, 0o644)

            # Sync /System/Library/xpc/launchd.plist["LaunchDaemons"] cache to match disk
            xpc_lp = dst_mnt / "System/Library/xpc/launchd.plist"
            removed_cache = 0
            if xpc_lp.exists():
                os.chmod(xpc_lp, 0o644)
                xpc_d = plistlib.loads(xpc_lp.read_bytes())
                cache_ld = xpc_d.get("LaunchDaemons", {})
                new_cache_ld = {}
                for k, v in cache_ld.items():
                    if k.startswith("/System/Library/LaunchDaemons/"):
                        fname = Path(k).name
                        if fname in keep_plists:
                            if variant == "ui" and ui_app == "recoveryosd" and fname == "com.apple.recoveryosd.plist" and isinstance(v, dict):
                                v = dict(v)
                                env = dict(v.get("EnvironmentVariables", {}))
                                env["ROS_SLEEP_ON_FAILURE_KEY"] = "1"
                                v["EnvironmentVariables"] = env
                            new_cache_ld[k] = v
                        else:
                            removed_cache += 1
                    else:
                        new_cache_ld[k] = v
                if injected_name and injected_dict:
                    new_cache_ld[f"/System/Library/LaunchDaemons/{injected_name}"] = injected_dict
                xpc_d["LaunchDaemons"] = new_cache_ld
                xpc_lp.write_bytes(plistlib.dumps(xpc_d, fmt=plistlib.FMT_BINARY))
                os.chmod(xpc_lp, 0o644)
                subprocess.run(["xattr", "-c", str(xpc_lp)], check=False)

            # 4. Also keep launchd disabled.plist as belt-and-suspenders (except recoveryosd when --ui-app recoveryosd)
            dis_path = dst_mnt / "System/Library/Templates/Data/private/var/db/com.apple.xpc.launchd/disabled.plist"
            dis_path.parent.mkdir(parents=True, exist_ok=True)
            dis_labels = [
                lbl for lbl in manifest["disabled_daemons"]
                if not (variant == "ui" and ui_app == "recoveryosd" and lbl == "com.apple.recoveryosd")
            ]
            for extra_dis in ui_cfg.get("extra_disabled_daemons", []):
                if extra_dis not in dis_labels:
                    dis_labels.append(extra_dis)
            dis_dict = {lbl: True for lbl in dis_labels}
            dis_path.write_bytes(plistlib.dumps(dis_dict, fmt=plistlib.FMT_BINARY))
            os.chmod(dis_path, 0o644)
            subprocess.run(["xattr", "-c", str(dis_path)], check=False)
            print(f"  pruned LaunchDaemons: removed {removed_ld} plist(s) from disk & {removed_cache} from xpc/launchd.plist (kept {len(keep_plists)})")
            print(f"  installed {variant} shortcut: /sbin/mount wrapper, minimal rc.temporaryDataVolume.sh, {len(dis_dict)} disabled entries")

            # 5. Optional pre-seeded preference plists for the chosen UI app (e.g., reduceTransparency for langchooser)
            for rel_pref, pref_dict in ui_cfg.get("seed_preferences", {}).items():
                pref_path = dst_mnt / rel_pref
                pref_path.parent.mkdir(parents=True, exist_ok=True)
                pref_path.write_bytes(plistlib.dumps(pref_dict, fmt=plistlib.FMT_BINARY))
                os.chmod(pref_path, 0o644)
                subprocess.run(["xattr", "-c", str(pref_path)], check=False)
                print(f"  seeded preference plist: /{rel_pref} -> {pref_dict}")

        # Clean macOS host metadata folders before unmount
        for junk in (".fseventsd", ".Spotlight-V100", ".Trashes", ".TemporaryItems"):
            jp = dst_mnt / junk
            if jp.exists():
                shutil.rmtree(jp, ignore_errors=True)
    finally:
        detach_quiet(dst_mnt)
        detach_quiet(src_mnt)

    # Set APFS System role (0x0001) and normalize every inode owner to 0:0 (root:wheel)
    subprocess.run([
        sys.executable, "-I", str(unpack), "patch-apfs", str(dst_dmg),
        "--role", "macOS Base System=0x0001",
        "--root-owner",
    ], check=True)

    # Verify resulting APFS container with Apple's fsck_apfs
    att = plistlib.loads(subprocess.check_output([
        "hdiutil", "attach", "-imagekey", "diskimage-class=CRawDiskImage",
        "-nomount", "-nobrowse", "-plist", str(dst_dmg)
    ]))
    whole = min([e["dev-entry"] for e in att["system-entities"]], key=len)
    try:
        apfs_list = plistlib.loads(subprocess.check_output(["diskutil", "apfs", "list", "-plist"]))
        c = next(c for c in apfs_list["Containers"]
                 if whole.removeprefix("/dev/") in [s["DeviceIdentifier"] for s in c.get("PhysicalStores", [])])
        subprocess.run(["fsck_apfs", "-n", "-l", "/dev/" + c["ContainerReference"]], check=True, stdout=subprocess.DEVNULL)
    finally:
        detach_quiet(whole)

    # Verify dslocal/nodes/Default completeness, original 0600 mode, and 0:0 owners offline
    subprocess.run([
        sys.executable, "-I", str(unpack), "count-apfs-tree", str(dst_dmg), dslocal_rel,
        "--expect-files", str(manifest.get("dslocal_expect_files", 303)),
        "--expect-dirs", str(manifest.get("dslocal_expect_dirs", 5)),
        "--expect-mode", str(manifest.get("dslocal_expect_mode", "0600")),
        "--expect-root-owner",
    ], check=True)

    shutil.move(str(dst_dmg), str(out_img))
    if is_compact:
        max_bytes = manifest.get("min_max_size_mb", 1800) * 1024 * 1024
        actual = out_img.stat().st_size
        if actual > max_bytes:
            sys.exit(f"error: {out_img} size {actual} exceeds {max_bytes} bytes")
    tc_inputs = []
    if soft_metal:
        tc_inputs.append(soft_metal)
    if hello_bin is not None:
        tc_inputs.append(str(hello_bin))
    if tc_inputs:
        subprocess.run([sys.executable, "-I", str(unpack), "trustcache", str(raw_tc), str(out_tc), *tc_inputs], check=True)
        subprocess.run([sys.executable, "-I", str(unpack), "verify-tc", str(out_tc), *tc_inputs], check=True)
    else:
        shutil.copyfile(raw_tc, out_tc)

    h = hashlib.sha256()
    with out_img.open("rb") as f:
        while chunk := f.read(4 << 20):
            h.update(chunk)
    print(f"ok: {out_img} ({out_img.stat().st_size} bytes, sha256={h.hexdigest()})")
    print(f"ok: {out_tc} ({out_tc.stat().st_size} bytes)")
    subprocess.run([sys.executable, "-I", str(unpack), "inspect-apfs", str(out_img)], check=True)
finally:
    detach_quiet(dst_mnt)
    detach_quiet(src_mnt)
    shutil.rmtree(tmp, ignore_errors=True)
PY
}

if [ "$MODE" = "all" ] || [ "$MODE" = "aux" ]; then
  build_aux
fi
if [ "$MODE" = "all" ] || [ "$MODE" = "full" ]; then
  build_variant full
fi
if [ "$MODE" = "all" ] || [ "$MODE" = "min" ]; then
  build_variant min
fi
if [ "$MODE" = "all" ] || [ "$MODE" = "ui" ]; then
  build_variant ui
fi
echo "done: basesystem build ($MODE) finished in $OUT_DIR"
