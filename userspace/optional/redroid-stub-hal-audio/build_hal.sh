#!/usr/bin/env bash
# Build 32-bit ARM ALSA audio HAL for dandelion (Redmi 9A) on Android 13.
# Works in Git Bash, MSYS2, Linux, or WSL (uses Windows NDK clang via interop when
# running under WSL and only Windows NDK is installed).
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PY_BIN="${PYTHON:-}"
if [ -z "$PY_BIN" ]; then
    if command -v python3 >/dev/null 2>&1; then
        PY_BIN="python3"
    elif command -v python >/dev/null 2>&1; then
        PY_BIN="python"
    else
        echo "error: python3 or python not found" >&2
        exit 1
    fi
fi

exec "$PY_BIN" "$SCRIPT_DIR/build_hal.py" "$@"
