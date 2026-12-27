#!/usr/bin/env bash
# Instala herramientas en Ubuntu para flashear y desplegar WinRT-SM-P350
# Uso:
#   bash scripts/setup_ubuntu_host.sh                  # Solo herramientas de flasheo y microSD
#   bash scripts/setup_ubuntu_host.sh --with-build-deps # Incluye cross-compiladores EDK2/lk2nd
set -euo pipefail

WITH_BUILD_DEPS=0
if [[ "${1:-}" == "--with-build-deps" ]]; then
  WITH_BUILD_DEPS=1
fi

SUDO=""
if [[ "$(id -u)" -ne 0 ]]; then
  SUDO="sudo"
fi

echo "==> [1/3] Actualizando índices APT e instalando herramientas de flasheo y microSD..."
${SUDO} apt-get update
${SUDO} apt-get install -y \
  heimdall-flash \
  adb \
  fastboot \
  gdisk \
  parted \
  dosfstools \
  ntfs-3g \
  mtools \
  wimtools \
  p7zip-full \
  python3 \
  git \
  curl

# img2simg acelera la conversión sparse para eMMC (si no está disponible, se usa tools/raw2simg.py)
if [[ "$(LC_ALL=C apt-cache policy android-sdk-libsparse-utils 2>/dev/null | awk '/Candidate:/{print $2}')" != "(none)" ]]; then
  ${SUDO} apt-get install -y android-sdk-libsparse-utils || true
fi

if [[ "${WITH_BUILD_DEPS}" -eq 1 ]]; then
  echo "==> [1b/3] Instalando toolchain ARM32 para recompilar lk2nd y EDK2 desde fuente..."
  BUILD_PKGS=(
    build-essential
    gcc-arm-none-eabi
    acpica-tools
    device-tree-compiler
    nasm
    uuid-dev
    bc
    flex
    bison
    libssl-dev
  )
  # Ubuntu 24.10+ eliminó armel; detectar automáticamente el compilador ARM32 instalable
  ARM_CROSS_PKG=""
  for cand in gcc-arm-linux-gnueabi crossbuild-essential-armel gcc-arm-linux-gnueabihf crossbuild-essential-armhf; do
    CAND_VER="$(LC_ALL=C apt-cache policy "${cand}" 2>/dev/null | awk '/Candidate:/{print $2}')"
    if [[ -n "${CAND_VER}" && "${CAND_VER}" != "(none)" ]]; then
      ARM_CROSS_PKG="${cand}"
      break
    fi
  done
  if [[ -n "${ARM_CROSS_PKG}" ]]; then
    echo "  [+] Cross-compilador ARM32 seleccionado: ${ARM_CROSS_PKG}"
    BUILD_PKGS+=("${ARM_CROSS_PKG}")
  else
    echo "  [INFO] No se encontró gcc-arm-linux-*; se usará gcc-arm-none-eabi."
  fi
  ${SUDO} apt-get install -y "${BUILD_PKGS[@]}"
fi

echo "==> [2/3] Configurando reglas udev para Samsung SM-P350 (Download Mode + lk2nd Fastboot)..."
${SUDO} tee /etc/udev/rules.d/51-sm-p350.rules >/dev/null <<'EOF'
# Samsung Download Mode (Odin / Heimdall)
SUBSYSTEM=="usb", ATTR{idVendor}=="04e8", ATTR{idProduct}=="685d", MODE="0666", GROUP="plugdev", TAG+="uaccess"
SUBSYSTEM=="usb", ATTR{idVendor}=="04e8", ATTR{idProduct}=="6860", MODE="0666", GROUP="plugdev", TAG+="uaccess"
# Google / lk2nd Fastboot
SUBSYSTEM=="usb", ATTR{idVendor}=="18d1", ATTR{idProduct}=="d00d", MODE="0666", GROUP="plugdev", TAG+="uaccess"
SUBSYSTEM=="usb", ATTR{idVendor}=="18d1", ATTR{idProduct}=="4ee0", MODE="0666", GROUP="plugdev", TAG+="uaccess"
# Qualcomm EDL / Diagnostic
SUBSYSTEM=="usb", ATTR{idVendor}=="05c6", ATTR{idProduct}=="9008", MODE="0666", GROUP="plugdev", TAG+="uaccess"
EOF

${SUDO} udevadm control --reload-rules
${SUDO} udevadm trigger

echo "==> [3/3] Verificando binarios instalados..."
for bin in heimdall fastboot sgdisk mkfs.vfat mkfs.ntfs wimapply python3; do
  if command -v "${bin}" >/dev/null 2>&1; then
    printf "  [OK] %-12s -> %s\n" "${bin}" "$(command -v "${bin}")"
  else
    printf "  [WARN] %-10s no encontrado\n" "${bin}"
  fi
done

echo ""
echo "Listo. Si acabas de instalar las reglas udev, desconecta y vuelve a conectar la SM-P350."
