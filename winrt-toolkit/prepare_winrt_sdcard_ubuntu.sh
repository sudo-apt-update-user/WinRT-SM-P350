#!/usr/bin/env bash
# Prepara una tarjeta microSD GPT (ESP FAT32 + Windows 8.1 RT ARM32 NTFS) desde Ubuntu Linux.
#
# Qué automatiza este script en Ubuntu:
#   1. Crea tabla GPT limpia en la microSD:
#        - Partición 1: 256 MiB FAT32 ESP (EF00, SMP350_ESP)
#        - Partición 2: Resto del disco NTFS (0700, WinRT_P350)
#   2. Aplica tu imagen Windows 8.1 RT ARM32 (.wim) a la partición NTFS con wimapply (wimtools).
#   3. Inyecta HalExtQCTimer.dll / HalExtQCWdogTimer.dll (desde --hal-dir) en Windows/System32.
#   4. Instala bootmgfw.efi, bootarm.efi, fuentes EFI, SM_P350Diag.efi y startup.nsh en la ESP.
#   5. Muestra los GUIDs GPT exactos para completar/validar el almacén BCD.
#
# Uso:
#   sudo bash winrt-toolkit/prepare_winrt_sdcard_ubuntu.sh \
#     --device /dev/sdX \
#     --wim ./install_win81rt_arm.wim \
#     --wim-index 1 \
#     --hal-dir ./extracted_apq8016/hal_ext \
#     --diag-efi ./out/SM_P350Diag.efi
set -euo pipefail

DEVICE=""
WIM_PATH=""
WIM_INDEX="1"
HAL_DIR=""
DIAG_EFI=""
FORCE_YES=0

usage() {
  cat <<'EOF'
Uso: sudo bash winrt-toolkit/prepare_winrt_sdcard_ubuntu.sh [opciones]

Opciones obligatorias:
  --device /dev/sdX       Dispositivo de bloque de la tarjeta microSD (¡se borrará completo!)
  --wim ruta/install.wim  Imagen Windows 8.1 RT ARM32 (.wim o .esd soportado por wimlib)

Opciones adicionales:
  --wim-index N           Índice dentro del WIM (por defecto: 1)
  --hal-dir DIR           Carpeta con HalExtQCTimer.dll y HalExtQCWdogTimer.dll
  --diag-efi RUTA         Ruta a out/SM_P350Diag.efi
  --yes                   Omitir confirmación interactiva
EOF
  exit 1
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --device)    DEVICE="$2"; shift 2 ;;
    --wim)       WIM_PATH="$2"; shift 2 ;;
    --wim-index) WIM_INDEX="$2"; shift 2 ;;
    --hal-dir)   HAL_DIR="$2"; shift 2 ;;
    --diag-efi)  DIAG_EFI="$2"; shift 2 ;;
    --yes)       FORCE_YES=1; shift ;;
    *)           echo "Opción desconocida: $1" >&2; usage ;;
  esac
done

[[ -n "${DEVICE}" && -n "${WIM_PATH}" ]] || usage
[[ "$(id -u)" -eq 0 ]] || { echo "ERROR: Ejecuta este script con sudo." >&2; exit 1; }
[[ -b "${DEVICE}" ]] || { echo "ERROR: '${DEVICE}' no es un dispositivo de bloque válido." >&2; exit 1; }
[[ -f "${WIM_PATH}" ]] || { echo "ERROR: No existe el WIM '${WIM_PATH}'." >&2; exit 1; }

for tool in sgdisk partprobe mkfs.vfat mkfs.ntfs wimapply lsblk findmnt; do
  command -v "${tool}" >/dev/null 2>&1 || {
    echo "ERROR: Falta '${tool}'. Ejecuta primero: bash scripts/setup_ubuntu_host.sh" >&2
    exit 1
  }
done

# Protección: impedir borrar el disco que aloja /
ROOT_SRC="$(findmnt -no SOURCE /)"
ROOT_DISK="/dev/$(lsblk -no PKNAME "${ROOT_SRC}" 2>/dev/null | head -n1 || true)"
if [[ "${DEVICE}" == "${ROOT_DISK}" || "${DEVICE}" == "${ROOT_SRC}" ]]; then
  echo "ERROR CRÍTICO: '${DEVICE}' es el disco del sistema Ubuntu ('/'). Abortando." >&2
  exit 1
fi

echo "=================================================================="
echo " Dispositivo seleccionado (SE BORRARÁ POR COMPLETO): ${DEVICE}"
echo "=================================================================="
lsblk -o NAME,SIZE,TYPE,RM,MODEL,TRAN,MOUNTPOINTS "${DEVICE}"
echo ""
if [[ "${FORCE_YES}" -ne 1 ]]; then
  read -r -p "Escribe exactamente 'BORRAR' para continuar en ${DEVICE}: " CONFIRM
  [[ "${CONFIRM}" == "BORRAR" ]] || { echo "Cancelado por el usuario."; exit 1; }
fi

# Desmontar particiones montadas del dispositivo
echo "==> [1/6] Desmontando particiones existentes de ${DEVICE}..."
for mp in $(lsblk -ln -o MOUNTPOINT "${DEVICE}" | awk 'NF'); do
  umount "${mp}"
done

# Determinar sufijo de partición (/dev/sdX1 vs /dev/mmcblk0p1)
if [[ "${DEVICE}" =~ (mmcblk|nvme|loop) ]]; then
  P1="${DEVICE}p1"
  P2="${DEVICE}p2"
else
  P1="${DEVICE}1"
  P2="${DEVICE}2"
fi

echo "==> [2/6] Creando tabla GPT (256 MiB ESP FAT32 + resto NTFS)..."
sgdisk --zap-all "${DEVICE}"
sgdisk \
  --new=1:2048:+256M --typecode=1:EF00 --change-name=1:"SMP350_ESP" \
  --new=2:0:0        --typecode=2:0700 --change-name=2:"WinRT_P350" \
  "${DEVICE}"
partprobe "${DEVICE}"
udevadm settle
sleep 1

mkfs.vfat -F 32 -n "SMP350_ESP" "${P1}"
mkfs.ntfs -f -L "WinRT_P350" "${P2}"

MNT_ROOT="$(mktemp -d /tmp/smp350_mnt.XXXXXX)"
MNT_ESP="${MNT_ROOT}/esp"
MNT_WIN="${MNT_ROOT}/win"
mkdir -p "${MNT_ESP}" "${MNT_WIN}"

cleanup() {
  sync || true
  mountpoint -q "${MNT_ESP}" && umount "${MNT_ESP}" || true
  mountpoint -q "${MNT_WIN}" && umount "${MNT_WIN}" || true
  rmdir "${MNT_ESP}" "${MNT_WIN}" "${MNT_ROOT}" 2>/dev/null || true
}
trap cleanup EXIT

echo "==> [3/6] Aplicando imagen Windows 8.1 RT ARM32 (${WIM_PATH}, índice ${WIM_INDEX}) -> ${P2}..."
# wimapply directo al dispositivo NTFS preserva ACLs, symlinks y reparse points de Windows
wimapply "${WIM_PATH}" "${WIM_INDEX}" "${P2}"

echo "==> [4/6] Montando particiones e inyectando extensiones HAL Qualcomm..."
mount -t vfat "${P1}" "${MNT_ESP}"
mount -t ntfs-3g "${P2}" "${MNT_WIN}"

SYS32="${MNT_WIN}/Windows/System32"
[[ -d "${SYS32}" ]] || { echo "ERROR: No se encontró ${SYS32} tras aplicar el WIM." >&2; exit 1; }

if [[ -n "${HAL_DIR}" && -d "${HAL_DIR}" ]]; then
  for req in HalExtQCTimer.dll HalExtQCWdogTimer.dll; do
    if [[ -f "${HAL_DIR}/${req}" ]]; then
      cp -f "${HAL_DIR}/${req}" "${SYS32}/${req}"
      echo "  [+] Inyectado ${req} -> Windows/System32/"
    else
      echo "  [WARN] Falta ${req} en ${HAL_DIR} (puede provocar BSOD 0x5C en el primer arranque)"
    fi
  done
  shopt -s nullglob
  for extra in "${HAL_DIR}"/HalExt*.dll; do
    base="$(basename "${extra}")"
    if [[ ! -f "${SYS32}/${base}" ]]; then
      cp -f "${extra}" "${SYS32}/${base}"
      echo "  [+] Inyectado extra ${base}"
    fi
  done
  shopt -u nullglob
else
  echo "  [WARN] No se pasó --hal-dir. Recuerda copiar HalExtQCTimer.dll y HalExtQCWdogTimer.dll a Windows/System32/."
fi

echo "==> [5/6] Copiando cargador UEFI ARM32 (\EFI\Microsoft\Boot\bootmgfw.efi y \EFI\Boot\bootarm.efi)..."
mkdir -p "${MNT_ESP}/EFI/Boot" "${MNT_ESP}/EFI/Microsoft/Boot/Fonts" "${MNT_ESP}/EFI/Microsoft/Boot/Resources"

BOOTMGFW_SRC="${MNT_WIN}/Windows/Boot/EFI/bootmgfw.efi"
if [[ -f "${BOOTMGFW_SRC}" ]]; then
  cp -f "${BOOTMGFW_SRC}" "${MNT_ESP}/EFI/Microsoft/Boot/bootmgfw.efi"
  cp -f "${BOOTMGFW_SRC}" "${MNT_ESP}/EFI/Boot/bootarm.efi"
  echo "  [+] Copiado bootmgfw.efi y fallback bootarm.efi"
else
  echo "  [WARN] No se encontró ${BOOTMGFW_SRC} dentro del WIM."
fi

if [[ -d "${MNT_WIN}/Windows/Boot/Fonts" ]]; then
  cp -rf "${MNT_WIN}/Windows/Boot/Fonts/"* "${MNT_ESP}/EFI/Microsoft/Boot/Fonts/" 2>/dev/null || true
fi
if [[ -d "${MNT_WIN}/Windows/Boot/Resources" ]]; then
  cp -rf "${MNT_WIN}/Windows/Boot/Resources/"* "${MNT_ESP}/EFI/Microsoft/Boot/Resources/" 2>/dev/null || true
fi

if [[ -n "${DIAG_EFI}" && -f "${DIAG_EFI}" ]]; then
  cp -f "${DIAG_EFI}" "${MNT_ESP}/SM_P350Diag.efi"
  echo "  [+] Copiado SM_P350Diag.efi -> ESP"
fi

cat > "${MNT_ESP}/startup.nsh" <<'EOF'
@echo -off
echo ===================================================================
echo  SM-P350 (gt5note8wifi / APQ8016) Windows 8.1 RT UEFI Startup
echo ===================================================================
if exist fs0:\SM_P350Diag.efi then
  fs0:\SM_P350Diag.efi
endif
echo.
echo Launching Windows Boot Manager in 3 seconds (press ESC for UEFI Shell)...
stall 3000000
if exist fs0:\EFI\Microsoft\Boot\bootmgfw.efi then
  fs0:\EFI\Microsoft\Boot\bootmgfw.efi
endif
if exist fs0:\EFI\Boot\bootarm.efi then
  fs0:\EFI\Boot\bootarm.efi
endif
EOF

echo "==> [6/6] Resumen GPT y paso final para el almacén BCD..."
DISK_GUID="$(sgdisk -p "${DEVICE}" | awk '/Disk identifier/{print $4}')"
PART2_GUID="$(sgdisk -i 2 "${DEVICE}" | awk '/Partition unique GUID/{print $4}')"
sync

cat <<EOF

====================================================================
 microSD preparada en Ubuntu: ${DEVICE}
====================================================================
  ESP FAT32   : ${P1}  (label SMP350_ESP)
  Windows NTFS: ${P2}  (label WinRT_P350)
  Disk GUID   : ${DISK_GUID}
  Win PartGUID: ${PART2_GUID}

IMPORTANTE — Último paso pendiente para el archivo \EFI\Microsoft\Boot\BCD:
  Linux no incluye bcdboot.exe/bcdedit.exe nativo. Para generar el almacén
  BCD válido con testsigning=on, nointegritychecks=on y onecpu=on (y, en
  Fase 4, inyectar drivers con DISM /Add-Driver), conecta esta microSD a
  una VM ligera de Windows/WinPE en Ubuntu (QEMU/Virt-Manager) o un PC con
  Windows y ejecuta en PowerShell Administrador (con letras S: y W:):

    bcdboot W:\Windows /s S: /f UEFI
    bcdedit /store S:\EFI\Microsoft\Boot\BCD /set {bootmgr} nointegritychecks on
    bcdedit /store S:\EFI\Microsoft\Boot\BCD /set {bootmgr} testsigning on
    bcdedit /store S:\EFI\Microsoft\Boot\BCD /set {default} testsigning on
    bcdedit /store S:\EFI\Microsoft\Boot\BCD /set {default} nointegritychecks on
    bcdedit /store S:\EFI\Microsoft\Boot\BCD /set {default} onecpu on
    bcdedit /store S:\EFI\Microsoft\Boot\BCD /set {default} sos on
    bcdedit /store S:\EFI\Microsoft\Boot\BCD /set {default} bootlog yes
====================================================================
EOF
