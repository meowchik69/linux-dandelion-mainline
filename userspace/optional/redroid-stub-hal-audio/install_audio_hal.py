#!/usr/bin/env python3
"""
Reversible installer/uninstaller for the dandelion (Redmi 9A) Android 13 ALSA audio HAL.

Assumes the phone is ALREADY booted into recovery (REC) when operating on a device
via adb. This script NEVER runs reboot, fastboot, or automatic service restarts on
the phone, and NEVER uses `awk` on the target (REC awk is broken due to missing libc).
Unstage/umount is strict and verified against /proc/mounts.

Modes:
  (default)      Install to /dev/block/mmcblk0p41 via `adb` (optionally `-s <serial>`) from REC.
  --uninstall    Restore .t216-orig backups, remove redroid HAL + audio perms rc.
  --dry-run      Print every adb / shell command that WOULD run. Executes no adb.
  --local-root   Offline rehearsal directly against a local directory tree (no adb).
"""
from __future__ import annotations

import argparse
import hashlib
import os
from pathlib import Path
import shlex
import subprocess
import sys

VENDOR_BLOCK_DEV = "/dev/block/mmcblk0p41"
MOUNT_POINT = "/tmp/t216_vendor_mnt"
BACKUP_SUFFIX = ".t216-orig"

PAYLOAD_NAMES = [
    "audio.primary.default.so",
    "audio.primary.redroid.so",
    "primary_audio_policy_configuration.xml",
    "audio-perms.rc",
]
STAGE_PREFIX = "/tmp/t216_payload_"


def parse_args() -> argparse.Namespace:
    here = Path(__file__).resolve().parent
    ap = argparse.ArgumentParser(
        description="Reversible install/uninstall of dandelion 32-bit ALSA audio HAL (REC mode).",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog=(
            "Examples:\n"
            "  python3 install_audio_hal.py --src-dir .\n"
            "  python3 install_audio_hal.py --adb /path/to/adb --serial <SN>\n"
            "  python3 install_audio_hal.py --uninstall --serial <SN>\n"
            "  python3 install_audio_hal.py --dry-run --serial <SN>\n"
            "  python3 install_audio_hal.py --local-root /tmp/fake_vendor_root\n"
        ),
    )
    ap.add_argument("--src-dir", default=str(here),
                    help="HAL source directory holding policy XML and .rc (and default out/ or build lookup; default: script dir)")
    ap.add_argument("--payload-dir", default="",
                    help="Directory holding built audio.primary.default.so / audio.primary.redroid.so (default: <src-dir>/out if present, else <src-dir>)")
    ap.add_argument("--adb", default=os.environ.get("ADB", "adb"), help="Path to adb executable (default: adb from PATH or $ADB)")
    ap.add_argument("--serial", default=os.environ.get("ANDROID_SERIAL", ""), help="ADB device serial (-s), or $ANDROID_SERIAL")
    ap.add_argument("--uninstall", action="store_true", help="Restore original stub/policy and remove added files")
    ap.add_argument("--dry-run", action="store_true", help="Print planned commands only; never invoke adb")
    ap.add_argument("--local-root", default="", help="Offline local directory acting as partition mountpoint (no adb)")
    ap.add_argument("--force-non-stub", action="store_true",
                    help="Override safety refusal when existing audio.primary.default.so is larger than an AOSP stub (>=32768 B). NEVER use on LineageOS!")
    return ap.parse_args()


STUB_MAX_BYTES = 32768  # AOSP stub .so is ~8-12 KB (e.g. 8016/11408 B); real HALs are much larger.


def local_check_stub_guard(base: Path, force_non_stub: bool, log: list[str]) -> None:
    """Refuse overwriting a non-stub HAL (e.g. LineageOS audio HAL) unless explicitly forced."""
    candidates = []
    # If a prior backup of our install exists, inspect the backup (that's the original HAL).
    bak = base / "lib" / "hw" / ("audio.primary.default.so" + BACKUP_SUFFIX)
    so_def = base / "lib" / "hw" / "audio.primary.default.so"
    if bak.exists():
        candidates.append(bak)
    elif so_def.exists():
        candidates.append(so_def)
    for other in sorted((base / "lib" / "hw").glob("audio.primary.*.so")) if (base / "lib" / "hw").is_dir() else []:
        if other.name not in ("audio.primary.default.so", "audio.primary.redroid.so") and other.suffix == ".so":
            candidates.append(other)
    for p in candidates:
        try:
            sz = p.stat().st_size
        except OSError:
            continue
        if sz >= STUB_MAX_BYTES and not force_non_stub:
            raise RuntimeError(
                f"REFUSING to overwrite non-stub audio HAL '{p.name}' ({sz} bytes >= {STUB_MAX_BYTES} B). "
                "This HAL is ONLY for Redroid/stub-vendor environments whose audio.primary.*.so are tiny AOSP stubs "
                "(~8016/11408 B) and which have NO LineageOS audio HAL. "
                "LineageOS already ships its own audio HAL + UCM2 — use configs/ucm2/ instead. "
                "Pass --force-non-stub only if you really know what you are doing."
            )
        log.append(f"STUB_GUARD_OK {p.name} ({sz} bytes)")


def sha256_bytes(b: bytes) -> str:
    return hashlib.sha256(b).hexdigest()


def resolve_payload_files(src_dir: Path, explicit_payload_dir: str) -> dict[str, Path]:
    so_dirs = []
    if explicit_payload_dir:
        so_dirs.append(Path(explicit_payload_dir))
    else:
        so_dirs.extend([src_dir / "out", src_dir])

    def find_one(name: str, candidates: list[Path]) -> Path:
        for d in candidates:
            p = d / name
            if p.is_file():
                return p
        searched = ", ".join(str(d) for d in candidates)
        raise FileNotFoundError(f"Missing payload file {name} in: {searched} (run build_hal.sh first)")

    result = {
        "audio.primary.default.so": find_one("audio.primary.default.so", so_dirs),
        "audio.primary.redroid.so": find_one("audio.primary.redroid.so", so_dirs),
        "primary_audio_policy_configuration.xml": find_one(
            "primary_audio_policy_configuration.xml", so_dirs + [src_dir]
        ),
        "audio-perms.rc": find_one("audio-perms.rc", so_dirs + [src_dir]),
    }
    return result


def load_payloads(files: dict[str, Path]) -> dict[str, bytes]:
    payloads = {}
    for name in PAYLOAD_NAMES:
        p = files[name]
        data = p.read_bytes()
        if not data:
            raise ValueError(f"Payload file is empty: {p}")
        payloads[name] = data
    for so_name in ("audio.primary.default.so", "audio.primary.redroid.so"):
        if not payloads[so_name].startswith(b"\x7fELF"):
            raise ValueError(f"{so_name} is not an ELF file")
    if payloads["audio.primary.redroid.so"] != payloads["audio.primary.default.so"]:
        print("NOTE: audio.primary.redroid.so differs from audio.primary.default.so; deploying both as provided.")
    return payloads


def sh_quote(s: str) -> str:
    return shlex.quote(s)


def mount_check_cmd(mnt: str = MOUNT_POINT) -> str:
    # POSIX grep -F only; NEVER awk on REC. Quote pattern for fixed string mountpoint field.
    pat = f" {mnt} "
    return f"grep -qF {sh_quote(pat)} /proc/mounts"


class DeviceRunner:
    def __init__(self, adb: str, serial: str, dry_run: bool):
        self.adb = adb
        self.serial = serial
        self.dry_run = dry_run
        self.log_lines: list[str] = []

    def base_cmd(self) -> list[str]:
        cmd = [self.adb]
        if self.serial:
            cmd += ["-s", self.serial]
        return cmd

    def run_adb(self, args: list[str], input_text: str | None = None, check: bool = True) -> subprocess.CompletedProcess | None:
        cmd = self.base_cmd() + args
        printable = " ".join(shlex.quote(c) for c in cmd)
        if self.dry_run:
            line = f"[DRY-RUN] {printable}"
            print(line)
            self.log_lines.append(line)
            if input_text:
                body = input_text.rstrip("\n")
                preview = body if len(body) <= 4000 else body[:4000] + "\n... (truncated)"
                indented = "\n".join("    | " + ln for ln in preview.splitlines())
                print("    stdin shell script:\n" + indented)
            return None

        raw_in = input_text.encode("utf-8") if input_text is not None else None
        pr = subprocess.run(cmd, input=raw_in, capture_output=True)
        p = subprocess.CompletedProcess(
            cmd, pr.returncode,
            pr.stdout.decode("utf-8", "replace"),
            pr.stderr.decode("utf-8", "replace"),
        )
        tag = f"rc={p.returncode} {printable}"
        if p.stdout.strip():
            tag += f"\n  stdout: {p.stdout.strip()}"
        if p.stderr.strip():
            tag += f"\n  stderr: {p.stderr.strip()}"
        print(tag)
        self.log_lines.append(tag)
        if check and p.returncode != 0:
            raise RuntimeError(f"adb command failed (rc={p.returncode}): {printable}\n{p.stderr}\n{p.stdout}")
        return p

    def shell_script(self, script: str, check: bool = True):
        return self.run_adb(["shell"], input_text=script + "\n", check=check)

    def push(self, local_path: Path, remote_path: str):
        self.run_adb(["push", str(local_path), remote_path])


UMOUNT_VERIFY_SCRIPT = f"""
sync
RC=0
umount {sh_quote(MOUNT_POINT)} || RC=$?
if [ "$RC" -ne 0 ]; then
    sync
    umount {sh_quote(MOUNT_POINT)} || RC=$?
fi
if {mount_check_cmd()}; then
    echo "T216_UMOUNT_STILL_MOUNTED"
    exit 20
fi
if [ "$RC" -ne 0 ]; then
    echo "T216_UMOUNT_FAILED rc=$RC"
    exit 21
fi
rmdir {sh_quote(MOUNT_POINT)} 2>/dev/null || true
echo "T216_UMOUNT_VERIFIED_CLEAN"
"""


def build_remote_mount_and_probe_script() -> str:
    return f"""
set -e
if {mount_check_cmd()}; then
    echo "T216_ALREADY_MOUNTED_AT_TARGET"
    exit 30
fi
if grep -F {sh_quote(VENDOR_BLOCK_DEV)} /proc/mounts >/dev/null 2>&1; then
    echo "T216_BLOCK_DEV_ALREADY_MOUNTED_ELSEWHERE"
    exit 31
fi
mkdir -p {sh_quote(MOUNT_POINT)}
mount -t ext4 -o rw {sh_quote(VENDOR_BLOCK_DEV)} {sh_quote(MOUNT_POINT)}
if ! {mount_check_cmd()}; then
    echo "T216_MOUNT_NOT_IN_PROC_MOUNTS"
    exit 32
fi
MNT={sh_quote(MOUNT_POINT)}
if [ -f "$MNT/lib/hw/audio.primary.default.so" ]; then
    RELBASE="."
elif [ -f "$MNT/vendor/lib/hw/audio.primary.default.so" ]; then
    RELBASE="vendor"
else
    echo "T216_LAYOUT_NOT_FOUND"
    exit 33
fi
echo "T216_RELBASE=$RELBASE"
if [ -f "$MNT/etc/primary_audio_policy_configuration.xml" ] || [ -f "$MNT/vendor/etc/primary_audio_policy_configuration.xml" ]; then
    echo "T216_POLICY_EXISTS=1"
else
    echo "T216_POLICY_EXISTS=0"
fi
"""


def remote_common_header(relbase: str) -> str:
    return f"""
MNT={sh_quote(MOUNT_POINT)}
if [ {sh_quote(relbase)} = "." ]; then
    BASE="$MNT"
else
    BASE="$MNT/{relbase}"
fi

backup_if_absent() {{
    src="$1"
    dst="$2"
    if [ -e "$src" ] && [ ! -e "$dst" ]; then
        tmp="$(dirname "$dst")/.t216_bak_tmp"
        cp "$src" "$tmp"
        chown 0:0 "$tmp" || true
        chmod 0644 "$tmp"
        mv -f "$tmp" "$dst"
        echo "BACKED_UP $(basename "$src") -> $(basename "$dst")"
    else
        echo "BACKUP_SKIP_OR_MISSING $(basename "$src")"
    fi
}}

atomic_from_file() {{
    src="$1"
    dst="$2"
    mkdir -p "$(dirname "$dst")"
    tmp="$(dirname "$dst")/.t216_install_tmp"
    cp "$src" "$tmp"
    chown 0:0 "$tmp" || true
    chmod 0644 "$tmp"
    mv -f "$tmp" "$dst"
    echo "ATOMIC_WROTE $(basename "$dst")"
}}

atomic_from_backup() {{
    bak="$1"
    dst="$2"
    tmp="$(dirname "$dst")/.t216_restore_tmp"
    cp "$bak" "$tmp"
    chown 0:0 "$tmp" || true
    chmod 0644 "$tmp"
    mv -f "$tmp" "$dst"
    echo "ATOMIC_RESTORED $(basename "$dst")"
}}
"""


def build_install_remote_script(relbase: str, force_non_stub: bool = False) -> str:
    stage = {name: STAGE_PREFIX + name for name in PAYLOAD_NAMES}
    lines = ["set -e", remote_common_header(relbase)]
    if force_non_stub:
        lines.append('echo "WARNING: --force-non-stub given; skipping non-stub HAL overwrite guard"')
    else:
        lines.append('if [ -f "$BASE/lib/hw/audio.primary.default.so.t216-orig" ]; then SZ=$(wc -c < "$BASE/lib/hw/audio.primary.default.so.t216-orig"); else SZ=$(wc -c < "$BASE/lib/hw/audio.primary.default.so" 2>/dev/null || echo 0); fi')
        lines.append(f'if [ "$SZ" -ge {STUB_MAX_BYTES} ]; then echo "T216_NON_STUB_HAL_ABORT size=$SZ — refusing to overwrite LineageOS/real HAL (use configs/ucm2/)"; exit 9; fi')
    lines.append(f'for so in "$BASE/lib/hw"/audio.primary.*.so; do [ -e "$so" ] || continue; case "$so" in *.t216-orig|*audio.primary.default.so|*audio.primary.redroid.so) continue;; esac; SZ=$(wc -c < "$so"); if [ "$SZ" -ge {STUB_MAX_BYTES} ]; then echo "T216_NON_STUB_OTHER_HAL_ABORT $so size=$SZ — LineageOS/non-stub audio HAL present"; exit 9; fi; done')
    lines.append(f'backup_if_absent "$BASE/lib/hw/audio.primary.default.so" "$BASE/lib/hw/audio.primary.default.so{BACKUP_SUFFIX}"')
    lines.append(f'backup_if_absent "$BASE/etc/primary_audio_policy_configuration.xml" "$BASE/etc/primary_audio_policy_configuration.xml{BACKUP_SUFFIX}"')
    lines.append(f'atomic_from_file {sh_quote(stage["audio.primary.default.so"])} "$BASE/lib/hw/audio.primary.default.so"')
    lines.append(f'atomic_from_file {sh_quote(stage["audio.primary.redroid.so"])} "$BASE/lib/hw/audio.primary.redroid.so"')
    lines.append(f'atomic_from_file {sh_quote(stage["primary_audio_policy_configuration.xml"])} "$BASE/etc/primary_audio_policy_configuration.xml"')
    lines.append(f'atomic_from_file {sh_quote(stage["audio-perms.rc"])} "$BASE/etc/init/audio-perms.rc"')
    lines.append(f'rm -f {sh_quote(stage["audio.primary.default.so"])} {sh_quote(stage["audio.primary.redroid.so"])} {sh_quote(stage["primary_audio_policy_configuration.xml"])} {sh_quote(stage["audio-perms.rc"])}')
    lines.append("echo T216_INSTALL_FILES_DONE")
    return "\n".join(lines) + "\n" + UMOUNT_VERIFY_SCRIPT


def build_uninstall_remote_script(relbase: str) -> str:
    stage = {name: STAGE_PREFIX + name for name in PAYLOAD_NAMES}
    lines = ["set -e", remote_common_header(relbase)]
    # audio.primary.default.so
    lines.append(
        f'if [ -e "$BASE/lib/hw/audio.primary.default.so{BACKUP_SUFFIX}" ]; then '
        f'atomic_from_backup "$BASE/lib/hw/audio.primary.default.so{BACKUP_SUFFIX}" "$BASE/lib/hw/audio.primary.default.so"; '
        f'else echo "WARN: default .t216-orig backup missing; leaving audio.primary.default.so untouched"; fi'
    )
    # audio.primary.redroid.so
    lines.append(
        f'rm -f "$BASE/lib/hw/audio.primary.redroid.so" "$BASE/lib/hw/audio.primary.redroid.so{BACKUP_SUFFIX}"; echo "REMOVED audio.primary.redroid.so"'
    )
    # primary_audio_policy_configuration.xml
    lines.append(
        f'if [ -e "$BASE/etc/primary_audio_policy_configuration.xml{BACKUP_SUFFIX}" ]; then '
        f'atomic_from_backup "$BASE/etc/primary_audio_policy_configuration.xml{BACKUP_SUFFIX}" "$BASE/etc/primary_audio_policy_configuration.xml"; '
        f'else echo "WARN: policy .t216-orig backup missing; leaving policy xml untouched"; fi'
    )
    # .rc
    lines.append('rm -f "$BASE/etc/init/audio-perms.rc"; echo "REMOVED audio-perms.rc"')
    # Also ensure no leftover staging files from any interrupted run
    for sp in stage.values():
        lines.append(f"rm -f {sh_quote(sp)}")
    lines.append("echo T216_UNINSTALL_FILES_DONE")
    return "\n".join(lines) + "\n" + UMOUNT_VERIFY_SCRIPT


def parse_relbase(stdout: str) -> tuple[str | None, list[str]]:
    relbase = None
    notes = []
    for ln in stdout.splitlines():
        ln = ln.strip()
        if ln.startswith("T216_RELBASE="):
            relbase = ln.split("=", 1)[1].strip()
        elif ln.startswith("T216_"):
            notes.append(ln)
    return relbase, notes


def run_device_mode(args, payloads: dict[str, bytes], payload_files: dict[str, Path]) -> int:
    dr = DeviceRunner(args.adb, args.serial, args.dry_run)

    if args.dry_run:
        print("=== DRY RUN (no adb will be invoked) ===")
        dr.run_adb(["get-state"])
        dr.run_adb(["shell"], input_text="test -e /dev/block/mmcblk0p41 && echo T216_BLOCK_OK\n", check=False)
        for name in PAYLOAD_NAMES:
            dr.push(payload_files[name], STAGE_PREFIX + name)
        dr.shell_script(
            "set -e\n"
            "for f in audio.primary.default.so audio.primary.redroid.so primary_audio_policy_configuration.xml audio-perms.rc; do\n"
            f"    wc -c < {STAGE_PREFIX}$f >/dev/null\n"
            "done\n"
            "echo T216_STAGE_SIZE_CHECK\n"
        )
        dr.shell_script(build_remote_mount_and_probe_script(), check=False)
        if args.uninstall:
            script = build_uninstall_remote_script("RELBASE_PLACEHOLDER")
        else:
            script = build_install_remote_script("RELBASE_PLACEHOLDER", args.force_non_stub)
        # Show script with resolved mount-relative base ".", plus note that host parses T216_RELBASE at runtime.
        script = script.replace('RELBASE_PLACEHOLDER', '.')
        dr.shell_script(script, check=False)
        print("\n=== DRY RUN COMPLETE (nothing executed on phone) ===")
        print("Note: in real mode script parses T216_RELBASE ('.' or 'vendor') from the mount probe, then runs")
        print("backup-if-absent -> atomic write/restore -> sync -> strict umount -> /proc/mounts grep verification.")
        return 0

    # Real device mode (NEVER run during our build agent session)
    st = dr.run_adb(["get-state"], check=False)
    if st is None or st.stdout.strip() not in ("device", "recovery"):
        raise RuntimeError(f"Device not in REC state (get-state={st.stdout.strip() if st else 'n/a'}). Boot to REC first.")

    blk = dr.shell_script("if test -e /dev/block/mmcblk0p41; then echo T216_BLOCK_OK; fi", check=False)
    if not blk or "T216_BLOCK_OK" not in blk.stdout:
        raise RuntimeError("/dev/block/mmcblk0p41 not present on device; refusing to guess vendor block device.")

    # Push payloads to REC /tmp tmpfs before mounting
    for name in PAYLOAD_NAMES:
        dr.push(payload_files[name], STAGE_PREFIX + name)

    # Check staged sizes with wc -c (no awk)
    stage_check = (
        "set -e\n"
        "for f in audio.primary.default.so audio.primary.redroid.so primary_audio_policy_configuration.xml audio-perms.rc; do\n"
        f"    s=$(wc -c < {STAGE_PREFIX}$f)\n"
        "    echo \"STAGED_SIZE $f $s\"\n"
        "done\n"
    )
    sz_res = dr.shell_script(stage_check)
    staged_sizes = {}
    for ln in sz_res.stdout.splitlines():
        if ln.startswith("STAGED_SIZE "):
            _, fn, sz = ln.split()
            staged_sizes[fn] = int(sz)
    for name in PAYLOAD_NAMES:
        local_sz = len(payloads[name])
        if staged_sizes.get(name) != local_sz:
            raise RuntimeError(f"Staged size mismatch for {name}: device={staged_sizes.get(name)} local={local_sz}")

    relbase = "."
    mounted = False
    try:
        mres = dr.shell_script(build_remote_mount_and_probe_script())
        relbase, notes = parse_relbase(mres.stdout)
        mounted = True
        if not relbase:
            raise RuntimeError(f"Could not determine vendor base inside mountpoint: {notes}")

        script = build_uninstall_remote_script(relbase) if args.uninstall else build_install_remote_script(relbase, args.force_non_stub)
        res = dr.shell_script(script)
        done_marker = "T216_UNINSTALL_FILES_DONE" if args.uninstall else "T216_INSTALL_FILES_DONE"
        if done_marker in res.stdout and "T216_UMOUNT_VERIFIED_CLEAN" in res.stdout:
            mounted = False  # script's umount verification succeeded
        else:
            raise RuntimeError(f"Install/uninstall or strict unmount was not verified clean:\n{res.stdout}")
    except Exception as exc:
        if mounted:
            print(f"\nERROR during operation: {exc}\nAttempting best-effort strict umount verification...", file=sys.stderr)
            ures = dr.shell_script(UMOUNT_VERIFY_SCRIPT, check=False)
            if ures and "T216_UMOUNT_VERIFIED_CLEAN" in ures.stdout:
                print("Best-effort umount VERIFIED clean (mountpoint not in /proc/mounts).", file=sys.stderr)
            else:
                print("WARNING: COULD NOT VERIFY UMOUNT — please manually run `umount /tmp/t216_vendor_mnt` in REC!", file=sys.stderr)
        raise

    action = "UNINSTALLED (restored original stub)" if args.uninstall else "INSTALLED ALSA audio HAL"
    print(f"\n=== {action} SUCCESSFULLY; vendor partition unmounted & verified ===")
    print("Notes:")
    print(" - Original backups (*.t216-orig) are kept on vendor so uninstall remains repeatable.")
    print(" - Script did NOT reboot phone and did NOT restart Android services (run in REC).")
    print(" - Boot Android to apply changes (init parses vendor/etc/init/audio-perms.rc at boot,")
    print("   and audio.primary.redroid.so / audio.primary.default.so are loaded when vendor.audio-hal starts).")
    return 0


def local_backup_if_absent(src: Path, dst: Path, log: list[str]):
    if src.exists() and not dst.exists():
        tmp = dst.parent / (".t216_bak_tmp_" + dst.name)
        tmp.write_bytes(src.read_bytes())
        os.replace(tmp, dst)
        log.append(f"BACKED_UP {src.name} -> {dst.name}")


def local_atomic_write(src_bytes: bytes, dst: Path, log: list[str], label: str):
    dst.parent.mkdir(parents=True, exist_ok=True)
    tmp = dst.parent / (".t216_local_tmp_" + dst.name)
    tmp.write_bytes(src_bytes)
    os.replace(tmp, dst)
    log.append(f"{label} {dst}")


def run_local_root_mode(args, payloads: dict[str, bytes]) -> int:
    """Offline local rehearsal (no adb, no mount, pure local file operations)."""
    root = Path(args.local_root).resolve()
    root.mkdir(parents=True, exist_ok=True)

    if (root / "lib").is_dir() or not (root / "vendor").exists():
        base = root
    else:
        base = root / "vendor"

    log: list[str] = []
    print(f"=== LOCAL-ROOT {'UNINSTALL' if args.uninstall else 'INSTALL'} REHEARSAL on {base} (no adb) ===")

    so_def = base / "lib" / "hw" / "audio.primary.default.so"
    so_red = base / "lib" / "hw" / "audio.primary.redroid.so"
    xml_p = base / "etc" / "primary_audio_policy_configuration.xml"
    rc_p = base / "etc" / "init" / "audio-perms.rc"

    if not args.uninstall:
        try:
            local_check_stub_guard(base, args.force_non_stub, log)
        except RuntimeError as exc:
            print(f"ABORTED: {exc}", file=sys.stderr)
            return 9

    if args.uninstall:
        if so_def.with_name(so_def.name + BACKUP_SUFFIX).exists():
            local_atomic_write(so_def.with_name(so_def.name + BACKUP_SUFFIX).read_bytes(), so_def, log, "RESTORED")
        else:
            log.append("WARN: default backup missing; left audio.primary.default.so untouched")
        if so_red.exists():
            so_red.unlink()
        bak_red = so_red.with_name(so_red.name + BACKUP_SUFFIX)
        if bak_red.exists():
            bak_red.unlink()
        log.append("REMOVED audio.primary.redroid.so")
        if xml_p.with_name(xml_p.name + BACKUP_SUFFIX).exists():
            local_atomic_write(xml_p.with_name(xml_p.name + BACKUP_SUFFIX).read_bytes(), xml_p, log, "RESTORED")
        else:
            log.append("WARN: policy backup missing; left policy xml untouched")
        if rc_p.exists():
            rc_p.unlink()
            log.append("REMOVED audio-perms.rc")
    else:
        local_backup_if_absent(so_def, so_def.with_name(so_def.name + BACKUP_SUFFIX), log)
        local_backup_if_absent(xml_p, xml_p.with_name(xml_p.name + BACKUP_SUFFIX), log)
        local_atomic_write(payloads["audio.primary.default.so"], so_def, log, "WROTE")
        local_atomic_write(payloads["audio.primary.redroid.so"], so_red, log, "WROTE")
        local_atomic_write(payloads["primary_audio_policy_configuration.xml"], xml_p, log, "WROTE")
        local_atomic_write(payloads["audio-perms.rc"], rc_p, log, "WROTE")

    for line in log:
        print("  " + line)
    print("(local-root rehearsal simulates file placement only; on device .rc/.so/chown/chmod handled via REC mount)")
    return 0


def main() -> int:
    args = parse_args()
    src_dir = Path(args.src_dir).resolve()

    try:
        payload_files = resolve_payload_files(src_dir, args.payload_dir)
        payloads = load_payloads(payload_files)
    except Exception as exc:
        print(f"Payload check failed: {exc}", file=sys.stderr)
        return 2

    for name in PAYLOAD_NAMES:
        print(f"Payload {name} ({payload_files[name]}): {len(payloads[name])} bytes sha256={sha256_bytes(payloads[name])[:16]}...")

    try:
        if args.local_root:
            return run_local_root_mode(args, payloads)
        return run_device_mode(args, payloads, payload_files)
    except Exception as exc:
        print(f"FAILED: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
