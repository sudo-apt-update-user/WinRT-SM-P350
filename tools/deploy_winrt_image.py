#!/usr/bin/env python3
"""Clean, verified Windows ARM32 (8.1 RT / 10 ARM32) WIM & Qualcomm APQ8016 driver deployer.

Replaces ad-hoc shell copy loops with a deterministic, case-insensitive, PE-verified
deployment pipeline for Samsung SM-P350 (gt5note8wifi, Qualcomm APQ8016):
  1. Resolves .iso -> sources/install.{wim,esd,swm} (or accepts .wim/.esd/.swm directly)
  2. Creates NTFS volume and applies the WIM image via `wimapply` (preserving ACLs/symlinks)
  3. Verifies PE ARM32 Thumb-2 (IMAGE_FILE_MACHINE_ARMNT = 0x01C4) on Qualcomm HALs
     (HalExtQCTimer.dll, HalExtQCWdogTimer.dll) and injects them into Windows/System32
  4. Stages additional Qualcomm APQ8016 drivers (.inf/.sys/.cat/.dll) into C:\\SM_P350_Drivers
     and optionally overrides sdbus.sys/sdstor.sys (for Win8.1 RT with WP8.1 Snapdragon 410 drivers)
  5. Patches Windows/System32/config/SYSTEM offline (DisplayParameters=1, disables foreign
     NVIDIA/Tegra/Surface Start=0/1 OEM boot drivers)
"""
from __future__ import annotations

import argparse
import os
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

IMAGE_FILE_MACHINE_ARMNT = 0x01C4
REQUIRED_HALS = ("HalExtQCTimer.dll", "HalExtQCWdogTimer.dll")


def is_pe_arm32(path: Path) -> tuple[bool, str]:
    """Return (is_arm32_pe, human_description)."""
    try:
        data = path.read_bytes()
    except OSError as exc:
        return False, f"unreadable: {exc}"
    if len(data) < 0x40 or data[:2] != b"MZ":
        return False, "not a PE/MZ binary"
    pe_off = struct.unpack_from("<I", data, 0x3C)[0]
    if pe_off + 6 > len(data) or data[pe_off : pe_off + 4] != b"PE\x00\x00":
        return False, "missing PE signature"
    machine = struct.unpack_from("<H", data, pe_off + 4)[0]
    if machine == IMAGE_FILE_MACHINE_ARMNT:
        return True, "PE ARM32 Thumb-2 (ARMNT)"
    return False, f"unexpected PE machine 0x{machine:04X} (expected 0x01C4 ARMNT)"


def find_ci_path(root: Path, *parts: str) -> Path | None:
    """Case-insensitive path lookup under an NTFS mount."""
    cur = root
    for part in parts:
        target = part.lower()
        if not cur.is_dir():
            return None
        match = None
        for entry in cur.iterdir():
            if entry.name.lower() == target:
                match = entry
                break
        if match is None:
            return None
        cur = match
    return cur


def find_file_ci(search_dirs: list[Path], filename: str, max_depth: int = 3) -> Path | None:
    """Case-insensitive recursive file search across one or more directories."""
    target = filename.lower()
    for base in search_dirs:
        if not base or not base.is_dir():
            continue
        base_depth = len(base.parts)
        for dirpath, dirnames, filenames in os.walk(base):
            cur_depth = len(Path(dirpath).parts) - base_depth
            if cur_depth >= max_depth:
                dirnames[:] = []
            for fn in filenames:
                if fn.lower() == target:
                    return Path(dirpath) / fn
    return None


def resolve_wim_from_source(source: Path, mount_dir: Path) -> tuple[Path, bool]:
    """Return (wim_path, iso_was_mounted)."""
    if source.suffix.lower() != ".iso":
        return source, False

    print(f"==> [deploy] Montando ISO: {source}")
    mount_dir.mkdir(parents=True, exist_ok=True)
    subprocess.run(["mount", "-o", "loop,ro", str(source), str(mount_dir)], check=True)
    for cand in ("install.wim", "install.esd", "install.swm"):
        found = find_file_ci([mount_dir], cand, max_depth=3)
        if found:
            print(f"  [+] Imagen encontrada dentro de la ISO: {found}")
            return found, True
    raise FileNotFoundError(f"No se encontró sources/install.wim ni install.esd dentro de {source}")


def apply_wim_to_ntfs(wim_path: Path, wim_index: int, raw_img: Path, size_bytes: int) -> None:
    """Create a fresh NTFS raw volume and apply the WIM image into it."""
    print(f"==> [deploy] Creando volumen NTFS ({size_bytes // (1024 * 1024)} MiB) y aplicando WIM (índice {wim_index})...")
    raw_img.parent.mkdir(parents=True, exist_ok=True)
    with raw_img.open("wb") as fp:
        fp.truncate(size_bytes)

    subprocess.run(
        ["mkfs.ntfs", "-F", "-f", "-L", "WinRT_P350", str(raw_img)],
        check=True,
        stdout=subprocess.DEVNULL,
    )

    cmd = ["wimapply", str(wim_path), str(wim_index), str(raw_img)]
    if wim_path.suffix.lower() == ".swm":
        prefix = wim_path.stem
        cmd.extend([f"--ref={wim_path.parent}/{prefix}*.swm", f"--ref={wim_path.parent}/{prefix}*.SWM"])
    subprocess.run(cmd, check=True)


def inject_hals_and_drivers(
    win_mount: Path,
    hal_dir: Path | None,
    drivers_dir: Path | None,
    inf_templates_dir: Path | None,
    override_sdbus: bool,
) -> dict[str, int]:
    """Inject verified ARM32 Qualcomm HALs and stage drivers into mounted Windows NTFS."""
    sys32 = find_ci_path(win_mount, "Windows", "System32")
    if not sys32 or not sys32.is_dir():
        raise FileNotFoundError("No se encontró Windows/System32 tras aplicar el WIM (verifica el índice WIM).")

    drv_sys_dir = find_ci_path(sys32, "drivers")
    if not drv_sys_dir:
        drv_sys_dir = sys32 / "drivers"
        drv_sys_dir.mkdir(parents=True, exist_ok=True)

    stats = {"hals": 0, "drivers_staged": 0, "sdbus_overridden": 0, "qcsdhc": 0}
    search_roots: list[Path] = []
    if hal_dir and hal_dir.is_dir():
        search_roots.append(hal_dir)
        if hal_dir.parent.is_dir():
            search_roots.append(hal_dir.parent)
    if drivers_dir and drivers_dir.is_dir():
        search_roots.append(drivers_dir)

    # 1. Required Qualcomm APQ8016 HAL extensions (verified ARM32 PE)
    if hal_dir and hal_dir.is_dir():
        for req in REQUIRED_HALS:
            src = find_file_ci([hal_dir], req, max_depth=2)
            if not src:
                print(f"  [WARN] Falta {req} en {hal_dir} (necesario para evitar BSOD 0x5C en APQ8016)")
                continue
            ok, desc = is_pe_arm32(src)
            if not ok:
                raise ValueError(f"HAL inválido {src}: {desc}")
            dst = sys32 / req
            shutil.copy2(src, dst)
            print(f"  [+] HAL inyectado: {src.name} -> Windows/System32/{req} ({desc})")
            stats["hals"] += 1

        # Optional extra HalExtQC*.dll
        for root_dir in (hal_dir, hal_dir / "hal_ext"):
            if not root_dir.is_dir():
                continue
            for entry in sorted(root_dir.iterdir()):
                if not entry.is_file():
                    continue
                low = entry.name.lower()
                if not (low.startswith("halext") and low.endswith(".dll")):
                    continue
                if low in {r.lower() for r in REQUIRED_HALS}:
                    continue
                ok, desc = is_pe_arm32(entry)
                if ok and not (sys32 / entry.name).exists():
                    shutil.copy2(entry, sys32 / entry.name)
                    print(f"  [+] HAL extra inyectado: {entry.name} ({desc})")
                    stats["hals"] += 1
    else:
        print("  [WARN] No se especificó --hal-dir: recuerda inyectar HalExtQCTimer.dll y HalExtQCWdogTimer.dll.")

    # 2. Stage Qualcomm driver packages into C:\SM_P350_Drivers
    stage_dir = win_mount / "SM_P350_Drivers"
    stage_dir.mkdir(parents=True, exist_ok=True)
    if drivers_dir and drivers_dir.is_dir():
        for dirpath, _, filenames in os.walk(drivers_dir):
            for fn in filenames:
                ext = Path(fn).suffix.lower()
                if ext not in (".inf", ".sys", ".cat", ".dll"):
                    continue
                src = Path(dirpath) / fn
                rel = src.relative_to(drivers_dir)
                dst = stage_dir / rel
                dst.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(src, dst)
                stats["drivers_staged"] += 1
        print(f"  [+] Drivers copiados a C:\\SM_P350_Drivers: {stats['drivers_staged']} archivo(s)")

    if inf_templates_dir and inf_templates_dir.is_dir():
        tpl_dst = stage_dir / "inf-templates"
        shutil.copytree(inf_templates_dir, tpl_dst, dirs_exist_ok=True)

    # 3. Optional SDBUS.SYS / SDSTOR.SYS override (only when explicitly requested)
    if override_sdbus and search_roots:
        for sd_name in ("sdbus.sys", "sdstor.sys"):
            src = find_file_ci(search_roots, sd_name, max_depth=4)
            if src:
                ok, desc = is_pe_arm32(src)
                if ok:
                    shutil.copy2(src, drv_sys_dir / sd_name)
                    print(f"  [+] Override SDHC: {src.name} -> Windows/System32/drivers/{sd_name} ({desc})")
                    stats["sdbus_overridden"] += 1

    # 4. Optional qcsdhc.sys (if present in drivers)
    qcsdhc_src = find_file_ci(search_roots, "qcsdhc.sys", max_depth=4) if search_roots else None
    if qcsdhc_src:
        ok, desc = is_pe_arm32(qcsdhc_src)
        if ok:
            shutil.copy2(qcsdhc_src, drv_sys_dir / "qcsdhc.sys")
            print(f"  [+] Inyectado qcsdhc.sys -> Windows/System32/drivers/qcsdhc.sys ({desc})")
            stats["qcsdhc"] = 1

    return stats


def patch_system_hive_offline(win_mount: Path, repo_root: Path, register_qcsdhc: bool) -> None:
    """Invoke tools/patch_winrt_system_hive.py on Windows/System32/config/SYSTEM."""
    hive = find_ci_path(win_mount, "Windows", "System32", "config", "SYSTEM")
    patcher = repo_root / "tools" / "patch_winrt_system_hive.py"
    if not hive or not hive.is_file():
        print("  [WARN] No se encontró Windows/System32/config/SYSTEM para parcheo offline.")
        return
    if not patcher.is_file():
        print(f"  [WARN] Falta {patcher}; omitiendo parcheo de registro.")
        return

    cmd = [sys.executable, str(patcher), str(hive)]
    if register_qcsdhc:
        cmd.append("--register-qcsdhc")
    subprocess.run(cmd, check=False)


def main() -> int:
    ap = argparse.ArgumentParser(description="Despliega install.wim + HAL/drivers Qualcomm APQ8016 para SM-P350")
    ap.add_argument("--source", required=True, type=Path, help="Ruta a .iso, install.wim, install.esd o install.swm")
    ap.add_argument("--index", type=int, default=1, help="Índice de imagen dentro del WIM/ESD (default: 1)")
    ap.add_argument("--raw-out", required=True, type=Path, help="Archivo .raw NTFS de salida")
    ap.add_argument("--size-bytes", required=True, type=int, help="Tamaño exacto del volumen NTFS en bytes")
    ap.add_argument("--hal-dir", type=Path, default=None, help="Carpeta con HalExtQCTimer.dll y HalExtQCWdogTimer.dll")
    ap.add_argument("--drivers-dir", type=Path, default=None, help="Carpeta opcional con drivers Qualcomm (.sys/.inf)")
    ap.add_argument("--inf-templates", type=Path, default=None, help="Carpeta inf-templates del proyecto")
    ap.add_argument("--override-sdbus", action="store_true", help="Reemplazar sdbus.sys/sdstor.sys desde drivers-dir")
    ap.add_argument("--repo-root", type=Path, default=Path(__file__).resolve().parent.parent)
    args = ap.parse_args()

    if not args.source.is_file():
        print(f"ERROR: No existe la fuente {args.source}", file=sys.stderr)
        return 1

    tmp_root = Path(tempfile.mkdtemp(prefix="smp350_deploy_"))
    mnt_iso = tmp_root / "iso"
    mnt_win = tmp_root / "win"
    iso_mounted = False
    win_mounted = False

    try:
        wim_path, iso_mounted = resolve_wim_from_source(args.source, mnt_iso)
        apply_wim_to_ntfs(wim_path, args.index, args.raw_out, args.size_bytes)

        print("==> [deploy] Montando volumen NTFS para inyectar HAL, drivers y parches de registro...")
        mnt_win.mkdir(parents=True, exist_ok=True)
        res = subprocess.run(["mount", "-o", "loop", "-t", "ntfs-3g", str(args.raw_out), str(mnt_win)])
        if res.returncode != 0:
            subprocess.run(["mount", "-o", "loop", str(args.raw_out), str(mnt_win)], check=True)
        win_mounted = True

        stats = inject_hals_and_drivers(
            mnt_win,
            args.hal_dir,
            args.drivers_dir,
            args.inf_templates,
            args.override_sdbus,
        )
        patch_system_hive_offline(mnt_win, args.repo_root, register_qcsdhc=bool(stats["qcsdhc"]))

        subprocess.run(["sync"], check=False)
        print(
            f"[deploy] OK — HALs={stats['hals']}, drivers_staged={stats['drivers_staged']}, "
            f"sdbus_override={stats['sdbus_overridden']}, qcsdhc={stats['qcsdhc']}"
        )
        return 0
    finally:
        if win_mounted:
            subprocess.run(["umount", str(mnt_win)], check=False)
        if iso_mounted:
            subprocess.run(["umount", str(mnt_iso)], check=False)
        shutil.rmtree(tmp_root, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
