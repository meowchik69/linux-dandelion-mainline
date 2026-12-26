#!/usr/bin/env bash
# Apply Xiaomi Redmi 9A (dandelion) mainline patches/drivers and build Linux 7.3.8.
#
# Usage:
#   ./scripts/apply-and-build.sh [android|linux] [options]
#
# Options:
#   --with-parity              Also apply additive PR patches 0003..0008 and build the
#                              -parity DTS variant (powerkey 8s reset, SY7803 torch,
#                              I2C/auxadc/thermal buses, camSV1 plumbing, optional ACCDET).
#                              Without this flag, behaviour is identical to upstream script.
#   --with-accdet              (Implies --with-parity) merge the 3.5 mm ACCDET extcon node.
#   --with-charger-bq25601     (Implies --with-parity) merge the SKU-specific BQ25601@0x6b
#                              charger node. ONLY use on boards that ACK at 0x6b on i2c5
#                              (6 GB BQ25601 SKU); never on SGM41513@0x1a boards!
#
# Environment overrides:
#   KERNEL_SRC  Path to haretic/android-kernel-mt6765-rabbitr1 checkout (commit 61713405a)
#   OUT_DIR     Kernel build output directory (default: ./build/<mode>)
#   JOBS        Parallel jobs (default: nproc)
set -euo pipefail

MODE="linux"
WITH_PARITY=0
WITH_ACCDET=0
WITH_BQ25601=0

for arg in "$@"; do
  case "${arg}" in
    linux|android)
      MODE="${arg}"
      ;;
    --with-parity)
      WITH_PARITY=1
      ;;
    --with-accdet)
      WITH_PARITY=1
      WITH_ACCDET=1
      ;;
    --with-charger-bq25601)
      WITH_PARITY=1
      WITH_BQ25601=1
      ;;
    *)
      echo "ERROR: unknown argument '${arg}' (expected linux|android, --with-parity, --with-accdet, --with-charger-bq25601)" >&2
      exit 1
      ;;
  esac
done

REPO_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
KERNEL_SRC="${KERNEL_SRC:-${REPO_DIR}/linux-src}"
OUT_DIR="${OUT_DIR:-${REPO_DIR}/build/${MODE}}"
JOBS="${JOBS:-$(nproc)}"

if [[ ! -d "${KERNEL_SRC}" ]]; then
  echo "ERROR: KERNEL_SRC not found: ${KERNEL_SRC}" >&2
  echo "Clone https://github.com/haretic/android-kernel-mt6765-rabbitr1.git and checkout 61713405aa5bfda97fad57d6f1aed003fad2ea2b." >&2
  exit 1
fi

for tool in clang ld.lld llvm-ar llvm-nm llvm-objcopy make git python3; do
  command -v "${tool}" >/dev/null 2>&1 || {
    echo "ERROR: required tool '${tool}' not found in PATH" >&2
    exit 1
  }
done

apply_patch_once() {
  local p="$1"
  if git -C "${KERNEL_SRC}" apply --check "${p}" 2>/dev/null; then
    git -C "${KERNEL_SRC}" apply "${p}"
    echo "  Applied $(basename "${p}")"
  elif git -C "${KERNEL_SRC}" apply --check -R "${p}" 2>/dev/null; then
    echo "  Already applied $(basename "${p}") (skipping)"
  else
    echo "ERROR: patch $(basename "${p}") does not apply cleanly on ${KERNEL_SRC}" >&2
    exit 1
  fi
}

echo "[1/3] Applying patchset and custom drivers..."
apply_patch_once "${REPO_DIR}/patches/0001-dandelion-mainline-7.3.8.patch"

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

if [[ "${WITH_PARITY}" == "1" ]]; then
  for p in "${REPO_DIR}"/patches/000[3-8]-*.patch; do
    apply_patch_once "${p}"
  done
  extra_dts_args=()
  if [[ "${WITH_ACCDET}" == "1" ]]; then
    extra_dts_args+=(--include-accdet)
  fi
  if [[ "${WITH_BQ25601}" == "1" ]]; then
    extra_dts_args+=(--include-charger-bq25601)
  fi
  python3 "${REPO_DIR}/scripts/make_parity_dts.py" --kernel-src "${KERNEL_SRC}" \
    --fragments-dir "${REPO_DIR}/dts/dtsi" ${extra_dts_args[@]+"${extra_dts_args[@]}"}

  if [[ "${MODE}" == "android" ]]; then
    DTB_TARGET="mediatek/mt6762g-xiaomi-dandelion-android-parity.dtb"
  else
    DTB_TARGET="mediatek/mt6762g-xiaomi-dandelion-parity.dtb"
  fi
fi

echo "[2/3] Seeding config (${CONFIG_FILE})..."
if [[ ! -f "${OUT_DIR}/.config" || "${WITH_PARITY}" == "1" ]]; then
  cp "${CONFIG_FILE}" "${OUT_DIR}/.config"
fi

if [[ "${WITH_PARITY}" == "1" ]]; then
  OVR="${REPO_DIR}/configs/parity-overrides-${MODE}.config"
  echo "  Applying parity config overrides from $(basename "${OVR}")..."
  while IFS= read -r line || [[ -n "${line}" ]]; do
    line="${line%$'\r'}"
    [[ -z "${line}" || "${line}" =~ ^# ]] && continue
    key="${line%%=*}"
    val="${line#*=}"
    case "${val}" in
      y) "${KERNEL_SRC}/scripts/config" --file "${OUT_DIR}/.config" --enable "${key}" ;;
      m) "${KERNEL_SRC}/scripts/config" --file "${OUT_DIR}/.config" --module "${key}" ;;
      n) "${KERNEL_SRC}/scripts/config" --file "${OUT_DIR}/.config" --disable "${key}" ;;
      *) "${KERNEL_SRC}/scripts/config" --file "${OUT_DIR}/.config" --set-val "${key}" "${val}" ;;
    esac
  done < "${OVR}"
fi

echo "[3/3] Building Image, ${DTB_TARGET}, and modules (${JOBS} jobs)..."
make -C "${KERNEL_SRC}" O="${OUT_DIR}" ARCH=arm64 LLVM=1 -j"${JOBS}" olddefconfig
make -C "${KERNEL_SRC}" O="${OUT_DIR}" ARCH=arm64 LLVM=1 -j"${JOBS}" Image "${DTB_TARGET}" modules

ls -lh "${OUT_DIR}/arch/arm64/boot/Image" "${OUT_DIR}/arch/arm64/boot/dts/${DTB_TARGET}"
echo "Done! Place Image + DTB on your boot partition (e.g. U-Boot microSD or /cache/lineage24/)."
