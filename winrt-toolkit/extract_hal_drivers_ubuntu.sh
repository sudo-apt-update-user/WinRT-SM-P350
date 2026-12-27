#!/usr/bin/env bash
# Extrae extensiones HAL y drivers Qualcomm APQ8016/MSM8916 desde un MainOS montado en Ubuntu
# (Windows Phone 8.1 Lumia 640/LG Lancet o Windows 10 IoT Core DragonBoard 410c).
#
# Uso:
#   bash winrt-toolkit/extract_hal_drivers_ubuntu.sh /mnt/mainos ./extracted_apq8016
set -euo pipefail

if [[ $# -lt 1 ]]; then
  echo "Uso: $0 <ruta_MainOS_montado> [directorio_salida]" >&2
  exit 1
fi

SRC_MAINOS="${1%/}"
OUT_DIR="${2:-./extracted_apq8016}"
HAL_OUT="${OUT_DIR}/hal_ext"
DRV_OUT="${OUT_DIR}/drivers"

# Búsqueda insensible a mayúsculas para Windows/System32 en NTFS/VHD/extracciones
SYS32=""
for cand in \
  "${SRC_MAINOS}/Windows/System32" \
  "${SRC_MAINOS}/windows/system32" \
  "${SRC_MAINOS}/WINDOWS/System32"; do
  if [[ -d "${cand}" ]]; then
    SYS32="${cand}"
    break
  fi
done

if [[ -z "${SYS32}" ]]; then
  echo "ERROR: No se encontró Windows/System32 dentro de '${SRC_MAINOS}'." >&2
  exit 1
fi

mkdir -p "${HAL_OUT}" "${DRV_OUT}"

echo "==> Buscando extensiones HAL Qualcomm ARM32 en ${SYS32}..."
shopt -s nullglob nocaseglob
FOUND_HAL=0
for f in "${SYS32}"/HalExtQC*.dll; do
  cp -f "${f}" "${HAL_OUT}/$(basename "${f}")"
  echo "  [+] HAL extraído: $(basename "${f}")"
  FOUND_HAL=$((FOUND_HAL + 1))
done

if [[ "${FOUND_HAL}" -eq 0 ]]; then
  echo "  [WARN] No se encontraron archivos HalExtQC*.dll en ${SYS32}"
fi

REPO=""
for cand in \
  "${SYS32}/DriverStore/FileRepository" \
  "${SYS32}/driverstore/filerepository"; do
  if [[ -d "${cand}" ]]; then
    REPO="${cand}"
    break
  fi
done

if [[ -n "${REPO}" ]]; then
  echo "==> Buscando paquetes de drivers APQ8016/MSM8916 en ${REPO}..."
  PATTERNS=(qcsdhc qcgpio qci2c qcspmi qcpep qcbam qcuart qcadreno qcdx qcusb chipidea qcpmic)
  for pat in "${PATTERNS[@]}"; do
    for d in "${REPO}"/*"${pat}"*; do
      if [[ -d "${d}" ]]; then
        cp -rf "${d}" "${DRV_OUT}/$(basename "${d}")"
        echo "  [+] Driver extraído: $(basename "${d}")"
      fi
    done
  done
fi
shopt -u nullglob nocaseglob

echo ""
echo "Extracción completa en: ${OUT_DIR}"
ls -lh "${HAL_OUT}" || true
