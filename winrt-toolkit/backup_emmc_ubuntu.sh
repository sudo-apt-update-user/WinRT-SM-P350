#!/usr/bin/env bash
# Respalda particiones críticas de la eMMC interna de la SM-P350 directamente
# desde lk2nd Fastboot (SIN necesidad de TWRP ni tarjeta microSD).
#
# Particiones respaldadas (si existen): boot, efs, param, persist, fsg, recovery
# Salida: backups/sm-p350-YYYYMMDD-HHMMSS/ + fastboot-partitions.txt + SHA256SUMS.txt
#
# Uso:
#   bash winrt-toolkit/backup_emmc_ubuntu.sh [--out-dir ./backups/mi-backup]
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT_DIR=""

while [[ $# -gt 0 ]]; do
  case "$1" in
    --out-dir) OUT_DIR="$2"; shift 2 ;;
    *) echo "Uso: bash $0 [--out-dir DIR]" >&2; exit 1 ;;
  esac
done

command -v fastboot >/dev/null 2>&1 || {
  echo "ERROR: Falta 'fastboot'. Ejecuta primero: bash scripts/setup_ubuntu_host.sh" >&2
  exit 1
}

if [[ -z "${OUT_DIR}" ]]; then
  OUT_DIR="${ROOT_DIR}/backups/sm-p350-$(date +%Y%m%d-%H%M%S)"
fi
mkdir -p "${OUT_DIR}"

echo "==> [1/3] Comprobando SM-P350 en modo lk2nd Fastboot..."
FB_DEV="$(fastboot devices 2>/dev/null | head -n1 || true)"
if [[ -z "${FB_DEV}" ]]; then
  echo "ERROR: No se detectó la SM-P350 en Fastboot." >&2
  echo "       Enciende la tablet manteniendo Power + Vol+ + Home hasta ver lk2nd." >&2
  exit 1
fi
echo "  [+] Dispositivo activo: ${FB_DEV}"

echo "==> [2/3] Guardando mapa de particiones eMMC (fastboot getvar all)..."
fastboot getvar all 2>&1 | tee "${OUT_DIR}/fastboot-partitions.txt" | grep -E "partition-size:|max-download-size|product:|lk2nd" || true

fetch_partition() {
  local part="$1"
  local dst="${OUT_DIR}/${part}.img"
  echo "  -> Respaldando partición '${part}' -> ${dst}..."
  if fastboot fetch "${part}" "${dst}" 2>&1; then
    if [[ -s "${dst}" ]]; then
      echo "     [OK] ${part}.img ($(du -h "${dst}" | awk '{print $1}'))"
      return 0
    fi
  fi
  rm -f "${dst}"
  # Fallback para versiones antiguas de fastboot sin subcomando 'fetch':
  # lk2nd soporta 'fastboot oem read-partition <part>' + 'fastboot get_staged <archivo>'
  if fastboot oem read-partition "${part}" 2>&1 && fastboot get_staged "${dst}" 2>&1; then
    if [[ -s "${dst}" ]]; then
      echo "     [OK via get_staged] ${part}.img ($(du -h "${dst}" | awk '{print $1}'))"
      return 0
    fi
  fi
  rm -f "${dst}"
  echo "     [OMITIDA] No disponible o mayor que max-fetch-size: ${part}"
  return 1
}

echo "==> [3/3] Respaldando particiones críticas de la eMMC (sin TWRP)..."
SAVED=0
for want in boot efs param persist fsg recovery; do
  # Resolver nombre real respetando mayúsculas/minúsculas de la tabla GPT de lk2nd
  actual="$(grep -ioE "partition-size:${want}:" "${OUT_DIR}/fastboot-partitions.txt" | head -n1 | cut -d: -f2 || true)"
  part="${actual:-${want}}"
  if fetch_partition "${part}"; then
    # Asegurar enlace/nombre en minúsculas (p. ej. boot.img) para el rollback del Studio
    if [[ "${part}" != "${want}" && -f "${OUT_DIR}/${part}.img" && ! -f "${OUT_DIR}/${want}.img" ]]; then
      ln -sf "${part}.img" "${OUT_DIR}/${want}.img"
    fi
    SAVED=$((SAVED + 1))
  fi
done

if [[ "${SAVED}" -eq 0 ]]; then
  echo "ERROR: No se pudo respaldar ninguna partición. Verifica que lk2nd esté en pantalla." >&2
  exit 1
fi

(cd "${OUT_DIR}" && sha256sum *.img > SHA256SUMS.txt)
echo ""
echo "===================================================================="
echo " Respaldo eMMC completado (${SAVED} particiones) en:"
echo "   ${OUT_DIR}"
echo "===================================================================="
ls -lh "${OUT_DIR}"
