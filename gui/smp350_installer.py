#!/usr/bin/env python3
"""
WinRT SM-P350 Studio — Instalador Guiado con Interfaz Gráfica para Ubuntu.

Servidor local (127.0.0.1) usando solo la biblioteca estándar de Python 3.
Detecta estado USB (Download Mode / lk2nd Fastboot), discos extraíbles seguros,
herramientas instaladas, integridad SHA-256 de prebuilt/ y ejecuta acciones
guiadas con streaming en vivo (SSE) y modo simulación (Dry-Run).
"""

from __future__ import annotations

import argparse
import hashlib
import json
import mimetypes
import os
import queue
import secrets
import shutil
import socket
import subprocess
import sys
import threading
import time
import urllib.parse
import webbrowser
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from typing import Any

ROOT_DIR = Path(__file__).resolve().parent.parent
GUI_DIR = Path(__file__).resolve().parent
STATIC_DIR = GUI_DIR / "static"
PREBUILT_DIR = ROOT_DIR / "prebuilt"
OUT_DIR = ROOT_DIR / "out"

SESSION_TOKEN = secrets.token_hex(24)

# Estado global de ejecuciones con streaming SSE
JOBS_LOCK = threading.Lock()
JOBS: dict[str, dict[str, Any]] = {}


def artifact_dir() -> Path:
    """Usa prebuilt/ si existe (repo clonado), si no out/."""
    if PREBUILT_DIR.is_dir() and any(PREBUILT_DIR.iterdir()):
        return PREBUILT_DIR
    return OUT_DIR


def resolve_artifact(filename: str) -> Path | None:
    for base in (PREBUILT_DIR, OUT_DIR):
        p = base / filename
        if p.is_file():
            return p
    return None


def detect_root_disk() -> str:
    """Devuelve el disco padre de '/' (ej. /dev/nvme0n1 o /dev/sda) para protegerlo."""
    try:
        src = subprocess.check_output(
            ["findmnt", "-no", "SOURCE", "/"], text=True, stderr=subprocess.DEVNULL
        ).strip()
        if not src:
            return ""
        pk = subprocess.check_output(
            ["lsblk", "-no", "PKNAME", src], text=True, stderr=subprocess.DEVNULL
        ).strip().splitlines()
        if pk and pk[0]:
            return f"/dev/{pk[0]}"
        return src
    except Exception:
        return ""


def get_removable_disks() -> list[dict[str, Any]]:
    """Lista discos extraíbles / USB / MMC candidatos para microSD excluyendo el disco raíz."""
    root_disk = detect_root_disk()
    disks: list[dict[str, Any]] = []
    try:
        raw = subprocess.check_output(
            [
                "lsblk",
                "-J",
                "-b",
                "-o",
                "NAME,PATH,SIZE,TYPE,RM,RO,MODEL,TRAN,MOUNTPOINT,FSTYPE,LABEL",
            ],
            text=True,
            stderr=subprocess.DEVNULL,
        )
        data = json.loads(raw)
    except Exception:
        return disks

    for dev in data.get("blockdevices", []):
        if dev.get("type") != "disk":
            continue
        path = dev.get("path") or f"/dev/{dev.get('name', '')}"
        if not path or path == root_disk:
            continue
        # Excluir loop/zram/sr y discos donde alguna partición esté montada en / o /boot o /home
        name = dev.get("name", "")
        if name.startswith(("loop", "zram", "sr", "ram")):
            continue
        children = dev.get("children") or []
        mounts: list[str] = []
        has_system_mount = False
        for ch in children:
            mp = ch.get("mountpoint")
            if mp:
                mounts.append(mp)
                if mp in ("/", "/boot", "/boot/efi", "/home", "/var", "[SWAP]"):
                    has_system_mount = True
        if has_system_mount:
            continue

        rm = bool(dev.get("rm"))
        tran = (dev.get("tran") or "").lower()
        # Mostrar si es extraíble, USB, SD/MMC o sin transporte NVMe/SATA fijo
        is_candidate = rm or tran in ("usb", "mmc", "sd") or name.startswith("mmcblk")
        if not is_candidate:
            continue

        size_bytes = int(dev.get("size") or 0)
        size_gb = round(size_bytes / (1024**3), 2)
        disks.append(
            {
                "name": name,
                "path": path,
                "size_bytes": size_bytes,
                "size_human": f"{size_gb:.1f} GB" if size_gb >= 1 else f"{round(size_bytes/(1024**2))} MB",
                "model": (dev.get("model") or "Tarjeta / Unidad Extraíble").strip(),
                "tran": tran or ("mmc" if name.startswith("mmcblk") else "usb"),
                "readonly": bool(dev.get("ro")),
                "mounts": mounts,
                "partitions": [
                    {
                        "name": c.get("name", ""),
                        "fstype": c.get("fstype") or "",
                        "label": c.get("label") or "",
                        "mountpoint": c.get("mountpoint") or "",
                    }
                    for c in children
                ],
            }
        )
    return disks


def detect_usb_tablet_state() -> dict[str, Any]:
    """Detecta vía lsusb y fastboot si la SM-P350 está en Download Mode, lk2nd Fastboot, MTP o EDL."""
    state = {
        "mode": "disconnected",
        "label": "SM-P350 no detectada por USB",
        "detail": "Conecta la tablet por cable USB de datos.",
        "usb_matches": [],
        "fastboot_serial": None,
    }

    lsusb_out = ""
    if shutil.which("lsusb"):
        try:
            lsusb_out = subprocess.check_output(
                ["lsusb"], text=True, timeout=2, stderr=subprocess.DEVNULL
            )
        except Exception:
            lsusb_out = ""

    patterns = [
        ("04e8:685d", "download", "Samsung Download Mode (Odin / Heimdall)"),
        ("18d1:d00d", "fastboot", "lk2nd / Android Fastboot"),
        ("18d1:4ee0", "fastboot", "Fastboot (Google VID)"),
        ("05c6:9008", "edl", "Qualcomm EDL 9008 (Emergencia)"),
        ("04e8:6860", "android", "Samsung Android MTP / ADB"),
    ]
    for vidpid, mode, desc in patterns:
        if vidpid in lsusb_out.lower():
            state["mode"] = mode
            state["label"] = desc
            state["detail"] = f"Dispositivo USB {vidpid} detectado en el bus."
            state["usb_matches"].append({"id": vidpid, "mode": mode, "desc": desc})
            break

    if shutil.which("fastboot"):
        try:
            fb = subprocess.check_output(
                ["fastboot", "devices"], text=True, timeout=2, stderr=subprocess.DEVNULL
            ).strip()
            if fb:
                serial = fb.splitlines()[0].split()[0]
                state["mode"] = "fastboot"
                state["label"] = "lk2nd Fastboot Listo"
                state["fastboot_serial"] = serial
                state["detail"] = f"Serial fastboot activo: {serial}"
        except Exception:
            pass

    return state


def detect_tools() -> dict[str, Any]:
    tools_list = [
        "heimdall",
        "fastboot",
        "adb",
        "sgdisk",
        "mkfs.vfat",
        "mkfs.ntfs",
        "wimapply",
        "img2simg",
        "7z",
        "xz",
        "dd",
        "pkexec",
    ]
    found = {t: bool(shutil.which(t)) for t in tools_list}
    udev_installed = Path("/etc/udev/rules.d/51-sm-p350.rules").is_file()
    return {
        "bins": found,
        "udev_installed": udev_installed,
        "all_flash_ready": all(found[k] for k in ("heimdall", "fastboot", "xz", "dd")),
        "all_winrt_ready": all(found[k] for k in ("sgdisk", "mkfs.vfat", "mkfs.ntfs", "wimapply")),
    }


def list_backups() -> list[dict[str, Any]]:
    """Lista respaldos locales de la eMMC creados con backup_emmc_ubuntu.sh."""
    broot = ROOT_DIR / "backups"
    if not broot.is_dir():
        return []
    out = []
    for d in sorted(broot.iterdir(), reverse=True):
        if not d.is_dir():
            continue
        imgs = sorted(p.name for p in d.glob("*.img"))
        if not imgs:
            continue
        out.append(
            {
                "name": d.name,
                "path": str(d.relative_to(ROOT_DIR)),
                "files": imgs,
                "has_boot": (d / "boot.img").is_file(),
                "has_efs": (d / "efs.img").is_file(),
            }
        )
    return out[:12]


def list_artifacts_status() -> dict[str, Any]:
    base = artifact_dir()
    key_files = [
        "lk2nd-sm-p350.img",
        "uefi-sm-p350-up-debug.img",
        "uefi-sm-p350-up-release.img",
        "uefi-sm-p350-smp-debug.img",
        "uefi-sm-p350-smp-release.img",
        "SM_P350Diag.efi",
        "sm-p350-esp-test.img.xz",
        "sm-p350-esp-test.img",
        "SHA256SUMS.txt",
    ]
    items = []
    for fn in key_files:
        p = resolve_artifact(fn)
        if p:
            items.append(
                {
                    "name": fn,
                    "path": str(p.relative_to(ROOT_DIR)),
                    "size": p.stat().st_size,
                    "present": True,
                }
            )
    return {
        "dir": str(base.relative_to(ROOT_DIR)),
        "items": items,
    }


def verify_sha256_all() -> dict[str, Any]:
    base = artifact_dir()
    sums_file = base / "SHA256SUMS.txt"
    if not sums_file.is_file():
        return {"ok": False, "error": f"No se encontró {sums_file}", "results": []}

    results = []
    all_ok = True
    for line in sums_file.read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if not line:
            continue
        parts = line.split(None, 1)
        if len(parts) != 2:
            continue
        expected, fname = parts[0].strip(), parts[1].strip().lstrip("*")
        target = base / fname
        if not target.is_file():
            all_ok = False
            results.append({"file": fname, "ok": False, "detail": "Archivo faltante"})
            continue
        h = hashlib.sha256()
        with target.open("rb") as f:
            while chunk := f.read(1024 * 1024):
                h.update(chunk)
        actual = h.hexdigest()
        match = actual == expected
        if not match:
            all_ok = False
        results.append(
            {
                "file": fname,
                "ok": match,
                "sha256": actual[:16] + "...",
                "detail": "SHA-256 verificado" if match else "Mismatch de hash",
            }
        )
    return {"ok": all_ok, "dir": str(base.relative_to(ROOT_DIR)), "results": results}


def privilege_prefix() -> list[str]:
    """Devuelve ['pkexec'] si hay sesión gráfica y pkexec existe, o ['sudo'] si no."""
    if os.geteuid() == 0:
        return []
    if shutil.which("pkexec") and (os.environ.get("DISPLAY") or os.environ.get("WAYLAND_DISPLAY")):
        return ["pkexec"]
    if shutil.which("sudo"):
        return ["sudo"]
    return []


def build_action_command(action: str, params: dict[str, Any], dry_run: bool) -> tuple[list[str], str]:
    """Construye un comando seguro (lista argv, sin shell injection) según acción permitida."""
    priv = privilege_prefix()

    if action == "setup_host":
        with_build = bool(params.get("with_build_deps", False))
        script = ROOT_DIR / "scripts" / "setup_ubuntu_host.sh"
        cmd = ["bash", str(script)]
        if with_build:
            cmd.append("--with-build-deps")
        if dry_run:
            return (
                [
                    "echo",
                    f"[SIMULACIÓN] Ejecutaría: {' '.join(cmd)}\n"
                    f"  -> Instalaría heimdall-flash, fastboot, adb, gdisk, dosfstools, ntfs-3g, wimtools y /etc/udev/rules.d/51-sm-p350.rules",
                ],
                "Instalación de herramientas Ubuntu y reglas udev (simulado)",
            )
        # setup_ubuntu_host.sh invoca sudo internamente; si hay pkexec y estamos en entorno gráfico sin TTY, usar pkexec bash
        if priv == ["pkexec"]:
            cmd = ["pkexec", "bash", str(script)] + (["--with-build-deps"] if with_build else [])
        return cmd, "Instalando herramientas y reglas udev en Ubuntu"

    if action == "heimdall_detect":
        if dry_run:
            return (["echo", "[SIMULACIÓN] heimdall detect -> Esperando SM-P350 en Download Mode (04e8:685d)"], "Detectar SM-P350 con Heimdall (simulado)")
        return ["heimdall", "detect"], "Detectando SM-P350 en Download Mode"

    if action == "flash_lk2nd":
        target_part = params.get("partition", "RECOVERY")
        if target_part not in ("RECOVERY", "BOOT"):
            raise ValueError("Partición inválida (solo RECOVERY o BOOT).")
        img = resolve_artifact("lk2nd-sm-p350.img")
        if not img:
            raise FileNotFoundError("No se encontró lk2nd-sm-p350.img en prebuilt/ ni out/.")
        cmd = ["heimdall", "flash", f"--{target_part}", str(img)]
        if dry_run:
            return (
                ["echo", f"[SIMULACIÓN] {' '.join(cmd)}\n  -> Flashearía lk2nd (421 KB) en {target_part} sin modificar el resto de eMMC."],
                f"Flashear lk2nd en {target_part} (simulado)",
            )
        return cmd, f"Flasheando lk2nd en partición {target_part}"

    if action == "fastboot_check":
        if dry_run:
            return (
                ["echo", "[SIMULACIÓN] fastboot devices && fastboot getvar all -> Verificando lk2nd en SM-P350 (gt5note8wifi)"],
                "Verificar lk2nd Fastboot (simulado)",
            )
        return ["bash", "-c", "fastboot devices && echo '--- getvar product/board ---' && fastboot getvar all 2>&1 | head -n 40"], "Verificando conexión Fastboot con lk2nd"

    if action == "write_esp_test":
        dev = str(params.get("device", "")).strip()
        confirm = str(params.get("confirm", "")).strip()
        _validate_removable_disk(dev, confirm)
        esp_raw = resolve_artifact("sm-p350-esp-test.img")
        esp_xz = resolve_artifact("sm-p350-esp-test.img.xz")
        if not esp_raw and not esp_xz:
            raise FileNotFoundError("No se encontró sm-p350-esp-test.img(.xz).")

        if dry_run:
            src_name = esp_raw.name if esp_raw else esp_xz.name
            return (
                [
                    "echo",
                    f"[SIMULACIÓN] Descomprimiría (si aplica) {src_name} y grabaría 64 MB GPT FAT32 ESP en {dev} con dd bs=4M conv=fsync.",
                ],
                f"Grabar microSD de diagnóstico ESP en {dev} (simulado)",
            )
        # Script inline seguro con parámetros por argv (cero interpolación en shell)
        helper = (
            'set -euo pipefail; SRC="$1"; DEV="$2"; '
            'for mp in $(lsblk -ln -o MOUNTPOINT "$DEV" | awk "NF"); do umount "$mp"; done; '
            'if [[ "$SRC" == *.xz ]]; then '
            '  echo "==> Descomprimiendo y escribiendo $SRC -> $DEV..."; '
            '  xz -dc "$SRC" | dd of="$DEV" bs=4M status=progress conv=fsync; '
            'else '
            '  echo "==> Escribiendo $SRC -> $DEV..."; '
            '  dd if="$SRC" of="$DEV" bs=4M status=progress conv=fsync; '
            'fi; sync; echo "==> ¡Listo! MicroSD ESP grabada correctamente en $DEV."'
        )
        src = str(esp_raw or esp_xz)
        return priv + ["bash", "-c", helper, "--", src, dev], f"Grabando imagen ESP de prueba en {dev}"

    if action == "fastboot_boot_uefi":
        variant = str(params.get("variant", "up-debug"))
        allowed = {
            "up-debug": "uefi-sm-p350-up-debug.img",
            "up-release": "uefi-sm-p350-up-release.img",
            "smp-debug": "uefi-sm-p350-smp-debug.img",
            "smp-release": "uefi-sm-p350-smp-release.img",
        }
        if variant not in allowed:
            raise ValueError("Variante UEFI desconocida.")
        img = resolve_artifact(allowed[variant])
        if not img:
            raise FileNotFoundError(f"No se encontró {allowed[variant]}.")
        cmd = ["fastboot", "boot", str(img)]
        if shutil.which("stdbuf"):
            cmd = ["stdbuf", "-oL", "-eL"] + cmd
        if dry_run:
            return (
                ["echo", f"[SIMULACIÓN] {' '.join(cmd)}\n  -> Enviaría {img.name} a RAM (0x80008000) vía lk2nd sin flashear eMMC."],
                f"Arrancar UEFI ({variant}) en RAM (simulado)",
            )
        return cmd, f"Arrancando UEFI ARM32 ({variant}) en RAM vía fastboot"

    if action == "inspect_ffu":
        ffu_path = str(params.get("ffu_path", "")).strip()
        if not ffu_path:
            raise ValueError("Debes seleccionar un archivo .ffu (ej. RM1066_...ffu).")
        tool = ROOT_DIR / "tools" / "ffu_extract_mainos.py"
        cmd = [sys.executable, str(tool), ffu_path, "--info"]
        if dry_run:
            return (
                [
                    "echo",
                    f"[SIMULACIÓN] python3 tools/ffu_extract_mainos.py {ffu_path} --info\n"
                    "  -> Mostraría Platform ID, versión OS y tabla de particiones GPT (MainOS, EFIESP, etc.).",
                ],
                "Inspeccionar archivo FFU (simulado)",
            )
        if not Path(ffu_path).is_file():
            raise FileNotFoundError(f"No se encontró el archivo FFU: '{ffu_path}'.")
        return cmd, f"Inspeccionando cabeceras y GPT de {Path(ffu_path).name}"

    if action == "extract_hal":
        mainos = str(params.get("mainos_dir", "")).strip()
        out_dir = str(params.get("out_dir", str(ROOT_DIR / "extracted_apq8016"))).strip()
        if not mainos:
            raise ValueError("Debes indicar un archivo .ffu (ej. Lumia RM-1066 / DB410c), imagen .img o carpeta MainOS.")
        script = ROOT_DIR / "winrt-toolkit" / "extract_hal_drivers_ubuntu.sh"
        cmd = ["bash", str(script), mainos, out_dir]
        if shutil.which("stdbuf"):
            cmd = ["stdbuf", "-oL", "-eL"] + cmd
        if dry_run:
            return (
                [
                    "echo",
                    f"[SIMULACIÓN] bash winrt-toolkit/extract_hal_drivers_ubuntu.sh {mainos} {out_dir}\n"
                    f"  -> Leería MainOS (soporte directo .ffu sin sudo) y extraería HalExtQCTimer.dll / HalExtQCWdogTimer.dll.",
                ],
                "Extraer extensiones HAL Qualcomm (simulado)",
            )
        src_p = Path(mainos)
        if not src_p.is_dir() and not src_p.is_file():
            raise FileNotFoundError(f"La ruta '{mainos}' no existe.")
        return cmd, f"Extrayendo HAL Qualcomm desde {src_p.name}"

    if action == "prepare_winrt_sd":
        dev = str(params.get("device", "")).strip()
        confirm = str(params.get("confirm", "")).strip()
        wim = str(params.get("wim_path", "")).strip()
        wim_index = str(params.get("wim_index", "1")).strip()
        hal_dir = str(params.get("hal_dir", "")).strip()

        _validate_removable_disk(dev, confirm)
        if not wim:
            raise ValueError("Debes seleccionar tu archivo Windows 8.1 RT ARM32 (.wim).")
        if not wim_index.isdigit() or int(wim_index) < 1:
            raise ValueError("El índice WIM debe ser un número >= 1.")

        diag = resolve_artifact("SM_P350Diag.efi")
        script = ROOT_DIR / "winrt-toolkit" / "prepare_winrt_sdcard_ubuntu.sh"
        cmd = [
            "bash",
            str(script),
            "--device",
            dev,
            "--wim",
            wim,
            "--wim-index",
            wim_index,
            "--yes",
        ]
        if hal_dir:
            cmd += ["--hal-dir", hal_dir]
        if diag:
            cmd += ["--diag-efi", str(diag)]

        if dry_run:
            return (
                ["echo", f"[SIMULACIÓN] sudo {' '.join(cmd)}\n  -> Particionaría {dev} en GPT (256 MiB FAT32 + NTFS), aplicaría {wim} con wimapply e inyectaría HAL/EFI."],
                f"Preparar microSD Windows 8.1 RT en {dev} (simulado)",
            )
        if not Path(wim).is_file():
            raise FileNotFoundError(f"No se encontró el archivo WIM: {wim}")
        return priv + cmd, f"Desplegando Windows 8.1 RT en {dev}"

    if action == "emmc_partitions":
        if dry_run:
            return (
                [
                    "echo",
                    "[SIMULACIÓN] fastboot getvar all -> cache (~200-300 MiB), system (~2.5 GiB), userdata (~11.5 GiB), boot, recovery, efs",
                ],
                "Inspeccionar particiones eMMC vía lk2nd (simulado)",
            )
        cmd = [
            "bash",
            "-c",
            "fastboot devices && echo '--- Particiones eMMC (lk2nd) ---' && "
            "fastboot getvar all 2>&1 | grep -E 'partition-size:|partition-type:|max-download-size|product:|lk2nd'",
        ]
        if shutil.which("stdbuf"):
            cmd = ["stdbuf", "-oL", "-eL"] + cmd
        return cmd, "Inspeccionando particiones eMMC en SM-P350 (lk2nd)"

    if action == "backup_emmc":
        script = ROOT_DIR / "winrt-toolkit" / "backup_emmc_ubuntu.sh"
        cmd = ["bash", str(script)]
        if shutil.which("stdbuf"):
            cmd = ["stdbuf", "-oL", "-eL"] + cmd
        if dry_run:
            return (
                [
                    "echo",
                    "[SIMULACIÓN] bash winrt-toolkit/backup_emmc_ubuntu.sh\n"
                    "  -> Respaldaría boot.img, efs.img, param.img, persist.img y fastboot-partitions.txt en backups/ (SIN TWRP).",
                ],
                "Respaldo eMMC vía lk2nd (simulado)",
            )
        return cmd, "Respaldando boot/efs/param/persist desde eMMC (sin TWRP)"

    if action == "install_winrt_emmc":
        src = str(params.get("source_path", "")).strip()
        wim_index = str(params.get("wim_index", "1")).strip()
        hal_dir = str(params.get("hal_dir", "")).strip()
        smp = bool(params.get("smp", False))
        build_only = bool(params.get("build_only", False))
        boot_test = bool(params.get("boot_test", False))
        esp_part = str(params.get("esp_part", "cache")).strip()
        win_part = str(params.get("win_part", "userdata")).strip()
        confirm = str(params.get("confirm", "")).strip()
        disk_guid = str(params.get("disk_guid", "")).strip()
        esp_part_guid = str(params.get("esp_part_guid", "")).strip()
        win_part_guid = str(params.get("win_part_guid", "")).strip()

        if esp_part not in ("cache", "system"):
            raise ValueError("Partición ESP inválida (solo cache o system).")
        if win_part not in ("userdata", "system") or win_part == esp_part:
            raise ValueError("Partición Windows inválida (solo userdata o system, distinta a ESP).")
        if not src:
            raise ValueError("Debes seleccionar tu imagen Windows 8.1 RT ARM32 (.iso, .wim o .esd).")
        if not wim_index.isdigit() or int(wim_index) < 1:
            raise ValueError("El índice WIM debe ser un número >= 1.")
        if not build_only and not dry_run and confirm != "EMMC":
            raise ValueError("Confirmación incorrecta: escribe exactamente 'EMMC' para autorizar escritura en eMMC.")

        diag = resolve_artifact("SM_P350Diag.efi")
        script = ROOT_DIR / "winrt-toolkit" / "install_winrt_emmc_ubuntu.sh"
        cmd = [
            "bash",
            str(script),
            "--source",
            src,
            "--wim-index",
            wim_index,
            "--esp-part",
            esp_part,
            "--win-part",
            win_part,
            "--yes",
        ]
        if hal_dir:
            hal_p = Path(hal_dir).expanduser()
            if not hal_p.is_absolute():
                hal_p = (ROOT_DIR / hal_p).resolve()
            cmd += ["--hal-dir", str(hal_p)]
        if diag:
            cmd += ["--diag-efi", str(diag)]
        if smp:
            cmd.append("--smp")
        if build_only:
            cmd.append("--build-only")
        if boot_test and not build_only:
            cmd.append("--boot-test")
        if disk_guid and win_part_guid:
            cmd += ["--disk-guid", disk_guid, "--win-part-guid", win_part_guid]
            if esp_part_guid:
                cmd += ["--esp-part-guid", esp_part_guid]

        if dry_run:
            return (
                [
                    "echo",
                    f"[SIMULACIÓN] sudo {' '.join(cmd)}\n"
                    f"  -> Construiría ESP FAT32 + BCD nativo ({esp_part}) y NTFS sparse WinRT ({win_part}) "
                    + ("sin flashear USB (--build-only)." if build_only else "y flashearía directo a la eMMC vía lk2nd (sin tocar sbl1/aboot/tz/efs/recovery)."),
                ],
                "Instalar Windows 8.1 RT directo en eMMC (simulado)",
            )
        if not Path(src).is_file():
            raise FileNotFoundError(f"No se encontró la imagen fuente: {src}")
        full_cmd = priv + cmd
        if shutil.which("stdbuf") and not priv:
            full_cmd = ["stdbuf", "-oL", "-eL"] + full_cmd
        return full_cmd, (
            f"Construyendo imágenes eMMC ({esp_part}/{win_part})"
            if build_only
            else f"Instalando Windows 8.1 RT en eMMC ({esp_part} + {win_part})"
        )

    if action == "flash_uefi_boot":
        variant = str(params.get("variant", "up-release"))
        confirm = str(params.get("confirm", "")).strip()
        allowed = {
            "up-release": "uefi-sm-p350-up-release.img",
            "up-debug": "uefi-sm-p350-up-debug.img",
            "smp-release": "uefi-sm-p350-smp-release.img",
            "smp-debug": "uefi-sm-p350-smp-debug.img",
        }
        if variant not in allowed:
            raise ValueError("Variante UEFI desconocida.")
        if not dry_run and confirm != "BOOT":
            raise ValueError("Confirmación incorrecta: escribe exactamente 'BOOT' para flashear UEFI en la partición BOOT.")
        img = resolve_artifact(allowed[variant])
        if not img:
            raise FileNotFoundError(f"No se encontró {allowed[variant]}.")
        cmd = ["fastboot", "flash", "boot", str(img)]
        if shutil.which("stdbuf"):
            cmd = ["stdbuf", "-oL", "-eL"] + cmd
        if dry_run:
            return (
                [
                    "echo",
                    f"[SIMULACIÓN] fastboot flash boot {img.name}\n"
                    f"  -> Haría permanente UEFI ({variant}) en BOOT; lk2nd sigue intacto en RECOVERY.",
                ],
                f"Flashear UEFI ({variant}) permanente en BOOT (simulado)",
            )
        return cmd, f"Flasheando UEFI permanente ({variant}) en partición BOOT"

    if action == "restore_boot_backup":
        backup_name = str(params.get("backup_name", "")).strip()
        confirm = str(params.get("confirm", "")).strip()
        if not backup_name or "/" in backup_name or ".." in backup_name:
            raise ValueError("Nombre de respaldo inválido.")
        if not dry_run and confirm != "RESTORE":
            raise ValueError("Confirmación incorrecta: escribe exactamente 'RESTORE' para restaurar Android boot.img.")
        bfile = (ROOT_DIR / "backups" / backup_name / "boot.img").resolve()
        broot = (ROOT_DIR / "backups").resolve()
        if not str(bfile).startswith(str(broot) + os.sep):
            raise ValueError("Ruta de respaldo fuera de backups/.")
        if dry_run:
            return (
                ["echo", f"[SIMULACIÓN] fastboot flash boot backups/{backup_name}/boot.img -> Restauraría Android stock en BOOT."],
                "Restaurar boot.img de Android (simulado)",
            )
        if not bfile.is_file():
            raise FileNotFoundError(f"No existe backups/{backup_name}/boot.img.")
        cmd = ["fastboot", "flash", "boot", str(bfile)]
        if shutil.which("stdbuf"):
            cmd = ["stdbuf", "-oL", "-eL"] + cmd
        return cmd, f"Restaurando Android boot.img desde {backup_name}"

    raise ValueError(f"Acción no soportada: {action}")


def _validate_removable_disk(dev: str, confirm: str) -> None:
    if not dev.startswith("/dev/"):
        raise ValueError("Dispositivo inválido.")
    expected_confirm = Path(dev).name
    if confirm != expected_confirm:
        raise ValueError(f"Confirmación incorrecta: escribe exactamente '{expected_confirm}'.")
    root_disk = detect_root_disk()
    if dev == root_disk:
        raise ValueError("BLOQUEADO: No se permite escribir en el disco del sistema Ubuntu ('/').")
    allowed_paths = {d["path"] for d in get_removable_disks()}
    # En dry-run podría no haber microSD insertada, pero para ejecución real exigimos que siga en la lista segura
    if allowed_paths and dev not in allowed_paths:
        raise ValueError(f"BLOQUEADO: '{dev}' no figura como unidad extraíble segura.")


def start_job(cmd: list[str], title: str) -> str:
    job_id = secrets.token_hex(8)
    q: queue.Queue[str | None] = queue.Queue()
    job = {
        "id": job_id,
        "title": title,
        "cmd": cmd,
        "status": "running",
        "returncode": None,
        "queue": q,
        "history": [],
    }
    with JOBS_LOCK:
        JOBS[job_id] = job

    def _runner() -> None:
        def emit(line: str) -> None:
            job["history"].append(line)
            q.put(line)

        emit(f"$ {' '.join(cmd)}")
        try:
            proc = subprocess.Popen(
                cmd,
                cwd=str(ROOT_DIR),
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                text=True,
                bufsize=1,
            )
            assert proc.stdout is not None
            for raw_line in proc.stdout:
                emit(raw_line.rstrip("\r\n"))
            rc = proc.wait()
            job["returncode"] = rc
            job["status"] = "done" if rc == 0 else "error"
            emit(f"\n[Proceso finalizado con código {rc}]")
        except FileNotFoundError as exc:
            job["returncode"] = 127
            job["status"] = "error"
            emit(f"[ERROR] Ejecutable no encontrado: {exc}")
        except Exception as exc:
            job["returncode"] = 1
            job["status"] = "error"
            emit(f"[ERROR] {exc}")
        finally:
            q.put(None)

    threading.Thread(target=_runner, daemon=True).start()
    return job_id


def browse_filesystem(req_path: str, mode: str = "any") -> dict[str, Any]:
    """Navegador seguro de archivos locales para elegir WIM o carpeta MainOS desde el GUI."""
    start = Path(req_path).expanduser() if req_path else Path.home()
    if not start.exists():
        start = Path.home()
    if start.is_file():
        start = start.parent
    try:
        resolved = start.resolve()
    except Exception:
        resolved = Path.home()

    entries = []
    try:
        for child in sorted(resolved.iterdir(), key=lambda p: (not p.is_dir(), p.name.lower())):
            if child.name.startswith("."):
                continue
            is_dir = child.is_dir()
            if mode == "dir" and not is_dir:
                continue
            if mode == "wim" and not is_dir and child.suffix.lower() not in (".wim", ".esd", ".iso"):
                continue
            if mode == "ffu" and not is_dir and child.suffix.lower() not in (".ffu", ".img", ".vhd", ".bin", ".raw"):
                continue
            size = 0
            if not is_dir:
                try:
                    size = child.stat().st_size
                except OSError:
                    size = 0
            entries.append(
                {
                    "name": child.name,
                    "path": str(child),
                    "is_dir": is_dir,
                    "size": size,
                }
            )
    except PermissionError:
        return {"path": str(resolved), "parent": str(resolved.parent), "entries": [], "error": "Permiso denegado"}

    return {
        "path": str(resolved),
        "parent": str(resolved.parent) if resolved != resolved.parent else str(resolved),
        "entries": entries[:200],
    }


class StudioHandler(BaseHTTPRequestHandler):
    server_version = "WinRT-SM-P350-Studio/1.0"

    def log_message(self, format: str, *args: Any) -> None:
        # Mantener la terminal limpia
        return

    def _send_json(self, payload: Any, status: int = HTTPStatus.OK) -> None:
        data = json.dumps(payload).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(data)

    def _require_token(self) -> bool:
        tok = self.headers.get("X-Session-Token", "")
        if tok != SESSION_TOKEN:
            self._send_json({"error": "Token de sesión inválido"}, status=HTTPStatus.FORBIDDEN)
            return False
        return True

    def do_GET(self) -> None:
        parsed = urllib.parse.urlparse(self.path)
        path = parsed.path
        qs = urllib.parse.parse_qs(parsed.query)

        if path == "/" or path == "/index.html":
            html = (STATIC_DIR / "index.html").read_text(encoding="utf-8")
            html = html.replace("__SESSION_TOKEN__", SESSION_TOKEN)
            raw = html.encode("utf-8")
            self.send_response(HTTPStatus.OK)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(raw)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(raw)
            return

        if path.startswith("/static/"):
            rel = path[len("/static/") :]
            target = (STATIC_DIR / rel).resolve()
            if not str(target).startswith(str(STATIC_DIR.resolve())) or not target.is_file():
                self.send_error(HTTPStatus.NOT_FOUND)
                return
            ctype, _ = mimetypes.guess_type(str(target))
            data = target.read_bytes()
            self.send_response(HTTPStatus.OK)
            self.send_header("Content-Type", ctype or "application/octet-stream")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)
            return

        if path == "/api/status":
            self._send_json(
                {
                    "usb": detect_usb_tablet_state(),
                    "tools": detect_tools(),
                    "artifacts": list_artifacts_status(),
                    "backups": list_backups(),
                    "repo_root": str(ROOT_DIR),
                    "home_dir": str(Path.home()),
                }
            )
            return

        if path == "/api/disks":
            self._send_json({"disks": get_removable_disks(), "root_disk": detect_root_disk()})
            return

        if path == "/api/verify":
            self._send_json(verify_sha256_all())
            return

        if path == "/api/browse":
            req_p = qs.get("path", [str(Path.home())])[0]
            mode = qs.get("mode", ["any"])[0]
            self._send_json(browse_filesystem(req_p, mode))
            return

        if path.startswith("/api/stream/"):
            job_id = path[len("/api/stream/") :]
            with JOBS_LOCK:
                job = JOBS.get(job_id)
            if not job:
                self.send_error(HTTPStatus.NOT_FOUND)
                return
            self.send_response(HTTPStatus.OK)
            self.send_header("Content-Type", "text/event-stream; charset=utf-8")
            self.send_header("Cache-Control", "no-cache")
            self.send_header("Connection", "keep-alive")
            self.end_headers()

            q: queue.Queue[str | None] = job["queue"]
            try:
                while True:
                    try:
                        item = q.get(timeout=15)
                    except queue.Empty:
                        self.wfile.write(b": keepalive\n\n")
                        self.wfile.flush()
                        continue
                    if item is None:
                        done_payload = json.dumps(
                            {"status": job["status"], "returncode": job["returncode"]}
                        )
                        self.wfile.write(f"event: done\ndata: {done_payload}\n\n".encode("utf-8"))
                        self.wfile.flush()
                        self.close_connection = True
                        break
                    line_payload = json.dumps({"line": item})
                    self.wfile.write(f"data: {line_payload}\n\n".encode("utf-8"))
                    self.wfile.flush()
            except (BrokenPipeError, ConnectionResetError):
                pass
            return

        self.send_error(HTTPStatus.NOT_FOUND)

    def do_POST(self) -> None:
        parsed = urllib.parse.urlparse(self.path)
        if not self._require_token():
            return

        length = int(self.headers.get("Content-Length", "0"))
        body = self.rfile.read(length) if length > 0 else b"{}"
        try:
            data = json.loads(body.decode("utf-8"))
        except Exception:
            self._send_json({"error": "JSON inválido"}, status=HTTPStatus.BAD_REQUEST)
            return

        if parsed.path == "/api/run":
            action = str(data.get("action", ""))
            params = data.get("params") or {}
            dry_run = bool(data.get("dry_run", False))
            try:
                cmd, title = build_action_command(action, params, dry_run)
                job_id = start_job(cmd, title)
                self._send_json({"job_id": job_id, "title": title, "dry_run": dry_run})
            except Exception as exc:
                self._send_json({"error": str(exc)}, status=HTTPStatus.BAD_REQUEST)
            return

        if parsed.path == "/api/shutdown":
            self._send_json({"ok": True})
            threading.Thread(target=self.server.shutdown, daemon=True).start()
            return

        self.send_error(HTTPStatus.NOT_FOUND)


def find_free_port(preferred: int = 8765) -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        if s.connect_ex(("127.0.0.1", preferred)) != 0:
            return preferred
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return int(s.getsockname()[1])


def open_desktop_window(url: str) -> None:
    """Abre la interfaz en ventana dedicada tipo aplicación en Ubuntu (Chromium/Chrome/Brave/Firefox)."""
    for browser in ("chromium-browser", "chromium", "google-chrome", "brave-browser", "microsoft-edge"):
        exe = shutil.which(browser)
        if exe:
            subprocess.Popen(
                [exe, f"--app={url}", "--window-size=1320,860"],
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )
            return
    webbrowser.open(url)


def main() -> None:
    parser = argparse.ArgumentParser(description="WinRT SM-P350 Studio — Instalador Guiado GUI")
    parser.add_argument("--port", type=int, default=0, help="Puerto local (0 = automático)")
    parser.add_argument("--no-browser", action="store_true", help="No abrir ventana automáticamente")
    args = parser.parse_args()

    port = args.port if args.port > 0 else find_free_port(8765)
    httpd = ThreadingHTTPServer(("127.0.0.1", port), StudioHandler)
    url = f"http://127.0.0.1:{port}/"
    print(f"============================================================")
    print(f" WinRT SM-P350 Studio — Instalador Guiado")
    print(f" URL local: {url}")
    print(f" Pulsa Ctrl+C para cerrar.")
    print(f"============================================================")
    sys.stdout.flush()

    if not args.no_browser:
        threading.Timer(0.4, open_desktop_window, args=(url,)).start()

    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        httpd.server_close()


if __name__ == "__main__":
    main()
