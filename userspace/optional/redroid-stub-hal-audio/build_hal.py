#!/usr/bin/env python3
"""
Cross-compile the 32-bit ARM ALSA audio HAL (audio.primary.default.so) with the
Android NDK clang toolchain, statically linking tinyalsa library sources.

Set ANDROID_NDK_HOME to your NDK root (or pass --ndk <dir> / --clang <path>).
Works with Linux Python directly, or with Windows NDK (clang.exe) under WSL via
wslpath path translation.
"""
import argparse
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

TARGET_TRIPLE = "armv7a-linux-androideabi29"
SONAME = "audio.primary.default.so"
TINYALSA_SRCS = [
    "pcm.c",
    "pcm_hw.c",
    "pcm_plugin.c",
    "mixer.c",
    "mixer_hw.c",
    "mixer_plugin.c",
    "snd_utils.c",
]
ALLOWED_NEEDED = {"liblog.so", "libc.so", "libm.so", "libdl.so"}


def to_tool_path(p: Path, win_exe: bool) -> str:
    s = str(p.resolve())
    if not win_exe:
        return s
    if os.name == "nt":
        return str(Path(s).resolve())
    # Running inside WSL against a Windows .exe: translate mount paths via wslpath
    m = re.match(r"^/mnt/([a-zA-Z])/(.*)$", s)
    if m:
        return f"{m.group(1).upper()}:/{m.group(2)}"
    out = subprocess.check_output(["wslpath", "-w", s], text=True).strip()
    return out


def find_ndk_bin(explicit: str | None) -> Path:
    bin_dirs = []
    roots = []
    if explicit:
        roots.append(Path(explicit))
    for env in ("ANDROID_NDK_HOME", "ANDROID_NDK_ROOT", "NDK_HOME"):
        if os.environ.get(env):
            roots.append(Path(os.environ[env]))

    prebuilt_hosts = ("linux-x86_64", "darwin-x86_64", "windows-x86_64")
    for r in roots:
        for host in prebuilt_hosts:
            bin_dirs.append(r / "toolchains" / "llvm" / "prebuilt" / host / "bin")
        bin_dirs.append(r)

    clang_names = ("clang.exe", "clang") if os.name == "nt" else ("clang", "clang.exe")
    for b in bin_dirs:
        for clang_name in clang_names:
            if (b / clang_name).is_file():
                return b
    raise FileNotFoundError(
        "Could not find NDK clang; set ANDROID_NDK_HOME or pass --ndk <ndk-root> or --clang <clang-path>"
    )


def find_exe(clang: Path, stem: str) -> Path:
    for ext in (".exe", ""):
        p = clang.parent / (stem + ext)
        if p.is_file():
            return p
    return clang.parent / stem


def run(cmd: list[str]) -> str:
    p = subprocess.run(cmd, capture_output=True, text=True)
    if p.returncode != 0:
        sys.stderr.write(f"Command failed (rc={p.returncode}): {' '.join(cmd)}\n{p.stdout}\n{p.stderr}\n")
        sys.exit(p.returncode)
    if p.stderr.strip():
        sys.stderr.write(p.stderr)
    return p.stdout


def resolve_layout(script_path: Path):
    here = script_path.resolve().parent
    # Drop-in layout: optional/redroid-stub-hal-audio/{audio_hw.c, build_hal.py, aosp-include/, tinyalsa/}
    if (here / "aosp-include").is_dir() and (here / "tinyalsa").is_dir() and (here / "audio_hw.c").is_file():
        return (
            here / "audio_hw.c",
            here / "aosp-include",
            here / "tinyalsa",
            here / "out",
        )
    # Deliverable layout: <root>/src/build_hal.py with <root>/{aosp-include,third_party/tinyalsa,out}
    root = here.parent
    return (
        here / "audio_hw.c",
        root / "aosp-include",
        root / "third_party" / "tinyalsa",
        root / "out",
    )


def script_dir_obj(here: Path) -> Path:
    if (here / "aosp-include").is_dir() and (here / "tinyalsa").is_dir():
        return here / "build"
    return here.parent / "build"


def main():
    ap = argparse.ArgumentParser(description="Build 32-bit ARM dandelion ALSA audio HAL")
    ap.add_argument("--ndk", help="NDK root directory")
    ap.add_argument("--clang", help="Explicit clang executable path")
    ap.add_argument("--out-dir", help="Output directory (default: ./out)")
    ap.add_argument("--clean", action="store_true", help="Clean intermediate objects before building")
    args = ap.parse_args()

    audio_hw_c, aosp_inc, tiny_dir, default_out = resolve_layout(Path(__file__))
    out_dir = Path(args.out_dir).resolve() if args.out_dir else default_out.resolve()
    obj_dir = (script_dir_obj(Path(__file__).resolve().parent) / "obj").resolve()
    if args.clean and obj_dir.exists():
        shutil.rmtree(obj_dir)
    obj_dir.mkdir(parents=True, exist_ok=True)
    out_dir.mkdir(parents=True, exist_ok=True)

    if args.clang:
        clang = Path(args.clang).resolve()
    else:
        ndk_bin = find_ndk_bin(args.ndk)
        clang = ndk_bin / ("clang.exe" if (ndk_bin / "clang.exe").is_file() else "clang")
    win_exe = clang.name.lower().endswith(".exe")
    readelf = find_exe(clang, "llvm-readelf")
    nm = find_exe(clang, "llvm-nm")

    clang_argv0 = str(clang)
    ver_out = run([clang_argv0, "--version"])
    print("=== Compiler ===")
    print(ver_out.strip().splitlines()[0])

    tiny_src_dir = tiny_dir
    if (tiny_dir / "src" / "pcm.c").is_file():
        tiny_src_dir = tiny_dir / "src"
    tiny_inc_pub = tiny_dir / "include"
    tiny_inc_priv = tiny_dir
    if (tiny_dir / "src" / "pcm_io.h").is_file():
        tiny_inc_priv = tiny_dir / "src"

    tiny_objs = []
    for src_name in TINYALSA_SRCS:
        src_path = tiny_src_dir / src_name
        obj = obj_dir / (Path(src_name).stem + ".o")
        cmd = [
            clang_argv0, f"--target={TARGET_TRIPLE}", "-c",
            "-O2", "-fPIC", "-fvisibility=hidden",
            "-Wall", "-Wextra",
            "-Wno-unused-parameter", "-Wno-macro-redefined",
            "-Wno-unused-variable", "-Wno-unused-but-set-variable",
            "-Wno-single-bit-bitfield-constant-conversion",
            "-I" + to_tool_path(tiny_inc_pub, win_exe),
            "-I" + to_tool_path(tiny_inc_priv, win_exe),
            to_tool_path(src_path, win_exe), "-o", to_tool_path(obj, win_exe),
        ]
        run(cmd)
        tiny_objs.append(obj)

    hal_obj = obj_dir / "audio_hw.o"
    cmd = [
        clang_argv0, f"--target={TARGET_TRIPLE}", "-c",
        "-O2", "-fPIC", "-fvisibility=hidden",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter",
        "-I" + to_tool_path(aosp_inc, win_exe),
        "-I" + to_tool_path(tiny_inc_pub, win_exe),
        "-I" + to_tool_path(tiny_inc_priv, win_exe),
        to_tool_path(audio_hw_c, win_exe), "-o", to_tool_path(hal_obj, win_exe),
    ]
    run(cmd)

    so_out = out_dir / SONAME
    link_cmd = [
        clang_argv0, f"--target={TARGET_TRIPLE}", "-shared",
        "-Wl,-soname," + SONAME,
        "-Wl,-z,relro,-z,now",
        "-Wl,--no-undefined",
        to_tool_path(hal_obj, win_exe),
        *[to_tool_path(o, win_exe) for o in tiny_objs],
        "-o", to_tool_path(so_out, win_exe),
        "-llog", "-lc", "-lm", "-ldl",
    ]
    run(link_cmd)

    so_redroid = out_dir / "audio.primary.redroid.so"
    shutil.copyfile(so_out, so_redroid)

    readelf_argv0 = str(readelf)
    nm_argv0 = str(nm)

    so_tool_path = to_tool_path(so_out, win_exe)
    hdr = run([readelf_argv0, "-h", so_tool_path])
    dyn = run([readelf_argv0, "-d", so_tool_path])
    dynsyms = run([nm_argv0, "-D", "--defined-only", so_tool_path])
    undef_dynsyms = run([nm_argv0, "-D", "-u", so_tool_path])
    attrs = run([readelf_argv0, "-A", so_tool_path])

    assert "ELF32" in hdr, "Expected ELF32"
    assert re.search(r"Machine:\s+ARM", hdr), f"Expected ARM machine:\n{hdr}"
    assert re.search(r"Type:\s+DYN \(Shared object file\)", hdr), f"Expected DYN shared object:\n{hdr}"
    assert f"[{SONAME}]" in dyn, f"Expected SONAME {SONAME} in dynamic section:\n{dyn}"

    exported_names = set()
    for line in dynsyms.splitlines():
        parts = line.split()
        if len(parts) >= 3:
            exported_names.add(parts[-1])
    assert "HMI" in exported_names, f"HMI missing from dynamic exports: {sorted(exported_names)}"
    assert "HAL_MODULE_INFO_SYM" in exported_names, f"HAL_MODULE_INFO_SYM missing: {sorted(exported_names)}"

    needed = re.findall(r"\(NEEDED\).*Shared library: \[(.*?)\]", dyn)
    assert set(needed).issubset(ALLOWED_NEEDED), f"Unexpected DT_NEEDED: {needed}"

    undef_names = [ln.split()[-1] for ln in undef_dynsyms.splitlines() if ln.split()]
    leaked_tiny = [s for s in undef_names if s.startswith(("pcm_", "mixer_"))]
    assert not leaked_tiny, f"tinyalsa symbols unresolved dynamically: {leaked_tiny}"
    leaked_tiny_def = [s for s in exported_names if s.startswith(("pcm_", "mixer_"))]

    sha = hashlib.sha256(so_out.read_bytes()).hexdigest()
    report = {
        "target": TARGET_TRIPLE,
        "soname": SONAME,
        "compiler": ver_out.strip(),
        "size_default": so_out.stat().st_size,
        "size_redroid": so_redroid.stat().st_size,
        "sha256_default": sha,
        "sha256_redroid": hashlib.sha256(so_redroid.read_bytes()).hexdigest(),
        "dt_needed": needed,
        "exported_dynamic_symbols": sorted(exported_names),
        "tinyalsa_defined_in_dynsym_count": len(leaked_tiny_def),
        "llvm_readelf_h": hdr,
        "llvm_readelf_d": dyn,
        "llvm_nm_defined": dynsyms,
        "llvm_readelf_A": attrs,
    }

    (out_dir / "build_report.json").write_text(
        __import__("json").dumps(report, indent=2, ensure_ascii=False), encoding="utf-8"
    )
    print("=== Build & ABI check PASSED ===")
    print(f"  {so_out} ({so_out.stat().st_size} B) sha256={sha}")
    print(f"  {so_redroid} ({so_redroid.stat().st_size} B)")
    print(f"  DT_NEEDED = {needed}")
    print(f"  Dynamic defined symbols ({len(exported_names)}): {sorted(exported_names)}")


if __name__ == "__main__":
    main()
