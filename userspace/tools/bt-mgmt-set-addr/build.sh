#!/usr/bin/env bash
# Build bt_mgmt_set_addr as a freestanding static AArch64 ELF (no libc, no dynamic linker).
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

OUT="${OUT:-$HERE/bt_mgmt_set_addr}"
mkdir -p "$(dirname "$OUT")"

# Prefer lld (`-fuse-ld=lld`); fall back cleanly to clang's default linker if lld is absent.
LINKER_FLAG="-fuse-ld=lld"
if ! "$CC" --target=aarch64-linux-gnu -fuse-ld=lld -nostdlib -static -x c /dev/null -Wl,-e,_start -o /dev/null 2>/dev/null; then
    LINKER_FLAG=""
fi

# shellcheck disable=SC2086
"$CC" --target=aarch64-linux-gnu \
    -nostdlib -static -ffreestanding -fno-stack-protector -fno-builtin \
    $LINKER_FLAG \
    -Os -Wall -Wextra \
    -Wl,-e,_start -Wl,--build-id=none -Wl,-z,noexecstack \
    ${LDFLAGS:-} \
    "$HERE/bt_mgmt_set_addr.c" -o "$OUT"

chmod 0755 "$OUT" || true
if command -v llvm-readelf >/dev/null 2>&1; then
    llvm-readelf -h "$OUT" | grep -E 'Class:|Machine:|Type:'
elif command -v readelf >/dev/null 2>&1; then
    readelf -h "$OUT" | grep -E 'Class:|Machine:|Type:'
fi
echo "Built $OUT"
