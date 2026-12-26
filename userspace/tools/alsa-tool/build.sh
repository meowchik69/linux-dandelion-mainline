#!/usr/bin/env bash
# Build pure static AArch64 alsa_tool (no libc, no INTERP, no NEEDED).
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CC="${CC:-clang}"
if ! command -v "$CC" >/dev/null 2>&1; then
    for cand in clang-18 clang-19 clang-17; do
        if command -v "$cand" >/dev/null 2>&1; then
            CC="$cand"
            break
        fi
    done
fi

OUT="${OUT:-$HERE/alsa_tool}"
mkdir -p "$(dirname "$OUT")"

"$CC" --target=aarch64-linux-gnu \
    -nostdlib -static -ffreestanding -fno-stack-protector -fno-builtin \
    -O2 -Wall -Wextra -Werror \
    -Wl,-z,noexecstack \
    ${LDFLAGS:-} \
    "$HERE/alsa_tool.c" -o "$OUT"

chmod 0755 "$OUT" || true
if command -v llvm-readelf >/dev/null 2>&1; then
    llvm-readelf -h "$OUT" | grep -E 'Class:|Machine:|Type:'
elif command -v readelf >/dev/null 2>&1; then
    readelf -h "$OUT" | grep -E 'Class:|Machine:|Type:'
fi
echo "Built $OUT"
