#!/usr/bin/env bash
# Apply Xiaomi Redmi 9A (dandelion) mainline patches/drivers and build Linux 7.3.8.
#
# Usage:
#   ./scripts/apply-and-build.sh [android|linux]
#
# Environment overrides:
#   KERNEL_SRC  Path to haretic/android-kernel-mt6765-rabbitr1 checkout (commit 61713405a)
#   OUT_DIR     Kernel build output directory (default: ./build/<mode>)
#   JOBS        Parallel jobs (default: nproc)
set -euo pipefail

MODE="${1:-linux}"
REPO_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
KERNEL_SRC="${KERNEL_SRC:-${REPO_DIR}/linux-src}"
OUT_DIR="${OUT_DIR:-${REPO_DIR}/build/${MODE}}"
JOBS="${JOBS:-$(nproc)}"

if [[ ! -d "${KERNEL_SRC}" ]]; then
  echo "ERROR: KERNEL_SRC not found: ${KERNEL_SRC}" >&2
  echo "Clone https://github.com/haretic/android-kernel-mt6765-rabbitr1.git and checkout 61713405aa5bfda97fad57d6f1aed003fad2ea2b." >&2
  exit 1
fi

for tool in clang ld.lld llvm-ar llvm-nm llvm-objcopy make git; do
  command -v "${tool}" >/dev/null 2>&1 || {
    echo "ERROR: required tool '${tool}' not found in PATH" >&2
    exit 1
  }
done

echo "[1/3] Applying patchset and custom drivers..."
git -C "${KERNEL_SRC}" apply --check "${REPO_DIR}/patches/0001-dandelion-mainline-7.3.8.patch" 2>/dev/null && \
  git -C "${KERNEL_SRC}" apply "${REPO_DIR}/patches/0001-dandelion-mainline-7.3.8.patch" || \
  echo "Patch appears already applied (skipping)."

cp "${REPO_DIR}/dts/mt6762g-xiaomi-dandelion.dts" "${KERNEL_SRC}/arch/arm64/boot/dts/mediatek/"
cp "${REPO_DIR}/dts/mt6762g-xiaomi-dandelion-android.dts" "${KERNEL_SRC}/arch/arm64/boot/dts/mediatek/"
cp "${REPO_DIR}/drivers/panel/panel-novatek-nt36525b-dijing.c" "${KERNEL_SRC}/drivers/gpu/drm/panel/"
cp "${REPO_DIR}/drivers/touchscreen/novatek-nt36525-spi.c" "${KERNEL_SRC}/drivers/input/touchscreen/"

mkdir -p "${OUT_DIR}"
if [[ "${MODE}" == "android" ]]; then
  CONFIG_FILE="${REPO_DIR}/configs/dandelion-android.config"
  DTB_TARGET="mediatek/mt6762g-xiaomi-dandelion-android.dtb"
else
  CONFIG_FILE="${REPO_DIR}/configs/dandelion-linux.config"
  DTB_TARGET="mediatek/mt6762g-xiaomi-dandelion.dtb"
fi

echo "[2/3] Seeding config (${CONFIG_FILE})..."
if [[ ! -f "${OUT_DIR}/.config" ]]; then
  cp "${CONFIG_FILE}" "${OUT_DIR}/.config"
fi

echo "[3/3] Building Image, ${DTB_TARGET}, and modules (${JOBS} jobs)..."
make -C "${KERNEL_SRC}" O="${OUT_DIR}" ARCH=arm64 LLVM=1 -j"${JOBS}" olddefconfig
make -C "${KERNEL_SRC}" O="${OUT_DIR}" ARCH=arm64 LLVM=1 -j"${JOBS}" Image "${DTB_TARGET}" modules

ls -lh "${OUT_DIR}/arch/arm64/boot/Image" "${OUT_DIR}/arch/arm64/boot/dts/${DTB_TARGET}"
echo "Done! Place Image + DTB on your boot partition (e.g. U-Boot microSD or /cache/lineage24/)."
