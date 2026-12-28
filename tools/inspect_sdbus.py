#!/usr/bin/env python3
"""Read-only offline analyzer & targeted Thumb-2 disassembler for Windows ARM32
sdbus.inf and sdbus.sys.

Extracts Windows/inf/sdbus.inf and Windows/System32/drivers/sdbus.sys from a
local Windows RT/ARM32 ISO or install.wim into a temporary directory (deleted
automatically on exit — never writes proprietary files into the repository).

Outputs a clean text report (stdout + optional --out file) containing:
  1. All [*.NTarm] hardware-ID -> install-section tables from sdbus.inf
  2. Complete HAL.dll imports and key ntoskrnl.exe IAT addresses
  3. Exact .pdata function disassemblies (using arm-linux-gnueabi-objdump -b binary)
     with inline IAT/string annotations for:
       - IoConnectInterruptEx callers + the registered ISR function itself
       - PoFxPowerControl / PoFxRegisterDevice callers
       - CompatType == 10 (QCOM2466 / SDHostQualcomm8974Std) switch blocks
       - Registry parameter parser (CompatType / OverrideFlags / NonremovableDevice / DmaMethod)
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


def decode_inf_text(raw: bytes) -> str:
    if raw.startswith(b"\xff\xfe"):
        return raw[2:].decode("utf-16le", errors="replace")
    if raw.startswith(b"\xfe\xff"):
        return raw[2:].decode("utf-16be", errors="replace")
    if b"\x00" in raw[:256]:
        return raw.decode("utf-16le", errors="replace")
    return raw.decode("utf-8", errors="replace")


def format_inf_models(inf_path: Path) -> str:
    text = decode_inf_text(inf_path.read_bytes())
    out = ["=== [1] sdbus.inf: All [Manufacturer] & [*.NTarm] Device Tables ==="]
    in_section = False
    for line in text.splitlines():
        s = line.strip()
        if s.startswith("[") and s.endswith("]"):
            sec_low = s.lower()
            in_section = (
                "manufacturer" in sec_low
                or ".ntarm" in sec_low
                or sec_low.endswith(".nt]")
            )
            if in_section:
                out.append(s)
            continue
        if in_section and s and not s.startswith(";"):
            out.append("  " + s)
    return "\n".join(out)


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
    exc_rva, exc_sz = struct.unpack_from("<II", data, opt_off + 96 + 24)

    sections = []
    sec_off = opt_off + opt_sz
    for _ in range(nsec):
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

    def va_to_sec(va: int) -> dict | None:
        rva = va - image_base
        for s in sections:
            span = max(s["vsize"], s["rsize"])
            if s["vaddr"] <= rva < s["vaddr"] + span:
                return s
        return None

    def read_cstr(rva: int) -> str:
        off = rva_to_off(rva)
        if off is None:
            return ""
        end = data.find(b"\x00", off, min(len(data), off + 256))
        if end < 0:
            end = min(len(data), off + 256)
        return data[off:end].decode("ascii", errors="replace")

    imports: dict[str, list[tuple[int, str]]] = {}
    iat_by_va: dict[int, str] = {}
    if imp_rva and imp_sz:
        off = rva_to_off(imp_rva)
        while off is not None and off + 20 <= len(data):
            orig_thunk, _, _, name_rva, first_thunk = struct.unpack_from("<IIIII", data, off)
            if orig_thunk == 0 and name_rva == 0 and first_thunk == 0:
                break
            dll = read_cstr(name_rva)
            funcs: list[tuple[int, str]] = []
            t_rva = orig_thunk or first_thunk
            t_off = rva_to_off(t_rva)
            idx = 0
            while t_off is not None and t_off + 4 <= len(data):
                val = struct.unpack_from("<I", data, t_off)[0]
                if val == 0:
                    break
                iat_va = image_base + first_thunk + idx * 4
                if val & 0x80000000:
                    fname = f"ORD_{val & 0xFFFF}"
                else:
                    fn_off = rva_to_off(val)
                    if fn_off is not None:
                        end = data.find(b"\x00", fn_off + 2, min(len(data), fn_off + 128))
                        fname = data[fn_off + 2 : end].decode("ascii", errors="replace")
                    else:
                        fname = "?"
                funcs.append((iat_va, fname))
                iat_by_va[iat_va] = f"{dll}!{fname}"
                t_off += 4
                idx += 1
            imports[dll] = funcs
            off += 20

    # Parse ARMNT .pdata function table: (begin_va, end_va)
    funcs_bounds: list[tuple[int, int]] = []
    if exc_rva and exc_sz:
        p_off = rva_to_off(exc_rva)
        if p_off is not None:
            entries = []
            for i in range(0, exc_sz - 7, 8):
                b_rva, uw = struct.unpack_from("<II", data, p_off + i)
                if b_rva == 0:
                    continue
                b_va = (image_base + b_rva) & ~1
                # Packed unwind flag (bits[1:0] != 0): FunctionLength = ((uw >> 2) & 0x7FF) * 2
                if (uw & 0x3) != 0:
                    flen = ((uw >> 2) & 0x7FF) * 2
                else:
                    # XDATA record at RVA uw: bits[17:0] * 2 = function length
                    x_off = rva_to_off(uw)
                    if x_off is not None and x_off + 4 <= len(data):
                        xhdr = struct.unpack_from("<I", data, x_off)[0]
                        flen = (xhdr & 0x3FFFF) * 2
                    else:
                        flen = 0
                entries.append((b_va, flen))
            entries.sort()
            for i, (b_va, flen) in enumerate(entries):
                if flen <= 0:
                    if i + 1 < len(entries) and entries[i + 1][0] > b_va:
                        flen = min(0x800, entries[i + 1][0] - b_va)
                    else:
                        flen = 0x100
                funcs_bounds.append((b_va, b_va + flen))

    return {
        "machine": machine,
        "timestamp": timestamp,
        "image_base": image_base,
        "entry_rva": entry_rva,
        "sections": sections,
        "imports": imports,
        "iat_by_va": iat_by_va,
        "funcs": funcs_bounds,
        "rva_to_off": rva_to_off,
        "va_to_sec": va_to_sec,
    }


def find_enclosing_func(pe: dict, va: int) -> tuple[int, int]:
    va &= ~1
    for b, e in pe["funcs"]:
        if b <= va < e:
            return (b, e)
    return (max(0, va - 0x40), va + 0x80)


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


def find_thunk_targets(data: bytes, pe: dict) -> dict[int, str]:
    """Resolve ARMNT __imp_ thunk stubs in .text (ldr.w r12, [pc, #imm] / movw+movt + ldr r12,[r12] + bx r12)."""
    thunks: dict[int, str] = {}
    ib = pe["image_base"]
    iat = pe["iat_by_va"]

    for sec in pe["sections"]:
        if not (sec["chars"] & 0x20000000):
            continue
        raw = data[sec["rptr"] : sec["rptr"] + sec["rsize"]]
        base_va = ib + sec["vaddr"]
        # Pattern 1: movw r12, #lo; movt r12, #hi; ldr r12, [r12]; bx r12  (14 bytes)
        for off in range(0, len(raw) - 14, 2):
            hw1, hw2, hw3, hw4 = struct.unpack_from("<HHHH", raw, off)
            # MOVW r12: (hw1 & 0xFBF0) == 0xF240, (hw2 & 0x0F00) == 0x0C00
            if (hw1 & 0xFBF0) == 0xF240 and (hw2 & 0x0F00) == 0x0C00:
                if (hw3 & 0xFBF0) == 0xF2C0 and (hw4 & 0x0F00) == 0x0C00:
                    lo = ((hw1 & 0xF) << 12) | (((hw1 >> 10) & 1) << 11) | (((hw2 >> 12) & 7) << 8) | (hw2 & 0xFF)
                    hi = ((hw3 & 0xF) << 12) | (((hw3 >> 10) & 1) << 11) | (((hw4 >> 12) & 7) << 8) | (hw4 & 0xFF)
                    target = (hi << 16) | lo
                    if target in iat:
                        thunks[base_va + off] = iat[target]
        # Pattern 2: ldr.w pc, [pc, #0] followed by 32-bit IAT or literal pool
        for off in range(0, len(raw) - 8, 2):
            hw1, hw2 = struct.unpack_from("<HH", raw, off)
            if hw1 == 0xF8DF and (hw2 & 0xF000) == 0xC000:  # ldr.w ip, [pc, #imm]
                imm = hw2 & 0xFFF
                pool_va = ((base_va + off + 4) & ~3) + imm
                p_off = pe["rva_to_off"](pool_va - ib)
                if p_off is not None and p_off + 4 <= len(data):
                    target = struct.unpack_from("<I", data, p_off)[0]
                    if target in iat:
                        thunks[base_va + off] = iat[target]
    return thunks


def scan_movw_movt_refs(data: bytes, pe: dict, target_vas: dict[int, str]) -> list[tuple[int, int, str]]:
    """Find Thumb-2 MOVW+MOVT pairs (adjacent or separated by up to 8 bytes) loading a VA in target_vas."""
    hits: list[tuple[int, int, str]] = []
    ib = pe["image_base"]

    def decode_mov_imm16(hw1: int, hw2: int) -> tuple[int, int]:
        rd = (hw2 >> 8) & 0xF
        imm16 = ((hw1 & 0xF) << 12) | (((hw1 >> 10) & 1) << 11) | (((hw2 >> 12) & 7) << 8) | (hw2 & 0xFF)
        return rd, imm16

    for sec in pe["sections"]:
        if not (sec["chars"] & 0x20000000):
            continue
        raw = data[sec["rptr"] : sec["rptr"] + sec["rsize"]]
        base_va = ib + sec["vaddr"]
        for off in range(0, len(raw) - 8, 2):
            hw1, hw2 = struct.unpack_from("<HH", raw, off)
            if (hw1 & 0xFBF0) != 0xF240 or (hw2 & 0x8000) != 0:
                continue
            rd, lo = decode_mov_imm16(hw1, hw2)
            for delta in (4, 6, 8, 10, 12):
                if off + delta + 4 > len(raw):
                    break
                hw3, hw4 = struct.unpack_from("<HH", raw, off + delta)
                if (hw3 & 0xFBF0) == 0xF2C0 and (hw4 & 0x8000) == 0:
                    rd2, hi = decode_mov_imm16(hw3, hw4)
                    if rd2 == rd:
                        va = (hi << 16) | lo
                        if va in target_vas:
                            hits.append((base_va + off, va, target_vas[va]))
                        break
    return hits


def scan_bl_callers(data: bytes, pe: dict, target_vas: dict[int, str]) -> list[tuple[int, int, str]]:
    """Find Thumb-2 BL/B.W instructions targeting any VA in target_vas."""
    hits: list[tuple[int, int, str]] = []
    ib = pe["image_base"]
    for sec in pe["sections"]:
        if not (sec["chars"] & 0x20000000):
            continue
        raw = data[sec["rptr"] : sec["rptr"] + sec["rsize"]]
        base_va = ib + sec["vaddr"]
        for off in range(0, len(raw) - 3, 2):
            hw1, hw2 = struct.unpack_from("<HH", raw, off)
            # Thumb-2 BL: hw1 = 11110 S imm10, hw2 = 11 J1 1 J2 imm11
            if (hw1 & 0xF800) == 0xF000 and (hw2 & 0xD000) == 0xD000:
                s = (hw1 >> 10) & 1
                j1 = (hw2 >> 13) & 1
                j2 = (hw2 >> 11) & 1
                i1 = (~(j1 ^ s)) & 1
                i2 = (~(j2 ^ s)) & 1
                imm = (s << 24) | (i1 << 23) | (i2 << 22) | ((hw1 & 0x3FF) << 12) | ((hw2 & 0x7FF) << 1)
                if s:
                    imm -= 1 << 25
                dst = (base_va + off + 4 + imm) & 0xFFFFFFFF
                if dst in target_vas:
                    hits.append((base_va + off, dst, target_vas[dst]))
    return hits


def scan_compat10_sites(data: bytes, pe: dict) -> list[tuple[int, str]]:
    hits: list[tuple[int, str]] = []
    ib = pe["image_base"]
    for sec in pe["sections"]:
        if not (sec["chars"] & 0x20000000):
            continue
        raw = data[sec["rptr"] : sec["rptr"] + sec["rsize"]]
        base_va = ib + sec["vaddr"]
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
                hits.append((base_va + off, f"CompatType==10 cmp r{rn},#10 (nearby {sorted(set(neighbors))})"))
    return hits


def find_utf16_string_vas(data: bytes, pe: dict, names: list[str]) -> dict[int, str]:
    out: dict[int, str] = {}
    ib = pe["image_base"]
    for sec in pe["sections"]:
        raw = data[sec["rptr"] : sec["rptr"] + sec["rsize"]]
        for name in names:
            pat = name.encode("utf-16le")
            idx = raw.find(pat)
            while idx >= 0:
                out[ib + sec["vaddr"] + idx] = f'L"{name}"'
                idx = raw.find(pat, idx + 2)
    return out


def disasm_range(
    objdump: str,
    data: bytes,
    pe: dict,
    start_va: int,
    end_va: int,
    annotations: dict[int, str],
    tmp_dir: Path,
    max_lines: int = 180,
) -> list[str]:
    sec = pe["va_to_sec"](start_va)
    if sec is None:
        return ["  (VA outside sections)"]
    sec_va = pe["image_base"] + sec["vaddr"]
    sec_bin = tmp_dir / f"sec_{sec['name'].strip('.')}_{sec['vaddr']:x}.bin"
    if not sec_bin.exists():
        sec_bin.write_bytes(data[sec["rptr"] : sec["rptr"] + sec["rsize"]])
    s_va = max(sec_va, start_va & ~1)
    e_va = min(sec_va + sec["rsize"], end_va)
    if e_va <= s_va:
        return ["  (empty range)"]
    cmd = [
        objdump,
        "-D",
        "-b",
        "binary",
        "-m",
        "arm",
        "-Mforce-thumb",
        f"--adjust-vma=0x{sec_va:x}",
        f"--start-address=0x{s_va:x}",
        f"--stop-address=0x{e_va:x}",
        str(sec_bin),
    ]
    if "llvm-objdump" in objdump:
        cmd = [
            objdump,
            "-d",
            "--triple=thumbv7-windows-msvc",
            f"--start-address=0x{s_va:x}",
            f"--stop-address=0x{e_va:x}",
            str(sec_bin),
        ]
    proc = subprocess.run(cmd, capture_output=True, text=True)
    lines: list[str] = []
    # Track movw/movt pairs per register to annotate inline!
    movw_regs: dict[str, int] = {}
    for line in proc.stdout.splitlines():
        m = re.match(r"^\s*([0-9a-f]+):\s+([0-9a-f ]+)\t(.*)$", line)
        if not m:
            continue
        va = int(m.group(1), 16)
        ins = m.group(3).strip()
        note = ""
        # Annotate bl target
        mb = re.search(r"\bbl(?:\.w)?\s+([0-9a-f]+)\b", ins)
        if mb:
            dst = int(mb.group(1), 16)
            if dst in annotations:
                note = f"  ; -> {annotations[dst]}"
        # Track movw / movt
        mw = re.search(r"\bmovw\s+(r\d+|ip|lr),\s+#(\d+)\b", ins)
        if mw:
            movw_regs[mw.group(1)] = int(mw.group(2))
        mt = re.search(r"\bmovt\s+(r\d+|ip|lr),\s+#(\d+)\b", ins)
        if mt and mt.group(1) in movw_regs:
            full_va = (int(mt.group(2)) << 16) | movw_regs[mt.group(1)]
            if full_va in annotations:
                note = f"  ; = {annotations[full_va]} (0x{full_va:08x})"
            else:
                note = f"  ; = 0x{full_va:08x}"
        if not note and va in annotations:
            note = f"  ; [{annotations[va]}]"
        lines.append(f"  {va:08x}: {ins}{note}")
        if len(lines) >= max_lines:
            lines.append(f"  ... (truncated at {max_lines} lines; full end=0x{e_va:08x})")
            break
    return lines


def find_ci_file(root: Path, filename: str) -> Path | None:
    target = filename.lower()
    for dirpath, _, filenames in os.walk(root):
        for fn in filenames:
            if fn.lower() == target:
                return Path(dirpath) / fn
    return None


def resolve_wim_paths(wim_path: Path, index: int, targets: list[str]) -> list[str]:
    proc = subprocess.run(["wimdir", str(wim_path), str(index)], capture_output=True, text=True, check=True)
    want = {t.lower() for t in targets}
    return [line.strip() for line in proc.stdout.splitlines() if line.strip().lower() in want]


def main() -> int:
    ap = argparse.ArgumentParser(description="Analyze & disassemble key functions in Windows ARM32 sdbus.sys")
    ap.add_argument("source", type=Path, help="Path to Windows RT .iso, install.wim, or sdbus.sys")
    ap.add_argument("--index", type=int, default=1, help="WIM image index (default: 1)")
    ap.add_argument("--out", type=Path, default=None, help="Optional path to save full text report")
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
            subprocess.run(
                ["wimextract", str(wim_path), str(args.index), *targets, f"--dest-dir={out_dir}", "--no-acls"],
                check=True,
                stdout=subprocess.DEVNULL,
            )
            inf_path = find_ci_file(out_dir, "sdbus.inf")
            sys_path = find_ci_file(out_dir, "sdbus.sys")

        report: list[str] = []
        if inf_path and inf_path.is_file():
            report.append(format_inf_models(inf_path))

        if not sys_path or not sys_path.is_file():
            print("ERROR: sdbus.sys not found", file=sys.stderr)
            return 1

        raw = sys_path.read_bytes()
        pe = parse_pe(raw)
        thunks = find_thunk_targets(raw, pe)

        report.append(f"\n=== [2] sdbus.sys Imports & .pdata ({len(pe['funcs'])} funcs, {len(thunks)} thunks) ===")
        for dll, funcs in pe["imports"].items():
            if dll.lower() == "hal.dll":
                report.append(f"  ALL {dll}: " + ", ".join(f"{n}@0x{va:08x}" for va, n in funcs))
            else:
                key_f = [
                    f"{n}@0x{va:08x}"
                    for va, n in funcs
                    if any(k in n for k in ("PoFx", "ConnectInterrupt", "Dma", "Acpi", "Power"))
                ]
                report.append(f"  KEY {dll}: " + ", ".join(key_f))

        # Build master symbol annotation table (IAT + thunks + key strings)
        str_names = [
            "CompatType",
            "OverrideFlags",
            "DmaMethod",
            "NonremovableDevice",
            "DisablePolling",
            "DisableHS200Support",
            "DisableRuntimePower",
            "EnablePollCmdResponse",
            "FunctionBlockIndex",
            "HostRevision",
            "Interrupt detected in ISR",
            "CardPresenceCheckDelay",
            "ResetDelay",
        ]
        str_vas = find_utf16_string_vas(raw, pe, str_names)
        annotations: dict[int, str] = {}
        annotations.update(pe["iat_by_va"])
        annotations.update(thunks)
        annotations.update(str_vas)

        # Find key call sites via IAT movw/movt or thunk BL
        key_api_names = (
            "IoConnectInterruptEx",
            "PoFxPowerControl",
            "PoFxRegisterDevice",
            "PoFxStartDevicePowerManagement",
        )
        key_iat = {va: name for va, name in pe["iat_by_va"].items() if any(k in name for k in key_api_names)}
        key_thunks = {va: name for va, name in thunks.items() if any(k in name for k in key_api_names)}

        api_refs = scan_movw_movt_refs(raw, pe, key_iat) + scan_bl_callers(raw, pe, key_thunks)
        str_refs = scan_movw_movt_refs(raw, pe, str_vas)
        compat_sites = scan_compat10_sites(raw, pe)

        # Also find any function referencing SDHCI +0xFC directly (ldrh.w [rn, #0xfc])
        fc_funcs: list[tuple[int, str]] = []
        ib = pe["image_base"]
        for sec in pe["sections"]:
            if not (sec["chars"] & 0x20000000):
                continue
            sraw = raw[sec["rptr"] : sec["rptr"] + sec["rsize"]]
            bva = ib + sec["vaddr"]
            for off in range(0, len(sraw) - 3, 2):
                hw1, hw2 = struct.unpack_from("<HH", sraw, off)
                if (hw1 & 0xFFF0) == 0xF8B0 and (hw2 & 0x0FFF) == 0x0FC:
                    fc_funcs.append((bva + off, f"ldrh.w +0xFC ({sec['name']})"))

        objdump = find_arm_objdump()
        report.append(f"\n=== [3] Key Cross-References (objdump={objdump}) ===")
        for va, dst, name in api_refs:
            fb, fe = find_enclosing_func(pe, va)
            report.append(f"  [API] 0x{va:08x} (func 0x{fb:08x}..0x{fe:08x}) -> {name}")
        for va, dst, name in str_refs:
            fb, fe = find_enclosing_func(pe, va)
            report.append(f"  [STR] 0x{va:08x} (func 0x{fb:08x}..0x{fe:08x}) -> {name}")
        for va, desc in compat_sites:
            fb, fe = find_enclosing_func(pe, va)
            report.append(f"  [C10] 0x{va:08x} (func 0x{fb:08x}..0x{fe:08x}): {desc}")
        for va, desc in fc_funcs[:8]:
            fb, fe = find_enclosing_func(pe, va)
            report.append(f"  [0FC] 0x{va:08x} (func 0x{fb:08x}..0x{fe:08x}): {desc}")

        if objdump:
            dumped_funcs: set[int] = set()
            func_starts = {b | 1: f"func_0x{b:08x}" for b, _ in pe["funcs"]}

            def dump_func(label: str, va: int, max_lines: int = 160) -> list[str]:
                fb, fe = find_enclosing_func(pe, va)
                if fb in dumped_funcs:
                    return []
                dumped_funcs.add(fb)
                report.append(f"\n--- FUNC 0x{fb:08x}..0x{fe:08x} [{label}] (hit 0x{va:08x}) ---")
                d = disasm_range(objdump, raw, pe, fb, fe, annotations, tmp_dir, max_lines=max_lines)
                report.extend(d)
                return d

            # 1. IoConnectInterruptEx & PoFx* callers (and auto-follow ISR pointer!)
            isr_candidates: list[int] = []
            for va, _, name in api_refs:
                dlines = dump_func(name, va, max_lines=140)
                if "ConnectInterrupt" in name:
                    for dl in dlines:
                        m = re.search(r"; = 0x([0-9a-f]{8})", dl)
                        if m:
                            cand = int(m.group(1), 16)
                            if cand in func_starts:
                                isr_candidates.append(cand)
            for isr_va in isr_candidates:
                dump_func("ISR_FROM_IoConnectInterruptEx", isr_va, max_lines=180)

            # 2. Any ldrh +0xFC functions
            for va, desc in fc_funcs[:4]:
                dump_func(desc, va, max_lines=140)

            # 3. CompatType == 10 sites
            for va, desc in compat_sites:
                fb, fe = find_enclosing_func(pe, va)
                if fb in dumped_funcs:
                    continue
                dumped_funcs.add(fb)
                w_start = max(fb, va - 0x40)
                w_end = min(fe, va + 0xB0)
                report.append(f"\n--- WINDOW 0x{w_start:08x}..0x{w_end:08x} (func 0x{fb:08x}..0x{fe:08x}) [{desc}] ---")
                report.extend(disasm_range(objdump, raw, pe, w_start, w_end, annotations, tmp_dir, max_lines=110))

            # 4. Registry parser (OverrideFlags / NonremovableDevice / CompatType)
            for va, _, name in str_refs:
                if any(k in name for k in ("OverrideFlags", "NonremovableDevice", "CompatType", "DisablePolling")):
                    dump_func(f"REG {name}", va, max_lines=160)

        text_out = "\n".join(report) + "\n"
        if args.out:
            out_p = args.out.expanduser().resolve()
            out_p.write_text(text_out, encoding="utf-8")
            print(f"[OK] Report written to {out_p} ({len(text_out)} bytes, {len(report)} lines)")
            cut = text_out.find("\n--- ")
            print(text_out[:cut] if cut > 0 else text_out)
        else:
            print(text_out)
        return 0
    finally:
        if iso_mounted:
            subprocess.run(["umount", str(mnt_iso)], check=False)
        shutil.rmtree(tmp_dir, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())

