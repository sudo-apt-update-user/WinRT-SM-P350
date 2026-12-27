#!/usr/bin/env bash
# Extrae extensiones HAL y drivers Qualcomm desde:
#   1) Un archivo .ffu directamente (sin sudo — ej. Lumia 640 XL RM-1066 WP8.1,
#      Lumia 640, LG Lancet o Windows 10 IoT Core DragonBoard 410c)
#   2) Una imagen raw .img/.vhd (NTFS MainOS o disco GPT)
#   3) Una carpeta MainOS ya montada (ej. /mnt/mainos)
#
# Uso:
#   bash winrt-toolkit/extract_hal_drivers_ubuntu.sh ./RM1066_...ffu ./extracted_apq8016
#   bash winrt-toolkit/extract_hal_drivers_ubuntu.sh /mnt/mainos ./extracted_apq8016
set -euo pipefail

if [[ $# -lt 1 ]]; then
  echo "Uso: $0 <archivo.ffu | imagen.img | carpeta_MainOS_montada> [directorio_salida]" >&2
  exit 1
fi

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
FFU_TOOL="${REPO_ROOT}/tools/ffu_extract_mainos.py"

SRC_INPUT="${1%/}"
OUT_DIR="${2:-${REPO_ROOT}/extracted_apq8016}"
HAL_OUT="${OUT_DIR}/hal_ext"
DRV_OUT="${OUT_DIR}/drivers"

if [[ -f "${SRC_INPUT}" ]]; then
  LOWER_IN="${SRC_INPUT,,}"
  if [[ "${LOWER_IN}" == *.ffu ]]; then
    echo "==> Detectado archivo Microsoft FFU: ${SRC_INPUT}"
    exec python3 "${FFU_TOOL}" "${SRC_INPUT}" --extract-hal "${OUT_DIR}"
  elif [[ "${LOWER_IN}" == *.img || "${LOWER_IN}" == *.bin || "${LOWER_IN}" == *.raw || "${LOWER_IN}" == *.vhd ]]; then
    echo "==> Detectada imagen de partición/disco raw: ${SRC_INPUT}"
    exec python3 "${FFU_TOOL}" --from-ntfs-img "${SRC_INPUT}" --extract-hal "${OUT_DIR}"
  else
    # Comprobar por firma mágica si es un FFU sin extensión .ffu
    MAGIC="$(head -c 16 "${SRC_INPUT}" 2>/dev/null | tr -d '\0' || true)"
    if [[ "${MAGIC}" == *"SignedImage"* ]]; then
      echo "==> Detectada cabecera FFU ('SignedImage') en: ${SRC_INPUT}"
      exec python3 "${FFU_TOOL}" "${SRC_INPUT}" --extract-hal "${OUT_DIR}"
    fi
    echo "ERROR: '${SRC_INPUT}' es un archivo pero no parece .ffu ni imagen raw soportada." >&2
    exit 1
  fi
fi

if [[ ! -d "${SRC_INPUT}" ]]; then
  echo "ERROR: No existe el archivo o carpeta '${SRC_INPUT}'." >&2
  exit 1
fi

# Búsqueda insensible a mayúsculas para Windows/System32 en carpeta MainOS montada
SYS32=""
for cand in \
  "${SRC_INPUT}/Windows/System32" \
  "${SRC_INPUT}/windows/system32" \
  "${SRC_INPUT}/WINDOWS/System32"; do
  if [[ -d "${cand}" ]]; then
    SYS32="${cand}"
    break
  fi
done

if [[ -z "${SYS32}" ]]; then
  echo "ERROR: No se encontró Windows/System32 dentro de '${SRC_INPUT}'." >&2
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
  echo "==> Buscando paquetes de drivers Qualcomm en ${REPO}..."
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
