#!/usr/bin/env python3
"""Read-only offline inspector for Windows ARM32 sdbus.inf and sdbus.sys.

Extracts Windows/INF/sdbus.inf and Windows/System32/drivers/sdbus.sys from a
local Windows RT/ARM32 ISO or install.wim into a temporary directory (deleted
automatically on exit — never writes proprietary files into the repository) and
prints:
  1. [Standard.NTarm] hardware-ID -> install-section mappings from sdbus.inf
  2. PE metadata & imported functions of sdbus.sys
  3. Registry parameter / quirk / debug strings inside sdbus.sys
  4. Thumb-2 binary scan for SDHCI SLOT_INT_STATUS (+0xFC) accesses and
     CompatType switch tables (7/9/10/11), with optional ARM objdump snippets.
"""
from __future__ import annotations

import argparse
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

STRING_KEYWORDS = (
    "compat",
    "override",
    "dma",
    "uhs",
    "slot",
    "card",
    "reset",
    "power",
    "clock",
    "volt",
    "tun",
    "hs200",
    "hs400",
    "ddr",
    "pep",
    "dsm",
    "emmc",
    "qcom",
    "qualcomm",
    "8974",
    "poll",
    "disable",
    "enable",
    "delay",
    "timeout",
    "hack",
    "quirk",
    "adma",
    "sdma",
    "pio",
    "async",
    "interrupt",
    "sdhc",
    "present",
    "remov",
    "block",
    "func",
    "hostrev",
    "cmdflag",
)


def decode_inf_text(raw: bytes) -> str:
    if raw.startswith(b"\xff\xfe"):
        return raw[2:].decode("utf-16le", errors="replace")
    if raw.startswith(b"\xfe\xff"):
        return raw[2:].decode("utf-16be", errors="replace")
    if b"\x00" in raw[:256]:
        return raw.decode("utf-16le", errors="replace")
    return raw.decode("utf-8", errors="replace")


def print_inf_models(inf_path: Path) -> None:
    text = decode_inf_text(inf_path.read_bytes())
    print("=== [1] sdbus.inf: [Manufacturer] & [Standard.NT*] ===")
    lines = text.splitlines()
    in_section = False
    for line in lines:
        s = line.strip()
        if s.startswith("[") and s.endswith("]"):
            sec_low = s.lower()
            in_section = (
                "manufacturer" in sec_low
                or "standard.nt" in sec_low
                or "sdbusreg" in sec_low
                or "sdbuslocation" in sec_low
            )
            if in_section:
                print(s)
            continue
        if in_section and s and not s.startswith(";"):
            print("  " + s)


def parse_pe(data: bytes) -> dict:
    if len(data) < 0x100 or data[:2] != b"MZ":
        raise ValueError("Not a PE/MZ file")
    pe_off = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe_off : pe_off + 4] != b"PE\x00\x00":
        raise ValueError("Missing PE signature")
    machine, nsec, timestamp, _, _, opt_sz, _ = struct.unpack_from("<HHIIIHH", data, pe_off + 4)
    opt_off = pe_off + 24
    opt_magic = struct.unpack_from("<H", data, opt_off)[0]
    if opt_magic != 0x010B:
        raise ValueError(f"Expected PE32 (0x010B), got 0x{opt_magic:04X}")
    entry_rva = struct.unpack_from("<I", data, opt_off + 16)[0]
    image_base = struct.unpack_from("<I", data, opt_off + 28)[0]
    imp_rva, imp_sz = struct.unpack_from("<II", data, opt_off + 96 + 8)

    sections = []
    sec_off = opt_off + opt_sz
    for i in range(nsec):
        s_name = data[sec_off : sec_off + 8].rstrip(b"\x00").decode("ascii", errors="replace")
        vsize, vaddr, rsize, rptr, _, _, _, _, chars = struct.unpack_from("<IIIIIIHHI", data, sec_off + 8)
        sections.append(
            {
                "name": s_name,
                "vsize": vsize,
                "vaddr": vaddr,
                "rsize": rsize,
                "rptr": rptr,
                "chars": chars,
            }
        )
        sec_off += 40

    def rva_to_off(rva: int) -> int | None:
        for s in sections:
            span = max(s["vsize"], s["rsize"])
            if s["vaddr"] <= rva < s["vaddr"] + span:
                off = s["rptr"] + (rva - s["vaddr"])
                return off if off < len(data) else None
        return None

    def read_cstr(rva: int) -> str:
        off = rva_to_off(rva)
        if off is None:
            return ""
        end = data.find(b"\x00", off, min(len(data), off + 256))
        if end < 0:
            end = min(len(data), off + 256)
        return data[off:end].decode("ascii", errors="replace")

    imports: dict[str, list[str]] = {}
    if imp_rva and imp_sz:
        off = rva_to_off(imp_rva)
        while off is not None and off + 20 <= len(data):
            orig_thunk, _, _, name_rva, first_thunk = struct.unpack_from("<IIIII", data, off)
            if orig_thunk == 0 and name_rva == 0 and first_thunk == 0:
                break
            dll = read_cstr(name_rva)
            funcs = []
            t_rva = orig_thunk or first_thunk
            t_off = rva_to_off(t_rva)
            while t_off is not None and t_off + 4 <= len(data):
                val = struct.unpack_from("<I", data, t_off)[0]
                if val == 0:
                    break
                if val & 0x80000000:
                    funcs.append(f"ORD_{val & 0xFFFF}")
                else:
                    fn_off = rva_to_off(val)
                    if fn_off is not None:
                        end = data.find(b"\x00", fn_off + 2, min(len(data), fn_off + 128))
                        funcs.append(data[fn_off + 2 : end].decode("ascii", errors="replace"))
                t_off += 4
            imports[dll] = funcs
            off += 20

    return {
        "machine": machine,
        "timestamp": timestamp,
        "image_base": image_base,
        "entry_rva": entry_rva,
        "sections": sections,
        "imports": imports,
    }


def extract_filtered_strings(data: bytes) -> list[str]:
    found: set[str] = set()
    # UTF-16LE printable strings (length >= 4)
    for m in re.finditer(rb"(?:[\x20-\x7e]\x00){4,120}", data):
        s = m.group(0).decode("utf-16le", errors="ignore").strip()
        low = s.lower()
        if any(k in low for k in STRING_KEYWORDS):
            found.add("U16: " + s)
    # ASCII printable strings (length >= 5)
    for m in re.finditer(rb"[\x20-\x7e]{5,120}", data):
        s = m.group(0).decode("ascii", errors="ignore").strip()
        low = s.lower()
        if any(k in low for k in STRING_KEYWORDS):
            found.add("ASC: " + s)
    return sorted(found)


def scan_thumb2_sdhci(data: bytes, pe: dict) -> tuple[list[tuple[int, str]], list[tuple[int, str]]]:
    """Scan executable sections for Thumb-2 loads at offset 0xFC (SLOT_INT_STATUS)
    and dense clusters of CompatType compares (#7, #9, #10, #11).
    """
    fc_hits: list[tuple[int, str]] = []
    compat_hits: list[tuple[int, str]] = []
    ib = pe["image_base"]

    for sec in pe["sections"]:
        if not (sec["chars"] & 0x20000000):  # IMAGE_SCN_MEM_EXECUTE
            continue
        raw = data[sec["rptr"] : sec["rptr"] + sec["rsize"]]
        base_va = ib + sec["vaddr"]

        # 1. Thumb-2 32-bit LDRH/LDR/LDRB with imm12 == 0x0FC:
        #    LDRH.W Rt, [Rn, #0xFC] -> hw1 = 0xF8B0 | Rn, hw2 = (Rt << 12) | 0x0FC
        #    LDR.W  Rt, [Rn, #0xFC] -> hw1 = 0xF8D0 | Rn, hw2 = (Rt << 12) | 0x0FC
        #    LDRB.W Rt, [Rn, #0xFC] -> hw1 = 0xF890 | Rn, hw2 = (Rt << 12) | 0x0FC
        #    Also check imm12 == 0x0FE (HOST_VERSION) and 0x024 (PRESENT_STATE) nearby!
        for off in range(0, len(raw) - 3, 2):
            hw1, hw2 = struct.unpack_from("<HH", raw, off)
            op = hw1 & 0xFFF0
            if op in (0xF8B0, 0xF8D0, 0xF890) and (hw2 & 0x0FFF) == 0x0FC:
                rn = hw1 & 0xF
                rt = (hw2 >> 12) & 0xF
                mnem = {0xF8B0: "ldrh.w", 0xF8D0: "ldr.w", 0xF890: "ldrb.w"}[op]
                fc_hits.append((base_va + off, f"{sec['name']} {mnem} r{rt}, [r{rn}, #0xfc]"))
            # Also check MOVW / ADDW #0xFC (Thumb-2 MOVW Rd, #0xFC: 0xF240, 0x0dFC)
            if hw1 == 0xF240 and (hw2 & 0xF0FF) == 0x00FC:
                rd = (hw2 >> 8) & 0xF
                fc_hits.append((base_va + off, f"{sec['name']} movw r{rd}, #0xfc"))
            # Thumb-1 MOVS Rd, #0xFC -> 0x20FC..0x27FC
            if (hw1 & 0xF8FF) == 0x20FC:
                rd = (hw1 >> 8) & 0x7
                fc_hits.append((base_va + off, f"{sec['name']} movs r{rd}, #0xfc"))

        # 2. Scan for Thumb-1/2 CMP Rx, #10 (0x0A) near CMP Rx, #9 or #7 or #11
        #    Thumb-1 CMP Rn, #imm8 -> 0x2800 | (Rn << 8) | imm8
        #    Thumb-2 CMP.W Rn, #imm -> 0xF1B0 | Rn, 0x0F00 | imm8
        cmp_vals: list[tuple[int, int, int]] = []
        for off in range(0, len(raw) - 1, 2):
            hw1 = struct.unpack_from("<H", raw, off)[0]
            if (hw1 & 0xF800) == 0x2800:
                rn = (hw1 >> 8) & 0x7
                imm = hw1 & 0xFF
                if imm in (5, 6, 7, 9, 10, 11):
                    cmp_vals.append((off, rn, imm))
            elif off + 4 <= len(raw) and (hw1 & 0xFFF0) == 0xF1B0:
                hw2 = struct.unpack_from("<H", raw, off + 2)[0]
                if (hw2 & 0xFF00) == 0x0F00:
                    rn = hw1 & 0xF
                    imm = hw2 & 0xFF
                    if imm in (5, 6, 7, 9, 10, 11):
                        cmp_vals.append((off, rn, imm))

        for i, (off, rn, imm) in enumerate(cmp_vals):
            if imm != 10:
                continue
            neighbors = [
                v for o, r, v in cmp_vals[max(0, i - 6) : i + 7]
                if abs(o - off) <= 64 and r == rn and v != 10
            ]
            if any(v in (7, 9, 11) for v in neighbors):
                compat_hits.append(
                    (base_va + off, f"{sec['name']} cmp r{rn}, #10 (nearby {sorted(set(neighbors))})")
                )

    return fc_hits, compat_hits


def find_arm_objdump() -> str | None:
    for tool in (
        "arm-linux-gnueabi-objdump",
        "arm-linux-gnueabihf-objdump",
        "arm-none-eabi-objdump",
        "llvm-objdump",
    ):
        if shutil.which(tool):
            return tool
    return None


def dump_disasm_window(objdump: str, sys_path: Path, va: int, before: int = 24, after: int = 40) -> None:
    cmd = [
        objdump,
        "-d",
        f"--start-address=0x{max(0, va - before):x}",
        f"--stop-address=0x{va + after:x}",
        str(sys_path),
    ]
    if "llvm-objdump" not in objdump:
        cmd.insert(1, "-Mforce-thumb")
    proc = subprocess.run(cmd, capture_output=True, text=True)
    if proc.returncode == 0:
        for line in proc.stdout.splitlines():
            if re.match(r"^\s*[0-9a-f]+:", line):
                print("    " + line.strip())


def find_ci_file(root: Path, filename: str) -> Path | None:
    target = filename.lower()
    for dirpath, _, filenames in os.walk(root):
        for fn in filenames:
            if fn.lower() == target:
                return Path(dirpath) / fn
    return None


def resolve_wim_paths(wim_path: Path, index: int, targets: list[str]) -> list[str]:
    """Case-insensitively resolve target paths inside a WIM using wimdir."""
    proc = subprocess.run(
        ["wimdir", str(wim_path), str(index)],
        capture_output=True,
        text=True,
        check=True,
    )
    want = {t.lower() for t in targets}
    found: list[str] = []
    for line in proc.stdout.splitlines():
        p = line.strip()
        if p.lower() in want:
            found.append(p)
    return found


def scan_qcom_vendor_offsets(data: bytes, pe: dict) -> list[tuple[int, str]]:
    """Scan executable sections for Thumb-2 LDR/STR at Qualcomm SDCC4 vendor offsets (0x100..0x1F8)."""
    hits: list[tuple[int, str]] = []
    ib = pe["image_base"]
    interesting = {0x100, 0x108, 0x10C, 0x110, 0x114, 0x11C, 0x120, 0x124, 0x1B0, 0x1B4, 0x1B8}
    for sec in pe["sections"]:
        if not (sec["chars"] & 0x20000000):
            continue
        raw = data[sec["rptr"] : sec["rptr"] + sec["rsize"]]
        base_va = ib + sec["vaddr"]
        for off in range(0, len(raw) - 3, 2):
            hw1, hw2 = struct.unpack_from("<HH", raw, off)
            op = hw1 & 0xFFF0
            imm12 = hw2 & 0x0FFF
            if op in (0xF8D0, 0xF8C0, 0xF8B0, 0xF8A0) and imm12 in interesting:
                rn = hw1 & 0xF
                rt = (hw2 >> 12) & 0xF
                mnem = {0xF8D0: "ldr.w", 0xF8C0: "str.w", 0xF8B0: "ldrh.w", 0xF8A0: "strh.w"}[op]
                hits.append((base_va + off, f"{sec['name']} {mnem} r{rt}, [r{rn}, #0x{imm12:x}]"))
    return hits


def main() -> int:
    ap = argparse.ArgumentParser(description="Inspect Windows 8.1 RT sdbus.inf & sdbus.sys offline")
    ap.add_argument("source", type=Path, help="Path to Windows RT .iso, install.wim, or sdbus.sys")
    ap.add_argument("--index", type=int, default=1, help="WIM image index (default: 1)")
    args = ap.parse_args()

    src = args.source.expanduser().resolve()
    if not src.is_file():
        print(f"ERROR: File not found: {src}", file=sys.stderr)
        return 1

    tmp_dir = Path(tempfile.mkdtemp(prefix="smp350_sdbus_"))
    mnt_iso = tmp_dir / "iso"
    iso_mounted = False

    try:
        inf_path: Path | None = None
        sys_path: Path | None = None

        if src.suffix.lower() == ".sys":
            sys_path = src
        else:
            wim_path = src
            if src.suffix.lower() == ".iso":
                mnt_iso.mkdir(parents=True, exist_ok=True)
                res = subprocess.run(["mount", "-o", "loop,ro", str(src), str(mnt_iso)], capture_output=True, text=True)
                if res.returncode != 0:
                    print("ERROR: Could not loop-mount ISO (run with sudo):", res.stderr.strip(), file=sys.stderr)
                    return 1
                iso_mounted = True
                found = find_ci_file(mnt_iso, "install.wim") or find_ci_file(mnt_iso, "install.esd")
                if not found:
                    print("ERROR: install.wim not found inside ISO", file=sys.stderr)
                    return 1
                wim_path = found

            out_dir = tmp_dir / "ext"
            out_dir.mkdir(parents=True, exist_ok=True)
            targets = resolve_wim_paths(
                wim_path,
                args.index,
                ["/Windows/inf/sdbus.inf", "/Windows/System32/drivers/sdbus.sys"],
            )
            if not targets:
                print("ERROR: Could not find sdbus.inf or sdbus.sys in WIM", file=sys.stderr)
                return 1
            subprocess.run(
                [
                    "wimextract",
                    str(wim_path),
                    str(args.index),
                    *targets,
                    f"--dest-dir={out_dir}",
                    "--no-acls",
                ],
                check=True,
                stdout=subprocess.DEVNULL,
            )
            inf_path = find_ci_file(out_dir, "sdbus.inf")
            sys_path = find_ci_file(out_dir, "sdbus.sys")

        if inf_path and inf_path.is_file():
            print_inf_models(inf_path)

        if not sys_path or not sys_path.is_file():
            print("ERROR: sdbus.sys not found", file=sys.stderr)
            return 1

        raw = sys_path.read_bytes()
        pe = parse_pe(raw)
        print(f"\n=== [2] sdbus.sys PE Info ({len(raw)} bytes) ===")
        print(
            f"  Machine=0x{pe['machine']:04X} ImageBase=0x{pe['image_base']:08X} "
            f"Entry=0x{pe['image_base'] + pe['entry_rva']:08X} Timestamp=0x{pe['timestamp']:08X}"
        )
        print("  Sections:", ", ".join(f"{s['name']}@0x{s['vaddr']:x}(0x{s['vsize']:x})" for s in pe["sections"]))
        for dll, funcs in pe["imports"].items():
            interesting = [
                f for f in funcs
                if any(k in f.lower() for k in ("int", "po", "acpi", "hal", "dma", "reg", "timer", "dpc", "wdf", "pep"))
            ]
            print(f"  Import {dll} ({len(funcs)} total): {', '.join(interesting[:24])}")

        print("\n=== [3] sdbus.sys Registry / Quirk / Debug Strings ===")
        for s in extract_filtered_strings(raw):
            print("  " + s)

        fc_hits, compat_hits = scan_thumb2_sdhci(raw, pe)
        qcom_hits = scan_qcom_vendor_offsets(raw, pe)
        print(
            f"\n=== [4] Thumb-2 Scan: +0xFC hits={len(fc_hits)}, "
            f"CompatType=10 hits={len(compat_hits)}, QCOM vendor offset hits={len(qcom_hits)} ==="
        )
        objdump = find_arm_objdump()
        print(f"  ARM objdump: {objdump or 'not installed'}")
        for va, desc in fc_hits[:8]:
            print(f"  [0xFC] 0x{va:08X}: {desc}")
            if objdump:
                dump_disasm_window(objdump, sys_path, va, before=16, after=32)
        for va, desc in compat_hits[:10]:
            print(f"  [Compat10] 0x{va:08X}: {desc}")
            if objdump:
                dump_disasm_window(objdump, sys_path, va, before=12, after=28)
        for va, desc in qcom_hits[:12]:
            print(f"  [Vendor] 0x{va:08X}: {desc}")

        return 0
    finally:
        if iso_mounted:
            subprocess.run(["umount", str(mnt_iso)], check=False)
        shutil.rmtree(tmp_dir, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())

