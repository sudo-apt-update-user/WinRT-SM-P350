#!/usr/bin/env bash
# Instalador Directo y Permanente de Windows 8.1 RT ARM32 en la eMMC interna
# de la Samsung Galaxy Tab A 8.0 S-Pen (SM-P350 / gt5note8wifi) desde Ubuntu.
#
# SIN TWRP · SIN tarjeta microSD · SIN modificar la tabla GPT (cero riesgo de hard-brick)
#
# Cómo funciona:
#   1. Consulta vía lk2nd los tamaños reales de las particiones existentes en la eMMC:
#        - Partición ESP (por defecto: 'cache', ~200-300 MiB) -> FAT32 con bootmgfw.efi + BCD + SM_P350Diag.efi
#        - Partición Windows (por defecto: 'userdata', ~11-12 GiB) -> NTFS con Windows 8.1 RT + HAL Qualcomm
#      NUNCA toca sbl1, aboot, tz, rpm, hyp, efs ni recovery (lk2nd queda siempre como salvavidas).
#   2. Acepta .wim, .esd o .iso de Windows 8.1 RT ARM32 (si es .iso extrae sources/install.wim).
#   3. Inyecta HalExtQCTimer.dll y HalExtQCWdogTimer.dll en Windows/System32/ + plantillas INF Fase 4.
#   4. Genera el almacén \EFI\Microsoft\Boot\BCD nativamente en Ubuntu (tools/create_winrt_bcd.py)
#      con testsigning=on, nointegritychecks=on, onecpu=on (o --smp), sos=on, bootlog=yes y locate.
#   5. Empaqueta la partición NTFS como Android Sparse Image (img2simg / tools/raw2simg.py) para
#      flashear solo los GB reales de Windows por USB vía 'fastboot flash userdata'.
#   6. Flashea 'cache' (ESP) y 'userdata' (Windows 8.1 RT) sobre la eMMC interna.
#      Opcionalmente arranca UEFI en RAM (--boot-test) para validar antes de flashear 'boot'.
#
# Uso:
#   sudo bash winrt-toolkit/install_winrt_emmc_ubuntu.sh \
#     --source /ruta/a/Windows8.1RT_ARM.iso_o_install.wim \
#     --hal-dir ./extracted_apq8016/hal_ext \
#     [--wim-index 1] [--esp-part cache] [--win-part userdata] \
#     [--smp] [--disk-guid GUID --esp-part-guid GUID --win-part-guid GUID] \
#     [--build-only --esp-mb 200 --win-mb 6144] [--yes]
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

SOURCE_PATH=""
WIM_INDEX="1"
HAL_DIR=""
DIAG_EFI=""
ESP_PART="cache"
WIN_PART="userdata"
WORK_DIR="${ROOT_DIR}/work_emmc"
SMP_MODE=0
BUILD_ONLY=0
SKIP_BACKUP=0
BOOT_TEST=0
FORCE_YES=0
OVERRIDE_ESP_MB=""
OVERRIDE_WIN_MB=""
DISK_GUID=""
ESP_PART_GUID=""
WIN_PART_GUID=""

usage() {
  cat <<'EOF'
Uso: sudo bash winrt-toolkit/install_winrt_emmc_ubuntu.sh [opciones]

Opciones obligatorias:
  --source RUTA           Archivo Windows 8.1 RT ARM32 (.wim, .esd o .iso)

Opciones principales:
  --wim-index N           Índice dentro del WIM/ESD (por defecto: 1)
  --hal-dir DIR           Carpeta con HalExtQCTimer.dll y HalExtQCWdogTimer.dll
  --drivers-dir DIR       Carpeta opcional con drivers Qualcomm (.sys/.inf/.cat)
  --override-sdbus        Reemplazar sdbus.sys/sdstor.sys desde --drivers-dir
  --diag-efi RUTA         Ruta a SM_P350Diag.efi (se autodetecta en prebuilt/ o out/)
  --esp-part NOMBRE       Partición eMMC para ESP FAT32 (por defecto: cache)
  --win-part NOMBRE       Partición eMMC para Windows NTFS (por defecto: userdata)
  --work-dir DIR          Carpeta temporal de construcción (por defecto: ./work_emmc)
  --smp                   Desactivar onecpu en BCD (usar 4 núcleos; para primera prueba dejar UP)
  --disk-guid GUID        GPT Disk GUID (opcional; por defecto BCD usa modo locate automático)
  --esp-part-guid GUID    GPT Unique GUID de la partición ESP (opcional)
  --win-part-guid GUID    GPT Unique GUID de la partición Windows (opcional)
  --build-only            Solo construir esp-cache.img y winrt-userdata.simg sin flashear USB
  --esp-mb N              Tamaño ESP en MiB (solo con --build-only o para limitar tamaño)
  --win-mb N              Tamaño Windows NTFS en MiB (solo con --build-only o para limitar tamaño)
  --skip-backup           Omitir respaldo automático de boot/efs antes de flashear
  --boot-test             Al terminar el flasheo, arrancar UEFI en RAM (fastboot boot)
  --yes                   Omitir confirmación interactiva
EOF
  exit 1
}

DRIVERS_DIR=""
OVERRIDE_SDBUS=0

while [[ $# -gt 0 ]]; do
  case "$1" in
    --source|--wim)   SOURCE_PATH="$2"; shift 2 ;;
    --wim-index)      WIM_INDEX="$2"; shift 2 ;;
    --hal-dir)        HAL_DIR="$2"; shift 2 ;;
    --drivers-dir)    DRIVERS_DIR="$2"; shift 2 ;;
    --override-sdbus) OVERRIDE_SDBUS=1; shift ;;
    --diag-efi)       DIAG_EFI="$2"; shift 2 ;;
    --esp-part)       ESP_PART="$2"; shift 2 ;;
    --win-part)       WIN_PART="$2"; shift 2 ;;
    --work-dir)       WORK_DIR="$2"; shift 2 ;;
    --smp)            SMP_MODE=1; shift ;;
    --disk-guid)      DISK_GUID="$2"; shift 2 ;;
    --esp-part-guid)  ESP_PART_GUID="$2"; shift 2 ;;
    --win-part-guid)  WIN_PART_GUID="$2"; shift 2 ;;
    --build-only)     BUILD_ONLY=1; shift ;;
    --esp-mb)         OVERRIDE_ESP_MB="$2"; shift 2 ;;
    --win-mb)         OVERRIDE_WIN_MB="$2"; shift 2 ;;
    --skip-backup)    SKIP_BACKUP=1; shift ;;
    --boot-test)      BOOT_TEST=1; shift ;;
    --yes)            FORCE_YES=1; shift ;;
    *) echo "Opción desconocida: $1" >&2; usage ;;
  esac
done

[[ -n "${SOURCE_PATH}" ]] || usage
[[ "$(id -u)" -eq 0 ]] || { echo "ERROR: Ejecuta este script con sudo (necesita mount NTFS/FAT32)." >&2; exit 1; }
[[ -f "${SOURCE_PATH}" ]] || { echo "ERROR: No existe el archivo '${SOURCE_PATH}'." >&2; exit 1; }

# Lista blanca estricta de particiones permitidas (NUNCA tocar bootloaders ni EFS)
case "${ESP_PART}" in
  cache|system) ;;
  *) echo "ERROR DE SEGURIDAD: Partición ESP '${ESP_PART}' bloqueada (solo cache o system)." >&2; exit 1 ;;
esac
case "${WIN_PART}" in
  userdata|system) ;;
  *) echo "ERROR DE SEGURIDAD: Partición Windows '${WIN_PART}' bloqueada (solo userdata o system)." >&2; exit 1 ;;
esac
if [[ "${ESP_PART}" == "${WIN_PART}" ]]; then
  echo "ERROR: ESP y Windows no pueden usar la misma partición ('${ESP_PART}')." >&2
  exit 1
fi

for tool in mkfs.vfat mkfs.ntfs wimapply python3 truncate mount umount; do
  command -v "${tool}" >/dev/null 2>&1 || {
    echo "ERROR: Falta '${tool}'. Ejecuta primero: bash scripts/setup_ubuntu_host.sh" >&2
    exit 1
  }
done
if [[ "${BUILD_ONLY}" -ne 1 ]]; then
  command -v fastboot >/dev/null 2>&1 || {
    echo "ERROR: Falta 'fastboot'. Ejecuta primero: bash scripts/setup_ubuntu_host.sh" >&2
    exit 1
  }
fi

# Resolver rutas relativas (p. ej. './extracted_apq8016/hal_ext' cuando pkexec cambia el CWD a /root)
if [[ -n "${HAL_DIR}" && "${HAL_DIR}" != /* && ! -d "${HAL_DIR}" && -d "${ROOT_DIR}/${HAL_DIR#./}" ]]; then
  HAL_DIR="${ROOT_DIR}/${HAL_DIR#./}"
fi
if [[ -n "${DIAG_EFI}" && "${DIAG_EFI}" != /* && ! -f "${DIAG_EFI}" && -f "${ROOT_DIR}/${DIAG_EFI#./}" ]]; then
  DIAG_EFI="${ROOT_DIR}/${DIAG_EFI#./}"
fi

if [[ -z "${DIAG_EFI}" ]]; then
  for cand in "${ROOT_DIR}/prebuilt/SM_P350Diag.efi" "${ROOT_DIR}/out/SM_P350Diag.efi"; do
    if [[ -f "${cand}" ]]; then
      DIAG_EFI="${cand}"
      break
    fi
  done
fi

query_lk2nd_partitions() {
  # Consulta 'fastboot getvar all' (con fallback a getvar individual) y parsea de forma segura
  # los tamaños hexadecimales que lk2nd formatea como "\t 0x%llx" (con TAB + espacio)
  # y resuelve nombres de partición sin sensibilidad a mayúsculas (cache/CACHE, userdata/USERDATA).
  local req_esp="$1"
  local req_win="$2"
  local all_out
  all_out="$(fastboot getvar all 2>&1 || true)"
  if ! grep -qi "partition-size:" <<<"${all_out}"; then
    all_out+=$'\n'"$(fastboot getvar "partition-size:${req_esp}" 2>&1 || true)"
    all_out+=$'\n'"$(fastboot getvar "partition-size:${req_esp^^}" 2>&1 || true)"
    all_out+=$'\n'"$(fastboot getvar "partition-size:${req_win}" 2>&1 || true)"
    all_out+=$'\n'"$(fastboot getvar "partition-size:${req_win^^}" 2>&1 || true)"
    all_out+=$'\n'"$(fastboot getvar "max-download-size" 2>&1 || true)"
  fi

  python3 -c '
import re, sys

req_esp = sys.argv[1].lower()
req_win = sys.argv[2].lower()
text = sys.stdin.read()

def parse_num(s: str) -> int:
    s = re.sub(r"\s+", "", s or "")
    if not s:
        return 0
    try:
        if s.lower().startswith("0x"):
            return int(s, 16)
        if re.fullmatch(r"[0-9]+", s):
            return int(s, 10)
        if re.fullmatch(r"[0-9a-fA-F]+", s):
            return int(s, 16)
    except ValueError:
        pass
    return 0

parts = {}
for m in re.finditer(r"partition-size:([^:\r\n]+?)\s*:\s*([^\r\n]+)", text, re.IGNORECASE):
    pname = m.group(1).strip()
    pval = parse_num(m.group(2))
    if pval > 0:
        parts[pname.lower()] = (pname, pval)

dl_bytes = 0
m_dl = re.search(r"max-download-size\s*:\s*([^\r\n]+)", text, re.IGNORECASE)
if m_dl:
    dl_bytes = parse_num(m_dl.group(1))

esp_real, esp_sz = parts.get(req_esp, (sys.argv[1], 0))
win_real, win_sz = parts.get(req_win, (sys.argv[2], 0))

print(f"{esp_real}\t{esp_sz}\t{win_real}\t{win_sz}\t{dl_bytes}")
' "${req_esp}" "${req_win}" <<<"${all_out}"
}

ESP_BYTES=0
WIN_BYTES=0
MAX_DL_BYTES=$((128 * 1024 * 1024))

if [[ "${BUILD_ONLY}" -ne 1 ]]; then
  echo "==> [1/7] Detectando SM-P350 en modo lk2nd Fastboot y leyendo tamaños reales de la eMMC..."
  FB_DEV="$(fastboot devices 2>/dev/null | head -n1 || true)"
  if [[ -z "${FB_DEV}" ]]; then
    echo "ERROR: SM-P350 no detectada en Fastboot. Entra a lk2nd (Power + Vol+ + Home) y conecta el USB." >&2
    exit 1
  fi
  echo "  [+] Tablet detectada: ${FB_DEV}"

  IFS=$'\t' read -r REAL_ESP_PART ESP_BYTES REAL_WIN_PART WIN_BYTES DL_BYTES < <(query_lk2nd_partitions "${ESP_PART}" "${WIN_PART}")
  ESP_PART="${REAL_ESP_PART}"
  WIN_PART="${REAL_WIN_PART}"
  if [[ "${DL_BYTES:-0}" -gt $((16 * 1024 * 1024)) ]]; then
    MAX_DL_BYTES="${DL_BYTES}"
  fi
  echo "  [+] Partición ESP detectada : ${ESP_PART} ($(( ESP_BYTES / 1024 / 1024 )) MiB)"
  echo "  [+] Partición WinRT detectada: ${WIN_PART} ($(( WIN_BYTES / 1024 / 1024 )) MiB) | max-download-size=$(( MAX_DL_BYTES / 1024 / 1024 )) MiB"

  if [[ "${ESP_BYTES}" -lt $((32 * 1024 * 1024)) ]]; then
    echo "ERROR: No se pudo leer un tamaño válido (>= 32 MiB) para '${ESP_PART}' (${ESP_BYTES} bytes)." >&2
    echo "       Ejecuta 'fastboot getvar all' para verificar el nombre exacto de las particiones." >&2
    exit 1
  fi
  if [[ "${WIN_BYTES}" -lt $((4096 * 1024 * 1024)) ]]; then
    echo "ERROR: La partición '${WIN_PART}' mide menos de 4 GiB (${WIN_BYTES} bytes). Windows 8.1 RT necesita >= 5 GiB." >&2
    exit 1
  fi
else
  echo "==> [1/7] Modo --build-only (sin conexión USB a la tablet)..."
  ESP_BYTES=$(( ${OVERRIDE_ESP_MB:-200} * 1024 * 1024 ))
  WIN_BYTES=$(( ${OVERRIDE_WIN_MB:-8192} * 1024 * 1024 ))
fi

# Permitir acotar tamaño (nunca superar el tamaño real de la partición en eMMC)
if [[ -n "${OVERRIDE_ESP_MB}" ]]; then
  REQ=$(( OVERRIDE_ESP_MB * 1024 * 1024 ))
  if [[ "${REQ}" -le "${ESP_BYTES}" ]]; then
    ESP_BYTES="${REQ}"
  fi
fi
if [[ -n "${OVERRIDE_WIN_MB}" ]]; then
  REQ=$(( OVERRIDE_WIN_MB * 1024 * 1024 ))
  if [[ "${REQ}" -le "${WIN_BYTES}" ]]; then
    WIN_BYTES="${REQ}"
  fi
fi

# Alinear a 4096 bytes hacia abajo y limitar ESP FAT32 a 256 MiB si cache fuese enorme
if [[ "${ESP_BYTES}" -gt $((256 * 1024 * 1024)) ]]; then
  ESP_BYTES=$((256 * 1024 * 1024))
fi
ESP_BYTES=$(( (ESP_BYTES / 4096) * 4096 ))
WIN_BYTES=$(( (WIN_BYTES / 4096) * 4096 ))

ESP_MIB=$(( ESP_BYTES / 1024 / 1024 ))
WIN_MIB=$(( WIN_BYTES / 1024 / 1024 ))

echo "===================================================================="
echo " Plan de Instalación Permanente en eMMC SM-P350 (SIN TWRP / SIN SD)"
echo "===================================================================="
echo "  Fuente WinRT   : ${SOURCE_PATH} (índice ${WIM_INDEX})"
echo "  HAL Qualcomm   : ${HAL_DIR:-<ninguna — recuerda inyectar HalExtQCTimer/Wdog>}"
echo "  Partición ESP  : ${ESP_PART} -> ${ESP_MIB} MiB FAT32 (BCD + bootmgfw.efi + SM_P350Diag.efi)"
echo "  Partición WinRT: ${WIN_PART} -> ${WIN_MIB} MiB NTFS  (Windows 8.1 RT ARM32)"
echo "  Perfil BCD     : $( [[ "${SMP_MODE}" -eq 1 ]] && echo "SMP (4 núcleos)" || echo "UP (onecpu=on, recomendado)" )"
echo "  Particiones protegidas: sbl1, aboot, tz, efs, recovery (lk2nd) INTACTAS"
echo "===================================================================="

if [[ "${BUILD_ONLY}" -ne 1 && "${FORCE_YES}" -ne 1 ]]; then
  read -r -p "Escribe exactamente 'EMMC' para construir y flashear en ${ESP_PART}+${WIN_PART}: " CONFIRM
  [[ "${CONFIRM}" == "EMMC" ]] || { echo "Cancelado por el usuario."; exit 1; }
fi

mkdir -p "${WORK_DIR}"
MNT_ROOT="$(mktemp -d /tmp/smp350_emmc.XXXXXX)"
MNT_ESP="${MNT_ROOT}/esp"
MNT_WIN="${MNT_ROOT}/win"
MNT_ISO="${MNT_ROOT}/iso"
mkdir -p "${MNT_ESP}" "${MNT_WIN}" "${MNT_ISO}"

cleanup() {
  sync || true
  mountpoint -q "${MNT_ESP}" && umount "${MNT_ESP}" || true
  mountpoint -q "${MNT_WIN}" && umount "${MNT_WIN}" || true
  mountpoint -q "${MNT_ISO}" && umount "${MNT_ISO}" || true
  rm -rf "${MNT_ROOT}" 2>/dev/null || true
}
trap cleanup EXIT

# Verificar espacio libre en disco Ubuntu antes de crear el archivo sparse
FREE_KB="$(df -Pk "${WORK_DIR}" | awk 'NR==2{print $4}')"
if [[ "${FREE_KB}" -lt $((4 * 1024 * 1024)) ]]; then
  echo "ERROR: Poco espacio libre en ${WORK_DIR} (< 4 GiB libres). Libera espacio antes de continuar." >&2
  exit 1
fi

WIN_RAW="${WORK_DIR}/winrt-${WIN_PART}.raw"
WIN_SIMG="${WORK_DIR}/winrt-${WIN_PART}.simg"
ESP_IMG="${WORK_DIR}/esp-${ESP_PART}.img"
ESP_SIMG="${WORK_DIR}/esp-${ESP_PART}.simg"
rm -f "${WIN_RAW}" "${WIN_SIMG}" "${ESP_IMG}" "${ESP_SIMG}"

echo "==> [2-4/7] Aplicando install.wim + inyectando HAL/drivers Qualcomm y parcheando SYSTEM (deploy_winrt_image.py)..."
DEPLOY_ARGS=(
  --source "${SOURCE_PATH}"
  --index "${WIM_INDEX}"
  --raw-out "${WIN_RAW}"
  --size-bytes "${WIN_BYTES}"
  --repo-root "${ROOT_DIR}"
)
[[ -n "${HAL_DIR}" ]] && DEPLOY_ARGS+=( --hal-dir "${HAL_DIR}" )
[[ -n "${DRIVERS_DIR}" ]] && DEPLOY_ARGS+=( --drivers-dir "${DRIVERS_DIR}" )
[[ -d "${ROOT_DIR}/winrt-toolkit/inf-templates" ]] && DEPLOY_ARGS+=( --inf-templates "${ROOT_DIR}/winrt-toolkit/inf-templates" )
[[ "${OVERRIDE_SDBUS}" -eq 1 ]] && DEPLOY_ARGS+=( --override-sdbus )

python3 "${ROOT_DIR}/tools/deploy_winrt_image.py" "${DEPLOY_ARGS[@]}"

# Montar WIN_RAW en solo lectura para extraer bootmgfw.efi, Fonts y Resources hacia la ESP
mount -o loop,ro -t ntfs-3g "${WIN_RAW}" "${MNT_WIN}" 2>/dev/null || mount -o loop,ro "${WIN_RAW}" "${MNT_WIN}"

echo "==> [5/7] Construyendo volumen ESP FAT32 (${ESP_MIB} MiB) con bootmgfw.efi y BCD nativo..."
truncate -s "${ESP_BYTES}" "${ESP_IMG}"
mkfs.vfat -F 32 -n "SMP350_ESP" "${ESP_IMG}" >/dev/null
mount -o loop -t vfat "${ESP_IMG}" "${MNT_ESP}"

mkdir -p "${MNT_ESP}/EFI/Boot" "${MNT_ESP}/EFI/Microsoft/Boot/Fonts" "${MNT_ESP}/EFI/Microsoft/Boot/Resources"

BOOTMGFW_SRC="$(find "${MNT_WIN}" -maxdepth 4 -type f -ipath "${MNT_WIN}/windows/boot/efi/bootmgfw.efi" | head -n1 || true)"
if [[ -n "${BOOTMGFW_SRC}" && -f "${BOOTMGFW_SRC}" ]]; then
  cp -f "${BOOTMGFW_SRC}" "${MNT_ESP}/EFI/Microsoft/Boot/bootmgfw.efi"
  cp -f "${BOOTMGFW_SRC}" "${MNT_ESP}/EFI/Boot/bootarm.efi"
  echo "  [+] Copiado bootmgfw.efi y bootarm.efi desde ${BOOTMGFW_SRC#${MNT_WIN}/}"
else
  echo "  [WARN] No se encontró Windows/Boot/EFI/bootmgfw.efi dentro del WIM."
fi

WIN_FONTS="$(find "${MNT_WIN}" -maxdepth 3 -type d -ipath "${MNT_WIN}/windows/boot/fonts" | head -n1 || true)"
if [[ -n "${WIN_FONTS}" && -d "${WIN_FONTS}" ]]; then
  cp -rf "${WIN_FONTS}/"* "${MNT_ESP}/EFI/Microsoft/Boot/Fonts/" 2>/dev/null || true
fi
WIN_RES="$(find "${MNT_WIN}" -maxdepth 3 -type d -ipath "${MNT_WIN}/windows/boot/resources" | head -n1 || true)"
if [[ -n "${WIN_RES}" && -d "${WIN_RES}" ]]; then
  cp -rf "${WIN_RES}/"* "${MNT_ESP}/EFI/Microsoft/Boot/Resources/" 2>/dev/null || true
fi
if [[ -n "${DIAG_EFI}" && -f "${DIAG_EFI}" ]]; then
  cp -f "${DIAG_EFI}" "${MNT_ESP}/SM_P350Diag.efi"
  echo "  [+] Copiado SM_P350Diag.efi -> ESP"
fi

BCD_ARGS=( -o "${MNT_ESP}/EFI/Microsoft/Boot/BCD" )
if [[ "${SMP_MODE}" -eq 1 ]]; then
  BCD_ARGS+=( --smp )
fi
if [[ -n "${DISK_GUID}" && -n "${WIN_PART_GUID}" ]]; then
  BCD_ARGS+=( --disk-guid "${DISK_GUID}" --win-part-guid "${WIN_PART_GUID}" )
  if [[ -n "${ESP_PART_GUID}" ]]; then
    BCD_ARGS+=( --esp-part-guid "${ESP_PART_GUID}" )
  fi
fi
python3 "${ROOT_DIR}/tools/create_winrt_bcd.py" "${BCD_ARGS[@]}"

cat > "${MNT_ESP}/startup.nsh" <<'EOF'
@echo -off
echo ===================================================================
echo  SM-P350 (gt5note8wifi / APQ8016) eMMC ESP — Windows 8.1 RT
echo ===================================================================
if exist fs0:\SM_P350Diag.efi then
  fs0:\SM_P350Diag.efi
endif
echo.
echo NOTA: Arranca Windows 8.1 RT desde el Boot Manager UEFI (reiniciando),
echo       NO desde UEFI Shell, para evitar el error 0x5C en APQ8016.
EOF

sync
umount "${MNT_ESP}"
umount "${MNT_WIN}"

echo "==> [6/7] Convirtiendo volúmenes ESP y NTFS a Android Sparse Image para flasheo rápido por USB..."
if command -v img2simg >/dev/null 2>&1; then
  img2simg "${ESP_IMG}" "${ESP_SIMG}"
  img2simg "${WIN_RAW}" "${WIN_SIMG}"
  echo "  [+] ESP sparse  : $(du -h "${ESP_SIMG}" | awk '{print $1}') (desde ${ESP_MIB} MiB raw)"
  echo "  [+] WinRT sparse: $(du -h "${WIN_SIMG}" | awk '{print $1}') (desde ${WIN_MIB} MiB raw)"
else
  python3 "${ROOT_DIR}/tools/raw2simg.py" "${ESP_IMG}" "${ESP_SIMG}"
  python3 "${ROOT_DIR}/tools/raw2simg.py" "${WIN_RAW}" "${WIN_SIMG}"
fi
# Liberar el archivo raw gigante tras generar los .simg
rm -f "${WIN_RAW}"

if [[ "${BUILD_ONLY}" -eq 1 ]]; then
  echo ""
  echo "===================================================================="
  echo " Imágenes eMMC construidas (--build-only):"
  echo "   ESP  : ${ESP_SIMG} ($(du -h "${ESP_SIMG}" | awk '{print $1}'))"
  echo "   WinRT: ${WIN_SIMG} ($(du -h "${WIN_SIMG}" | awk '{print $1}'))"
  echo "===================================================================="
  exit 0
fi

if [[ "${SKIP_BACKUP}" -ne 1 ]]; then
  if [[ ! -d "${ROOT_DIR}/backups" ]] || [[ -z "$(ls -A "${ROOT_DIR}/backups" 2>/dev/null || true)" ]]; then
    echo "==> [6b/7] Creando respaldo automático obligatorio de boot/efs/param antes de flashear..."
    bash "${ROOT_DIR}/winrt-toolkit/backup_emmc_ubuntu.sh" || echo "  [WARN] Respaldo parcial; continuando."
  fi
fi

CHUNK_MB=$(( MAX_DL_BYTES / 1024 / 1024 ))
if [[ "${CHUNK_MB}" -gt 128 ]]; then
  CHUNK_MB=128
elif [[ "${CHUNK_MB}" -lt 32 ]]; then
  CHUNK_MB=32
fi

echo "==> [7/7] Flasheando directamente en la eMMC interna vía lk2nd Fastboot..."
echo "  -> Flasheando ESP FAT32 sparse en '${ESP_PART}'..."
fastboot -S "${CHUNK_MB}M" flash "${ESP_PART}" "${ESP_SIMG}"

echo "  -> Flasheando Windows 8.1 RT NTFS sparse en '${WIN_PART}' (bloques de ${CHUNK_MB}M)..."
fastboot -S "${CHUNK_MB}M" flash "${WIN_PART}" "${WIN_SIMG}"

echo ""
echo "===================================================================="
echo " ¡Windows 8.1 RT escrito en la eMMC interna de tu SM-P350!"
echo "   ESP FAT32 : partición '${ESP_PART}' (${ESP_MIB} MiB)"
echo "   WinRT NTFS: partición '${WIN_PART}' (${WIN_MIB} MiB)"
echo "   Android BOOT y lk2nd RECOVERY siguen intactos."
echo "===================================================================="

if [[ "${BOOT_TEST}" -eq 1 ]]; then
  UEFI_IMG="${ROOT_DIR}/prebuilt/uefi-sm-p350-up-release.img"
  [[ "${SMP_MODE}" -eq 1 ]] && UEFI_IMG="${ROOT_DIR}/prebuilt/uefi-sm-p350-smp-release.img"
  [[ -f "${UEFI_IMG}" ]] || UEFI_IMG="${ROOT_DIR}/out/$(basename "${UEFI_IMG}")"
  if [[ -f "${UEFI_IMG}" ]]; then
    echo "==> Arrancando UEFI en RAM para probar Windows 8.1 RT desde eMMC..."
    fastboot boot "${UEFI_IMG}"
  fi
else
  echo "Siguiente paso seguro:"
  echo "  1) Prueba arrancar en RAM: fastboot boot prebuilt/uefi-sm-p350-up-release.img"
  echo "  2) Cuando Windows 8.1 RT arranque bien, hazlo permanente con:"
  echo "       fastboot flash boot prebuilt/uefi-sm-p350-up-release.img"
  echo "     (lk2nd queda siempre en RECOVERY con Power + Vol+ + Home)."
fi
