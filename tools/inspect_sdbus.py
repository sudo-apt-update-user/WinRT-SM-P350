#!/usr/bin/env python3
"""Read-only offline analyzer & targeted Thumb-2 disassembler for Windows ARM32
sdbus.inf and sdbus.sys (PC-relative literal-pool aware).

Extracts Windows/inf/sdbus.inf and Windows/System32/drivers/sdbus.sys from a
local Windows RT/ARM32 ISO or install.wim into a temporary directory (deleted
automatically on exit — never writes proprietary files into the repository).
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

    def va_to_off(va: int) -> int | None:
        if va < image_base:
            return None
        return rva_to_off(va - image_base)

    def read_u32_va(va: int) -> int | None:
        off = va_to_off(va)
        if off is None or off + 4 > len(data):
            return None
        return struct.unpack_from("<I", data, off)[0]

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
                if (uw & 0x3) != 0:
                    flen = ((uw >> 2) & 0x7FF) * 2
                else:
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
        "va_to_off": va_to_off,
        "read_u32_va": read_u32_va,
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
    ):
        if shutil.which(tool):
            return tool
    return None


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


def scan_pc_literal_refs(data: bytes, pe: dict, target_vas: dict[int, str]) -> list[tuple[int, int, str]]:
    """Find Thumb-1 LDR Rt,[pc,#imm8*4] and Thumb-2 LDR.W Rt,[pc,±imm12] whose literal pool holds a target VA."""
    hits: list[tuple[int, int, str]] = []
    ib = pe["image_base"]
    read_u32 = pe["read_u32_va"]

    for sec in pe["sections"]:
        if not (sec["chars"] & 0x20000000):
            continue
        raw = data[sec["rptr"] : sec["rptr"] + sec["rsize"]]
        base_va = ib + sec["vaddr"]
        n = len(raw)
        off = 0
        while off < n - 1:
            hw1 = struct.unpack_from("<H", raw, off)[0]
            va = base_va + off
            pool_va: int | None = None
            step = 2
            # Thumb-1 LDR Rt, [pc, #imm8*4]: 01001 Rt imm8 -> 0x4800..0x4FFF
            if (hw1 & 0xF800) == 0x4800:
                imm = (hw1 & 0xFF) * 4
                pool_va = ((va + 4) & ~3) + imm
            # Thumb-2 32-bit instruction? (top 5 bits 11101, 11110, 11111)
            elif (hw1 & 0xF800) in (0xE800, 0xF000, 0xF800) and off + 4 <= n:
                hw2 = struct.unpack_from("<H", raw, off + 2)[0]
                step = 4
                if hw1 in (0xF8DF, 0xF85F):
                    imm = hw2 & 0xFFF
                    base = (va + 4) & ~3
                    pool_va = base + imm if hw1 == 0xF8DF else base - imm
            if pool_va is not None:
                val = read_u32(pool_va)
                if val is not None:
                    if val in target_vas:
                        hits.append((va, val, target_vas[val]))
                    elif (val & ~1) in target_vas:
                        hits.append((va, val, target_vas[val & ~1]))
            off += step
    return hits


def scan_reg_helper_calls(data: bytes, pe: dict, helper_vas: dict[int, str], reg_offsets: set[int]) -> list[tuple[int, int, str]]:
    """Find BL to SDHCI read/write helpers preceded within 8 bytes by movs r1, #reg_offset."""
    hits: list[tuple[int, int, str]] = []
    ib = pe["image_base"]
    for sec in pe["sections"]:
        if not (sec["chars"] & 0x20000000):
            continue
        raw = data[sec["rptr"] : sec["rptr"] + sec["rsize"]]
        base_va = ib + sec["vaddr"]
        for off in range(0, len(raw) - 3, 2):
            hw1, hw2 = struct.unpack_from("<HH", raw, off)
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
                if dst not in helper_vas:
                    continue
                # Look back up to 10 bytes for Thumb-1 movs r1, #imm8 (0x2100 | imm8)
                for back in (2, 4, 6, 8, 10):
                    if off - back < 0:
                        break
                    prev = struct.unpack_from("<H", raw, off - back)[0]
                    if (prev & 0xFF00) == 0x2100:
                        ro = prev & 0xFF
                        if ro in reg_offsets:
                            hits.append((base_va + off, ro, f"{helper_vas[dst]}(+0x{ro:02x})"))
                        break
    return hits


def try_read_u16_str(data: bytes, pe: dict, va: int) -> str | None:
    off = pe["va_to_off"](va)
    if off is None or off + 8 > len(data):
        return None
    chunk = data[off : off + 96]
    chars = []
    for i in range(0, len(chunk) - 1, 2):
        ch = struct.unpack_from("<H", chunk, i)[0]
        if ch == 0:
            break
        if 0x20 <= ch <= 0x7E:
            chars.append(chr(ch))
        else:
            return None
    return "".join(chars) if len(chars) >= 4 else None


def disasm_range(
    objdump: str,
    data: bytes,
    pe: dict,
    start_va: int,
    end_va: int,
    annotations: dict[int, str],
    func_starts: set[int],
    tmp_dir: Path,
    max_lines: int = 160,
) -> tuple[list[str], list[int]]:
    sec = pe["va_to_sec"](start_va)
    if sec is None:
        return (["  (VA outside sections)"], [])
    sec_va = pe["image_base"] + sec["vaddr"]
    sec_bin = tmp_dir / f"sec_{sec['name'].strip('.')}_{sec['vaddr']:x}.bin"
    if not sec_bin.exists():
        sec_bin.write_bytes(data[sec["rptr"] : sec["rptr"] + sec["rsize"]])
    s_va = max(sec_va, start_va & ~1)
    e_va = min(sec_va + sec["rsize"], end_va)
    if e_va <= s_va:
        return (["  (empty range)"], [])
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
    proc = subprocess.run(cmd, capture_output=True, text=True)
    lines: list[str] = []
    referenced_funcs: list[int] = []
    read_u32 = pe["read_u32_va"]

    for line in proc.stdout.splitlines():
        m = re.match(r"^\s*([0-9a-f]+):\s+([0-9a-f ]+)\t(.*)$", line)
        if not m:
            continue
        va = int(m.group(1), 16)
        ins = m.group(3).strip()
        note = ""

        # Annotate PC-relative literal pool loads: `@ (0x19370)` or `@ 0x19370`
        mp = re.search(r"@\s*\(?0x([0-9a-f]+)\)?", ins)
        if mp and "[pc," in ins:
            pva = int(mp.group(1), 16)
            val = read_u32(pva)
            if val is not None:
                if val in annotations:
                    note = f"  ; ={annotations[val]} (0x{val:08x})"
                elif (val & ~1) in func_starts and (val & 1):
                    note = f"  ; =func_0x{val & ~1:08x}"
                    referenced_funcs.append(val & ~1)
                else:
                    s = try_read_u16_str(data, pe, val)
                    if s:
                        note = f'  ; =L"{s}" (0x{val:08x})'
                    else:
                        note = f"  ; =0x{val:08x}"

        # Annotate direct BL calls
        mb = re.search(r"\bbl(?:\.w)?\s+0x([0-9a-f]+)\b", ins)
        if mb:
            dst = int(mb.group(1), 16)
            if dst in annotations:
                note = f"  ; -> {annotations[dst]}"

        lines.append(f"  {va:08x}: {ins}{note}")
        if len(lines) >= max_lines:
            lines.append(f"  ... (truncated at {max_lines} lines; func end=0x{e_va:08x})")
            break
    return (lines, referenced_funcs)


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
            targets = resolve_wim_paths(wim_path, args.index, ["/Windows/System32/drivers/sdbus.sys"])
            subprocess.run(
                ["wimextract", str(wim_path), str(args.index), *targets, f"--dest-dir={out_dir}", "--no-acls"],
                check=True,
                stdout=subprocess.DEVNULL,
            )
            sys_path = find_ci_file(out_dir, "sdbus.sys")

        if not sys_path or not sys_path.is_file():
            print("ERROR: sdbus.sys not found", file=sys.stderr)
            return 1

        raw = sys_path.read_bytes()
        pe = parse_pe(raw)
        func_starts = {b for b, _ in pe["funcs"]}

        # Known SDHCI register accessor helpers identified from prior disassembly
        helpers = {
            0x00017C60: "SdhcReadReg16",
            0x00012110: "SdhcWriteReg16",
            0x00018818: "SdhcReadReg32",
        }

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
        ]
        str_vas = find_utf16_string_vas(raw, pe, str_names)

        annotations: dict[int, str] = {}
        annotations.update(pe["iat_by_va"])
        annotations.update(helpers)
        annotations.update(str_vas)

        key_api_names = (
            "IoConnectInterruptEx",
            "PoFxPowerControl",
            "PoFxRegisterDevice",
            "PoFxStartDevicePowerManagement",
            "PoFxActivateComponent",
            "PoFxReportDevicePoweredOn",
        )
        key_iat = {va: name for va, name in pe["iat_by_va"].items() if any(k in name for k in key_api_names)}

        api_refs = scan_pc_literal_refs(raw, pe, key_iat)
        str_refs = scan_pc_literal_refs(raw, pe, str_vas)
        reg_refs = scan_reg_helper_calls(raw, pe, helpers, {0x24, 0x29, 0x2F, 0x30, 0x40, 0xFC})

        objdump = find_arm_objdump()
        report: list[str] = []
        report.append(f"=== [1] PC-Literal & SDHCI Reg Cross-Refs (objdump={objdump}) ===")
        for va, _, name in api_refs:
            fb, fe = find_enclosing_func(pe, va)
            report.append(f"  [API] 0x{va:08x} (func 0x{fb:08x}..0x{fe:08x}) -> {name}")
        for va, _, name in str_refs:
            fb, fe = find_enclosing_func(pe, va)
            report.append(f"  [STR] 0x{va:08x} (func 0x{fb:08x}..0x{fe:08x}) -> {name}")
        for va, ro, desc in reg_refs:
            fb, fe = find_enclosing_func(pe, va)
            report.append(f"  [REG] 0x{va:08x} (func 0x{fb:08x}..0x{fe:08x}) -> {desc}")

        if objdump:
            dumped: set[int] = set()

            def dump_func(label: str, va: int, max_lines: int = 180) -> list[int]:
                fb, fe = find_enclosing_func(pe, va)
                if fb in dumped:
                    return []
                dumped.add(fb)
                report.append(f"\n--- FUNC 0x{fb:08x}..0x{fe:08x} [{label}] (hit 0x{va:08x}) ---")
                lines, refs = disasm_range(objdump, raw, pe, fb, fe, annotations, func_starts, tmp_dir, max_lines=max_lines)
                report.extend(lines)
                return refs

            # 0. Dump SdhcReadReg16 / SdhcReadReg32 helpers themselves (tiny)
            dump_func("SdhcReadReg16", 0x00017C60, max_lines=40)
            dump_func("SdhcReadReg32", 0x00018818, max_lines=40)

            # 1. Dump IoConnectInterruptEx caller & auto-dump ISR function(s) it references!
            isr_funcs: list[int] = []
            for va, _, name in api_refs:
                if "ConnectInterrupt" in name:
                    refs = dump_func(name, va, max_lines=140)
                    isr_funcs.extend(refs)
            for fva in isr_funcs:
                dump_func("ISR_CANDIDATE", fva, max_lines=200)

            # 2. Dump any function touching +0xFC (SLOT_INT_STATUS) or +0x30 (NORMAL_INT_STS) or +0x24 (PRESENT_STATE)
            for va, ro, desc in reg_refs:
                if ro in (0xFC, 0x30):
                    dump_func(desc, va, max_lines=160)
            for va, ro, desc in reg_refs:
                if ro in (0x24, 0x29, 0x2F, 0x40) and len(dumped) < 16:
                    dump_func(desc, va, max_lines=140)

            # 3. Dump PoFxPowerControl & PoFxRegisterDevice callers
            for va, _, name in api_refs:
                if "PoFxPowerControl" in name or "PoFxRegisterDevice" in name:
                    dump_func(name, va, max_lines=140)

            # 4. Dump registry parameter loader (OverrideFlags / NonremovableDevice / DisableRuntimePower)
            for va, _, name in str_refs:
                if any(k in name for k in ("OverrideFlags", "NonremovableDevice", "DisableRuntimePower", "DisablePolling")):
                    dump_func(f"REG {name}", va, max_lines=220)

        text_out = "\n".join(report) + "\n"
        if args.out:
            out_p = args.out.expanduser().resolve()
            out_p.write_text(text_out, encoding="utf-8")
            print(f"[OK] Written {out_p} ({len(text_out)} bytes, {len(report)} lines)")
            cut = text_out.find("\n--- ")
            print(text_out[:cut] if cut > 0 else text_out[:2000])
        else:
            print(text_out)
        return 0
    finally:
        if iso_mounted:
            subprocess.run(["umount", str(mnt_iso)], check=False)
        shutil.rmtree(tmp_dir, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
