#!/usr/bin/env python3
"""Inspect a Windows 8.1 RT Install.wim for boot-start (Start=0) OEM drivers and HalExt DLLs.

Zero-root, pure-Python REGF hive parser + wimextract. Helps diagnose early
0x7E SYSTEM_THREAD_EXCEPTION_NOT_HANDLED BSODs caused by OEM/Tegra drivers
baked into factory recovery WIMs (e.g. Surface 2).
"""
from __future__ import annotations

import os
import shutil
import struct
import subprocess
import sys
import tempfile


def parse_regf_services(hive_bytes: bytes) -> list[tuple[str, int, str]]:
    """Return list of (service_name, start_type, image_path) from SYSTEM hive."""
    if hive_bytes[:4] != b"regf":
        raise ValueError("Not a valid Windows registry hive (missing 'regf' header)")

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
                sub_rel = struct.unpack_from("<I", hive_bytes, list_off + 8 + i * 8)[0]
                sub = read_nk(sub_rel + 0x1000)
                if sub:
                    yield sub
        elif sig == b"li":
            for i in range(cnt):
                sub_rel = struct.unpack_from("<I", hive_bytes, list_off + 8 + i * 4)[0]
                sub = read_nk(sub_rel + 0x1000)
                if sub:
                    yield sub
        elif sig == b"ri":
            for i in range(cnt):
                sub_list_rel = struct.unpack_from("<I", hive_bytes, list_off + 8 + i * 4)[0]
                sub_list_off = sub_list_rel + 0x1000
                sub_sig = hive_bytes[sub_list_off + 4 : sub_list_off + 6]
                sub_cnt = struct.unpack_from("<H", hive_bytes, sub_list_off + 6)[0]
                stride = 8 if sub_sig in (b"lf", b"lh") else 4
                for j in range(sub_cnt):
                    sub_rel = struct.unpack_from("<I", hive_bytes, sub_list_off + 8 + j * stride)[0]
                    sub = read_nk(sub_rel + 0x1000)
                    if sub:
                        yield sub

    def read_values(nk) -> dict[str, tuple[int, bytes]]:
        out = {}
        if nk["val_cnt"] == 0 or nk["val_list"] == 0xFFFFFFFF:
            return out
        vlist_off = nk["val_list"] + 0x1000
        for i in range(nk["val_cnt"]):
            vk_rel = struct.unpack_from("<I", hive_bytes, vlist_off + 4 + i * 4)[0]
            vk_off = vk_rel + 0x1000
            if hive_bytes[vk_off + 4 : vk_off + 6] != b"vk":
                continue
            nlen = struct.unpack_from("<H", hive_bytes, vk_off + 6)[0]
            dlen = struct.unpack_from("<I", hive_bytes, vk_off + 8)[0]
            doff = struct.unpack_from("<I", hive_bytes, vk_off + 12)[0]
            dtype = struct.unpack_from("<I", hive_bytes, vk_off + 16)[0]
            flags = struct.unpack_from("<H", hive_bytes, vk_off + 20)[0]
            raw_n = hive_bytes[vk_off + 24 : vk_off + 24 + nlen]
            vname = raw_n.decode("latin1" if (flags & 0x01) else "utf-16le", errors="replace")
            if dlen & 0x80000000:
                real_len = dlen & 0x7FFFFFFF
                data = struct.pack("<I", doff)[:real_len]
            else:
                real_len = dlen
                if doff == 0xFFFFFFFF or real_len == 0:
                    data = b""
                else:
                    data = hive_bytes[doff + 0x1004 : doff + 0x1004 + real_len]
            out[vname.lower()] = (dtype, data)
        return out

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

    results = []
    for svc in iter_subkeys(services):
        vals = read_values(svc)
        if "start" not in vals:
            continue
        _, start_raw = vals["start"]
        if len(start_raw) < 4:
            continue
        start_val = struct.unpack_from("<I", start_raw, 0)[0]
        img = ""
        if "imagepath" in vals:
            _, img_raw = vals["imagepath"]
            img = img_raw.decode("utf-16le", errors="ignore").rstrip("\x00")
        results.append((svc["name"], start_val, img))
    return results


def main() -> int:
    if len(sys.argv) < 2:
        print(f"Usage: {sys.argv[0]} <path/to/Install.wim> [index=1]", file=sys.stderr)
        return 2

    wim = sys.argv[1]
    index = sys.argv[2] if len(sys.argv) >= 3 else "1"

    if not os.path.isfile(wim):
        print(f"ERROR: File not found: {wim}", file=sys.stderr)
        return 1

    wimextract = shutil.which("wimextract")
    if not wimextract:
        print("ERROR: wimextract not found (install wimtools)", file=sys.stderr)
        return 1

    tmp = tempfile.mkdtemp(prefix="winrt_inspect_")
    try:
        # 1. List HalExt*.dll in System32
        print("=== HalExt*.dll inside WIM ===")
        ls = subprocess.run(
            ["wimdir", wim, index, "--path=/Windows/System32"],
            capture_output=True,
            text=True,
        )
        if ls.returncode == 0:
            for line in ls.stdout.splitlines():
                if "halext" in line.lower():
                    print(" ", line.strip())

        # 2. Extract SYSTEM hive
        subprocess.run(
            [
                wimextract,
                wim,
                index,
                "/Windows/System32/config/SYSTEM",
                f"--dest-dir={tmp}",
                "--no-acls",
                "--no-attributes",
            ],
            check=True,
            capture_output=True,
        )
        hive_path = os.path.join(tmp, "SYSTEM")
        with open(hive_path, "rb") as f:
            hive_bytes = f.read()

        svcs = parse_regf_services(hive_bytes)
        boot_svcs = sorted((n, img) for n, st, img in svcs if st == 0)
        print(f"\n=== Boot-Start Services (Start = 0): {len(boot_svcs)} total ===")
        suspects = []
        keywords = ("nv", "tegra", "surface", "sam", "oem", "tpm", "pep", "i2c", "gpio", "sd", "usb")
        for name, img in boot_svcs:
            low = (name + " " + img).lower()
            mark = "  <-- CHECK" if any(k in low for k in keywords) else ""
            print(f"  {name:24s} {img}{mark}")
            if any(k in low for k in ("nv", "tegra", "surface")):
                suspects.append((name, img))

        if suspects:
            print(f"\n!!! FOUND {len(suspects)} NVIDIA/TEGRA/SURFACE BOOT-START DRIVERS !!!")
            for name, img in suspects:
                print(f"  * {name} -> {img}")
        else:
            print("\nNo obvious NVIDIA/Tegra/Surface Start=0 drivers found.")
        return 0
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
