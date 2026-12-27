#!/usr/bin/env python3
"""Offline Windows 8.1 RT SYSTEM hive patcher for Samsung SM-P350 (APQ8016).

Applies safe, reversible bring-up patches to Windows/System32/config/SYSTEM:
  1. Enables BSOD hex stop parameters on screen:
       ControlSet001\\Control\\CrashControl\\DisplayParameters = 1 (DWORD)
  2. Disables foreign OEM boot-start drivers (NVIDIA Tegra 4 / Surface 2) that
     crash on Qualcomm APQ8016 with 0x7E SYSTEM_THREAD_EXCEPTION_NOT_HANDLED:
       Start = 4 (SERVICE_DISABLED) for matching services.
  3. Optionally registers Qualcomm SDHC driver (qcsdhc.sys, ACPI\\QCOM2466)
     extracted from DragonBoard 410c / Lumia 640 XL FFU as a boot-start driver.

Uses `hivexsh` (libhivex-bin) when available for full hive manipulation, with
a zero-dependency pure-Python in-place fallback for disabling Start=0 services.
"""
from __future__ import annotations

import argparse
import os
import shutil
import struct
import subprocess
import sys

# Foreign OEM service name prefixes from Surface 2 (NVIDIA Tegra 4) WIMs
FOREIGN_OEM_PREFIXES = (
    "nv",
    "tegra",
    "surface",
)


def list_services_regf(hive_bytes: bytes) -> list[tuple[str, int, int]]:
    """Return list of (service_name, start_val, inline_dword_file_offset_or_-1)."""
    if hive_bytes[:4] != b"regf":
        raise ValueError("Invalid SYSTEM hive (missing 'regf' signature)")

    root_off = struct.unpack_from("<I", hive_bytes, 0x24)[0] + 0x1000

    def read_nk(off: int):
        size = struct.unpack_from("<i", hive_bytes, off)[0]
        if size >= 0 or hive_bytes[off + 4 : off + 6] != b"nk":
            return None
        flags = struct.unpack_from("<H", hive_bytes, off + 6)[0]
        subkey_cnt = struct.unpack_from("<I", hive_bytes, off + 24)[0]
        subkey_list = struct.unpack_from("<I", hive_bytes, off + 32)[0]
        val_cnt = struct.unpack_from("<I", hive_bytes, off + 40)[0]
        val_list = struct.unpack_from("<I", hive_bytes, off + 44)[0]
        name_len = struct.unpack_from("<H", hive_bytes, off + 76)[0]
        raw_name = hive_bytes[off + 80 : off + 80 + name_len]
        name = raw_name.decode("latin1" if (flags & 0x20) else "utf-16le", errors="replace")
        return {
            "off": off,
            "name": name,
            "subkey_cnt": subkey_cnt,
            "subkey_list": subkey_list,
            "val_cnt": val_cnt,
            "val_list": val_list,
        }

    def iter_subkeys(nk):
        if nk["subkey_cnt"] == 0 or nk["subkey_list"] == 0xFFFFFFFF:
            return
        list_off = nk["subkey_list"] + 0x1000
        sig = hive_bytes[list_off + 4 : list_off + 6]
        cnt = struct.unpack_from("<H", hive_bytes, list_off + 6)[0]
        if sig in (b"lf", b"lh"):
            for i in range(cnt):
                sub = read_nk(struct.unpack_from("<I", hive_bytes, list_off + 8 + i * 8)[0] + 0x1000)
                if sub:
                    yield sub
        elif sig == b"li":
            for i in range(cnt):
                sub = read_nk(struct.unpack_from("<I", hive_bytes, list_off + 8 + i * 4)[0] + 0x1000)
                if sub:
                    yield sub
        elif sig == b"ri":
            for i in range(cnt):
                sub_list_off = struct.unpack_from("<I", hive_bytes, list_off + 8 + i * 4)[0] + 0x1000
                sub_sig = hive_bytes[sub_list_off + 4 : sub_list_off + 6]
                sub_cnt = struct.unpack_from("<H", hive_bytes, sub_list_off + 6)[0]
                stride = 8 if sub_sig in (b"lf", b"lh") else 4
                for j in range(sub_cnt):
                    sub = read_nk(
                        struct.unpack_from("<I", hive_bytes, sub_list_off + 8 + j * stride)[0] + 0x1000
                    )
                    if sub:
                        yield sub

    def find_start_value(nk) -> tuple[int, int] | None:
        if nk["val_cnt"] == 0 or nk["val_list"] == 0xFFFFFFFF:
            return None
        vlist_off = nk["val_list"] + 0x1000
        for i in range(nk["val_cnt"]):
            vk_off = struct.unpack_from("<I", hive_bytes, vlist_off + 4 + i * 4)[0] + 0x1000
            if hive_bytes[vk_off + 4 : vk_off + 6] != b"vk":
                continue
            nlen = struct.unpack_from("<H", hive_bytes, vk_off + 6)[0]
            dlen = struct.unpack_from("<I", hive_bytes, vk_off + 8)[0]
            doff = struct.unpack_from("<I", hive_bytes, vk_off + 12)[0]
            flags = struct.unpack_from("<H", hive_bytes, vk_off + 20)[0]
            raw_n = hive_bytes[vk_off + 24 : vk_off + 24 + nlen]
            vname = raw_n.decode("latin1" if (flags & 0x01) else "utf-16le", errors="replace")
            if vname.lower() != "start":
                continue
            if dlen & 0x80000000:
                return (doff, vk_off + 12)
            elif doff != 0xFFFFFFFF and dlen >= 4:
                val = struct.unpack_from("<I", hive_bytes, doff + 0x1004)[0]
                return (val, doff + 0x1004)
        return None

    def find_child(nk, target_lower: str):
        for sub in iter_subkeys(nk):
            if sub["name"].lower() == target_lower:
                return sub
        return None

    root = read_nk(root_off)
    if not root:
        return []
    cs = find_child(root, "controlset001") or find_child(root, "controlset002")
    if not cs:
        return []
    services = find_child(cs, "services")
    if not services:
        return []

    out = []
    for svc in iter_subkeys(services):
        st = find_start_value(svc)
        if st is not None:
            out.append((svc["name"], st[0], st[1]))
    return out


def update_regf_checksum(buf: bytearray) -> None:
    """Recompute the 508-byte XOR checksum at offset 0x1FC of a REGF hive header."""
    csum = 0
    for off in range(0, 0x1FC, 4):
        csum ^= struct.unpack_from("<I", buf, off)[0]
    if csum == 0:
        csum = 1
    elif csum == 0xFFFFFFFF:
        csum = 0xFFFFFFFE
    struct.pack_into("<I", buf, 0x1FC, csum)


def patch_with_hivexsh(hive_path: str, disable_svcs: list[str], enable_qcsdhc: bool) -> None:
    lines = [
        "cd \\ControlSet001\\Control\\CrashControl",
        "setval 1",
        "DisplayParameters",
        "dword:1",
    ]
    for svc in disable_svcs:
        lines.extend([
            f"cd \\ControlSet001\\Services\\{svc}",
            "setval 1",
            "Start",
            "dword:4",
        ])
    if enable_qcsdhc:
        lines.extend([
            "cd \\ControlSet001\\Services",
            "add qcsdhc",
            "cd \\ControlSet001\\Services\\qcsdhc",
            "setval 5",
            "Type",
            "dword:1",
            "Start",
            "dword:0",
            "ErrorControl",
            "dword:1",
            "Group",
            "string:System Bus Extender",
            "ImagePath",
            "expandstring:system32\\DRIVERS\\qcsdhc.sys",
        ])
    lines.append("commit")
    script = "\n".join(lines) + "\n"
    proc = subprocess.run(
        ["hivexsh", "-w", hive_path],
        input=script,
        text=True,
        capture_output=True,
    )
    if proc.returncode != 0:
        raise RuntimeError(f"hivexsh failed: {proc.stderr.strip()}")


def main() -> int:
    ap = argparse.ArgumentParser(description="Patch Windows 8.1 RT SYSTEM hive for SM-P350")
    ap.add_argument("hive", help="Path to Windows/System32/config/SYSTEM")
    ap.add_argument(
        "--disable-oem",
        action="store_true",
        default=True,
        help="Disable foreign NVIDIA/Tegra/Surface Start=0/1 services (default: True)",
    )
    ap.add_argument(
        "--register-qcsdhc",
        action="store_true",
        default=False,
        help="Register qcsdhc.sys (Qualcomm SDHC) as Start=0 boot driver",
    )
    args = ap.parse_args()

    if not os.path.isfile(args.hive):
        print(f"ERROR: SYSTEM hive not found: {args.hive}", file=sys.stderr)
        return 1

    with open(args.hive, "rb") as f:
        raw = bytearray(f.read())

    svcs = list_services_regf(bytes(raw))
    to_disable = []
    if args.disable_oem:
        for name, st, off in svcs:
            low = name.lower()
            if st in (0, 1) and any(low.startswith(p) for p in FOREIGN_OEM_PREFIXES):
                to_disable.append((name, st, off))

    if shutil.which("hivexsh"):
        patch_with_hivexsh(
            args.hive,
            [n for n, _, _ in to_disable],
            args.register_qcsdhc,
        )
        print(f"[patch_system_hive] hivexsh: CrashControl\\DisplayParameters=1")
        if to_disable:
            print(f"[patch_system_hive] Disabled {len(to_disable)} foreign OEM services: {[n for n, _, _ in to_disable]}")
        if args.register_qcsdhc:
            print("[patch_system_hive] Registered qcsdhc.sys (Start=0)")
        return 0

    # Pure-Python fallback: patch Start=4 in-place for foreign OEM services
    if to_disable:
        for name, st, off in to_disable:
            struct.pack_into("<I", raw, off, 4)
        update_regf_checksum(raw)
        with open(args.hive, "wb") as f:
            f.write(raw)
        print(f"[patch_system_hive] Pure-Python fallback: disabled {len(to_disable)} OEM services: {[n for n, _, _ in to_disable]}")
    else:
        print("[patch_system_hive] No foreign OEM Start=0/1 services found (install libhivex-bin for DisplayParameters=1).")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
