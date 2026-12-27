#!/usr/bin/env bash
# Build EDK2 ARM32 UEFI firmware for Samsung Galaxy Tab A 8.0 with S Pen (SM-P350 / APQ8016)
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
DEPS_DIR="${ROOT_DIR}/../WinRT-SM-P350-deps"
EDK2_DIR="${DEPS_DIR}/edk2"
EDK2_PLATFORMS_DIR="${DEPS_DIR}/edk2-platforms"
WORKSPACE_DIR="${ROOT_DIR}/uefi/workspace"
OUT_DIR="${ROOT_DIR}/out"

TARGET="${1:-DEBUG}"     # DEBUG (with framebuffer debug log) or RELEASE
VARIANT="${2:-up}"       # up (1-core safe bring-up) or smp (4-core MP parking)

if [[ "${VARIANT}" == "smp" ]]; then
  DSC_FILE="SM_P350Pkg/Devices/gt5note8wifi_smp.dsc"
  SMP_FLAG=1
  BUILD_SUB="SM_P350Pkg-SMP"
else
  DSC_FILE="SM_P350Pkg/Devices/gt5note8wifi.dsc"
  SMP_FLAG=0
  BUILD_SUB="SM_P350Pkg-UP"
fi

mkdir -p "${WORKSPACE_DIR}" "${OUT_DIR}"

echo "==> [1/4] Building ARM32 BootShim (UEFI_BASE=0x80200000, UEFI_SIZE=0x00200000)"
make -C "${ROOT_DIR}/uefi/BootShim" UEFI_BASE=0x80200000 UEFI_SIZE=0x00200000

echo "==> [2/4] Compiling SM-P350 stub DTB"
dtc -I dts -O dtb -o "${WORKSPACE_DIR}/sm-p350-stub.dtb" \
  "${ROOT_DIR}/uefi/device_specific/sm-p350-stub.dts"

echo "==> [3/4] Building EDK2 ARM32 (${DSC_FILE}, ${TARGET}, SMP_PARKING=${SMP_FLAG})"
export WORKSPACE="${WORKSPACE_DIR}"
export EDK_TOOLS_PATH="${EDK2_DIR}/BaseTools"
export CONF_PATH="${EDK2_DIR}/Conf"
export PACKAGES_PATH="${EDK2_DIR}:${EDK2_PLATFORMS_DIR}:${ROOT_DIR}/uefi"
if [[ -z "${GCC5_ARM_PREFIX:-}" ]]; then
  for pfx in arm-linux-gnueabi- arm-linux-gnueabihf- arm-none-eabi-; do
    if command -v "${pfx}gcc" >/dev/null 2>&1; then
      export GCC5_ARM_PREFIX="${pfx}"
      break
    fi
  done
fi
export GCC5_ARM_PREFIX="${GCC5_ARM_PREFIX:-arm-linux-gnueabi-}"
echo "    Using ARM toolchain prefix: ${GCC5_ARM_PREFIX}"

# edksetup.sh requires unset/relaxed nounset
set +u
source "${EDK2_DIR}/edksetup.sh" BaseTools
set -u

build -n "$(nproc)" -s -a ARM -t GCC5 -b "${TARGET}" \
  -p "${DSC_FILE}" \
  -D "SMP_PARKING=${SMP_FLAG}"

FD_PATH="${WORKSPACE_DIR}/Build/${BUILD_SUB}/${TARGET}_GCC5/FV/SM_P350PKG_UEFI.fd"
if [[ ! -f "${FD_PATH}" ]]; then
  echo "ERROR: Could not locate ${FD_PATH}" >&2
  find "${WORKSPACE_DIR}/Build" -name "*.fd"
  exit 1
fi

echo "==> [4/4] Packing BootShim + UEFI FD into Android boot image & Odin archive"
TAG="sm-p350-${VARIANT}-$(echo "${TARGET}" | tr '[:upper:]' '[:lower:]')"
PAYLOAD="${WORKSPACE_DIR}/bootpayload-${TAG}.bin"
cat "${ROOT_DIR}/uefi/BootShim/BootShim.bin" "${FD_PATH}" > "${PAYLOAD}"

cp "${FD_PATH}" "${OUT_DIR}/SM_P350PKG_UEFI-${TAG}.fd"

# Also copy standalone SM_P350Diag.efi for USB/ESP use
DIAG_EFI="$(find "${WORKSPACE_DIR}/Build/${BUILD_SUB}/${TARGET}_GCC5/ARM" -name "SM_P350Diag.efi" | head -n 1 || true)"
if [[ -n "${DIAG_EFI}" ]]; then
  cp "${DIAG_EFI}" "${OUT_DIR}/SM_P350Diag.efi"
fi

# Pack fastboot-ready boot image (for lk2nd `fastboot boot`) AND Odin boot.img tar (with SEANDROIDENFORCE)
python3 "${ROOT_DIR}/tools/mkbootimg_p350.py" \
  --kernel "${PAYLOAD}" \
  --dtb "${WORKSPACE_DIR}/sm-p350-stub.dtb" \
  --append-dtb \
  --cmdline "EDK2" \
  --board "SM-P350" \
  --base 0x80000000 \
  --seandroid \
  -o "${OUT_DIR}/uefi-${TAG}.img" \
  --odin-tar "${OUT_DIR}/uefi-${TAG}-odin-boot.tar" \
  --odin-member "boot.img"

echo "==> Build complete:"
ls -lh "${OUT_DIR}/uefi-${TAG}.img" "${OUT_DIR}/uefi-${TAG}-odin-boot.tar" "${OUT_DIR}/SM_P350PKG_UEFI-${TAG}.fd"
