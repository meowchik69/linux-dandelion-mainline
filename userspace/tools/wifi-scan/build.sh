#!/bin/sh
# Build nl80211_scan as a freestanding static AArch64 ELF (no libc).
#
# Environment overrides:
#   KERNEL_UAPI_INCLUDE  Directory containing linux/nl80211.h (default: $KERNEL_SRC/include/uapi if KERNEL_SRC is set, else /usr/include)
#   KERNEL_SRC           Kernel source root (alternative way to locate include/uapi/linux/nl80211.h)
#   CC                   C compiler (default: clang, falling back to clang-18/clang-19/clang-17)
#   BUILD_DIR            Intermediate output directory (default: ./build under this script's dir)
#   OUT                  Final binary path (default: $BUILD_DIR/nl80211_scan)
#   PYTHON               Python 3 interpreter for header regeneration (default: python3)
set -eu

HERE="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"

if [ -n "${KERNEL_SRC:-}" ]; then
    KERNEL_UAPI_INCLUDE="${KERNEL_UAPI_INCLUDE:-$KERNEL_SRC/include/uapi}"
else
    KERNEL_UAPI_INCLUDE="${KERNEL_UAPI_INCLUDE:-/usr/include}"
fi

BUILD_DIR="${BUILD_DIR:-$HERE/build}"
OUT="${OUT:-$BUILD_DIR/nl80211_scan}"
PYTHON="${PYTHON:-python3}"
mkdir -p "$BUILD_DIR" "$(dirname "$OUT")"

INCLUDE_ARGS="-I$HERE"
NL80211_HDR="$KERNEL_UAPI_INCLUDE/linux/nl80211.h"
if [ -f "$NL80211_HDR" ] && command -v "$PYTHON" >/dev/null 2>&1; then
    "$PYTHON" "$HERE/gen_nl80211_defs.py" "$NL80211_HDR" "$BUILD_DIR/nl80211_scan_defs.h"
    INCLUDE_ARGS="-I$BUILD_DIR -I$HERE"
else
    echo "note: $NL80211_HDR (or python3) unavailable; using pre-generated $HERE/nl80211_scan_defs.h"
fi

CC="${CC:-clang}"
if ! command -v "$CC" >/dev/null 2>&1; then
    for cand in clang-18 clang-19 clang-17; do
        if command -v "$cand" >/dev/null 2>&1; then
            CC="$cand"
            break
        fi
    done
fi

# shellcheck disable=SC2086
"$CC" --target=aarch64-linux-gnu \
    -nostdlib -static -ffreestanding -fno-stack-protector -fno-builtin \
    -Os -Wall \
    $INCLUDE_ARGS \
    -Wl,-e,_start -Wl,--build-id=none -Wl,-z,noexecstack \
    ${LDFLAGS:-} \
    "$HERE/nl80211_scan.c" -o "$OUT"

chmod 0755 "$OUT" || true
if command -v llvm-readelf >/dev/null 2>&1; then
    llvm-readelf -h "$OUT" | grep -E 'Class:|Machine:|Type:'
elif command -v readelf >/dev/null 2>&1; then
    readelf -h "$OUT" | grep -E 'Class:|Machine:|Type:'
fi
echo "Built $OUT"
