#!/usr/bin/env bash
# Build v4l2-querycap as a freestanding static AArch64 ELF (no libc, no dynamic linker).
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

OUT="${OUT:-$HERE/v4l2-querycap}"
mkdir -p "$(dirname "$OUT")"

"$CC" --target=aarch64-linux-gnu \
    -nostdlib -static -ffreestanding -fno-stack-protector -fno-builtin \
    -O2 -Wall -Wextra \
    -Wl,-e,_start -Wl,--build-id=none -Wl,-z,noexecstack \
    ${LDFLAGS:-} \
    "$HERE/start_aarch64.S" "$HERE/v4l2_querycap.c" -o "$OUT"

chmod 0755 "$OUT" || true
if command -v llvm-readelf >/dev/null 2>&1; then
    llvm-readelf -h "$OUT" | grep -E 'Class:|Machine:|Type:'
elif command -v readelf >/dev/null 2>&1; then
    readelf -h "$OUT" | grep -E 'Class:|Machine:|Type:'
fi
echo "Built $OUT"
