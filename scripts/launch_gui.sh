#!/usr/bin/env bash
# Lanza WinRT SM-P350 Studio (Instalador Guiado con GUI para Ubuntu)
#
# Uso:
#   bash scripts/launch_gui.sh                   # Abre la interfaz gráfica
#   bash scripts/launch_gui.sh --install-desktop # Crea acceso directo en el menú de aplicaciones de Ubuntu
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"

if [[ "${1:-}" == "--install-desktop" ]]; then
  DESKTOP_DIR="${HOME}/.local/share/applications"
  DESKTOP_FILE="${DESKTOP_DIR}/winrt-sm-p350-studio.desktop"
  mkdir -p "${DESKTOP_DIR}"
  cat > "${DESKTOP_FILE}" <<EOF
[Desktop Entry]
Type=Application
Name=WinRT SM-P350 Studio
Comment=Instalador guiado de Windows 8.1 RT para Samsung Galaxy Tab A 8.0 S-Pen (SM-P350)
Exec=bash "${ROOT_DIR}/scripts/launch_gui.sh"
Icon=${ROOT_DIR}/gui/static/icon.svg
Terminal=false
Categories=System;Utility;
StartupNotify=true
EOF
  chmod +x "${DESKTOP_FILE}"
  if command -v update-desktop-database >/dev/null 2>&1; then
    update-desktop-database "${DESKTOP_DIR}" 2>/dev/null || true
  fi
  echo "==> Acceso directo creado en: ${DESKTOP_FILE}"
  echo "    Ya puedes buscar 'WinRT SM-P350 Studio' en el menú de Ubuntu."
  exit 0
fi

command -v python3 >/dev/null 2>&1 || {
  echo "ERROR: Se requiere python3 (preinstalado en Ubuntu)." >&2
  exit 1
}

exec python3 "${ROOT_DIR}/gui/smp350_installer.py" "$@"
