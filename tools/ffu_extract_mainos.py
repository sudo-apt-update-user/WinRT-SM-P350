#!/usr/bin/env python3
"""
Pure-Python Microsoft FFU (Full Flash Update) v1/v2 reader, GPT inspector,
MainOS partition extractor and zero-root Qualcomm HAL/driver extractor for Ubuntu.

Supports Windows Phone 8.1 Lumia FFUs (e.g. RM-1066 Lumia 640 XL, RM-1072 Lumia 640,
LG Lancet MSM8916) and Windows 10 IoT Core FFUs (e.g. DragonBoard 410c APQ8016).

Usage:
  python3 tools/ffu_extract_mainos.py firmware.ffu --info
  python3 tools/ffu_extract_mainos.py firmware.ffu --extract-partition MainOS -o MainOS.img
  python3 tools/ffu_extract_mainos.py firmware.ffu --extract-hal ./extracted_apq8016
  python3 tools/ffu_extract_mainos.py --from-ntfs-img MainOS.img --extract-hal ./extracted_apq8016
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
import uuid
from dataclasses import dataclass
from pathlib import Path
from typing import BinaryIO

DRIVER_PATTERNS = (
    "qcsdhc",
    "qcgpio",
    "qci2c",
    "qcspmi",
    "qcpep",
    "qcbam",
    "qcuart",
    "qcadreno",
    "qcdx",
    "qcusb",
    "chipidea",
    "qcpmic",
)

PE_MACHINES = {
    0x01C0: "ARM",
    0x01C4: "ARM32 Thumb-2 (ARMNT)",
    0xAA64: "ARM64",
    0x014C: "x86",
    0x8664: "x64",
}


def align_up(value: int, alignment: int) -> int:
    if alignment <= 0:
        return value
    rem = value % alignment
    return value if rem == 0 else value + (alignment - rem)


def guid_le_to_str(raw: bytes) -> str:
    return str(uuid.UUID(bytes_le=raw)).upper()


@dataclass
class GptPartition:
    index: int
    name: str
    type_guid: str
    unique_guid: str
    first_lba: int
    last_lba: int
    attrs: int
    sector_size: int

    @property
    def start_byte(self) -> int:
        return self.first_lba * self.sector_size

    @property
    def end_byte(self) -> int:
        return (self.last_lba + 1) * self.sector_size

    @property
    def size_bytes(self) -> int:
        return self.end_byte - self.start_byte

    @property
    def size_mib(self) -> float:
        return self.size_bytes / (1024 * 1024)


@dataclass
class FfuInfo:
    path: Path
    chunk_size: int
    block_size: int
    major_version: int
    minor_version: int
    fullflash_major: int
    fullflash_minor: int
    platform_id: str
    os_version: str
    manifest_platform: str
    write_descriptor_count: int
    payload_start: int
    disk_map: dict[int, int]
    disk_end_entries: list[tuple[int, int, int]]
    sector_size: int
    disk_guid: str
    total_lbas: int
    partitions: list[GptPartition]


def parse_manifest_kv(text: str) -> dict[str, str]:
    result: dict[str, str] = {}
    for line in text.splitlines():
        line = line.strip()
        if not line or line.startswith("[") or "=" not in line:
            continue
        k, v = line.split("=", 1)
        k = k.strip()
        v = v.strip()
        if k and k not in result:
            result[k] = v
    return result


def _parse_block_descriptors(
    desc_blob: bytes,
    expected_count: int,
    zero_loc_has_dummy: bool = True,
) -> list[tuple[int, int, list[tuple[int, int]]]] | None:
    """Parse variable-length BLOCK_DATA_ENTRY records.

    Returns list of (payload_block_start, block_count, [(access_method, block_index), ...])
    or None if the descriptor buffer length does not match.
    """
    off = 0
    total_len = len(desc_blob)
    entries: list[tuple[int, int, list[tuple[int, int]]]] = []
    payload_blk = 0

    for _ in range(expected_count):
        if off + 8 > total_len:
            return None
        loc_count, blk_count = struct.unpack_from("<II", desc_blob, off)
        off += 8
        locs: list[tuple[int, int]] = []
        if loc_count == 0:
            if zero_loc_has_dummy:
                if off + 8 > total_len:
                    return None
                off += 8
        else:
            need = loc_count * 8
            if off + need > total_len:
                return None
            for _j in range(loc_count):
                access, blk_idx = struct.unpack_from("<II", desc_blob, off)
                off += 8
                locs.append((access, blk_idx))
        entries.append((payload_blk, blk_count, locs))
        payload_blk += blk_count

    if off != total_len:
        return None
    return entries


def read_virtual_bytes(
    fp: BinaryIO,
    disk_map: dict[int, int],
    payload_start: int,
    block_size: int,
    offset: int,
    length: int,
) -> bytes:
    if length <= 0:
        return b""
    out = bytearray(length)
    pos = 0
    while pos < length:
        cur = offset + pos
        blk_idx = cur // block_size
        in_blk = cur % block_size
        take = min(length - pos, block_size - in_blk)
        p_idx = disk_map.get(blk_idx)
        if p_idx is not None:
            fp.seek(payload_start + p_idx * block_size + in_blk)
            chunk = fp.read(take)
            out[pos : pos + len(chunk)] = chunk
        pos += take
    return bytes(out)


def parse_gpt_from_reader(read_fn) -> tuple[int, str, int, list[GptPartition]]:
    sector_size = 0
    hdr = b""
    for cand_sector in (512, 4096):
        probe = read_fn(cand_sector, 92)
        if len(probe) == 92 and probe[:8] == b"EFI PART":
            sector_size = cand_sector
            hdr = probe
            break

    if sector_size == 0:
        raise ValueError("No se encontró cabecera GPT válida ('EFI PART') en LBA 1 (512B/4096B).")

    (
        _sig,
        _rev,
        _hdr_size,
        _crc32,
        _reserved,
        my_lba,
        alt_lba,
        _first_usable,
        _last_usable,
        disk_guid_raw,
        part_entry_lba,
        num_entries,
        entry_size,
        _entries_crc,
    ) = struct.unpack("<8sIIIIQQQQ16sQIII", hdr)

    if entry_size < 128 or num_entries == 0 or num_entries > 4096:
        raise ValueError(f"Tabla GPT anómala: entries={num_entries}, entry_size={entry_size}")

    entries_raw = read_fn(part_entry_lba * sector_size, num_entries * entry_size)
    partitions: list[GptPartition] = []
    for idx in range(num_entries):
        base = idx * entry_size
        if base + 128 > len(entries_raw):
            break
        ent = entries_raw[base : base + 128]
        type_raw = ent[0:16]
        if type_raw == b"\x00" * 16:
            continue
        uniq_raw = ent[16:32]
        first_lba, last_lba, attrs = struct.unpack_from("<QQQ", ent, 32)
        if first_lba == 0 and last_lba == 0:
            continue
        name = ent[56:128].decode("utf-16le", errors="replace").split("\x00", 1)[0].strip()
        partitions.append(
            GptPartition(
                index=idx + 1,
                name=name or f"part_{idx + 1}",
                type_guid=guid_le_to_str(type_raw),
                unique_guid=guid_le_to_str(uniq_raw),
                first_lba=first_lba,
                last_lba=last_lba,
                attrs=attrs,
                sector_size=sector_size,
            )
        )

    total_lbas = max(my_lba, alt_lba) + 1
    return sector_size, guid_le_to_str(disk_guid_raw), total_lbas, partitions


def parse_ffu(ffu_path: Path) -> FfuInfo:
    with ffu_path.open("rb") as fp:
        # 1. Security Header (32 bytes)
        sec_raw = fp.read(32)
        if len(sec_raw) < 32:
            raise ValueError("Archivo FFU demasiado pequeño (cabecera de seguridad incompleta).")
        sec_cb, sec_sig, chunk_kb, _alg_id, catalog_sz, hash_tbl_sz = struct.unpack("<I12sIIII", sec_raw)
        if sec_sig != b"SignedImage ":
            raise ValueError(
                f"No es un archivo FFU válido (firma esperada 'SignedImage ', encontrada {sec_sig!r})."
            )
        if chunk_kb == 0 or chunk_kb > 65536:
            raise ValueError(f"dwChunkSizeInKb inválido: {chunk_kb}")
        chunk_size = chunk_kb * 1024

        img_hdr_pos = align_up(sec_cb + catalog_sz + hash_tbl_sz, chunk_size)
        fp.seek(img_hdr_pos)

        # 2. Image Header (24 bytes)
        img_raw = fp.read(24)
        if len(img_raw) < 24:
            raise ValueError("Cabecera ImageFlash incompleta.")
        img_cb, img_sig, manifest_len, _img_chunk_kb = struct.unpack("<I12sII", img_raw)
        if img_sig != b"ImageFlash  ":
            raise ValueError(
                f"Firma ImageHeader inválida (esperada 'ImageFlash  ', encontrada {img_sig!r})."
            )
        if img_cb > 24:
            fp.seek(img_cb - 24, os.SEEK_CUR)
        manifest_bytes = fp.read(manifest_len)
        manifest_kv = parse_manifest_kv(manifest_bytes.decode("utf-8", errors="replace"))

        store_hdr_pos = align_up(img_hdr_pos + img_cb + manifest_len, chunk_size)
        fp.seek(store_hdr_pos)

        # 3. Store Header (v1 = 248 bytes, v2 = 248 + extra fields + UTF-16LE device path)
        store_raw = fp.read(248)
        if len(store_raw) < 248:
            raise ValueError("Cabecera StoreHeader incompleta.")
        (
            _update_type,
            major_ver,
            minor_ver,
            ff_major,
            ff_minor,
            platform_raw,
            block_size,
            write_desc_cnt,
            write_desc_len,
            _val_desc_cnt,
            val_desc_len,
            init_tbl_idx,
            init_tbl_cnt,
            _flash_only_idx,
            _flash_only_cnt,
            _final_tbl_idx,
            _final_tbl_cnt,
        ) = struct.unpack("<IHHHH192sIIIIIIIIIII", store_raw)

        platform_id = platform_raw.split(b"\x00", 1)[0].decode("ascii", errors="replace").strip()
        if block_size == 0 or (block_size & (block_size - 1)) != 0:
            raise ValueError(f"dwBlockSizeInBytes inválido: {block_size}")

        v2_extra_candidates = [0]
        if major_ver >= 2:
            # FFU v2 appends: NumOfStores (H), StoreIndex (H), StorePayloadSize (Q), DevicePathLength (H)
            # followed by DevicePathLength UTF-16LE code units.
            v2_hdr_pos = fp.tell()
            v2_raw = fp.read(14)
            if len(v2_raw) < 14:
                raise ValueError("Cabecera StoreHeader v2 incompleta.")
            _num_stores, _store_idx, _store_payload_sz, dev_path_len = struct.unpack("<HHQH", v2_raw)
            v2_extra_candidates = [14 + dev_path_len * 2, 16 + dev_path_len * 2]
            fp.seek(v2_hdr_pos)

        entries = None
        desc_start = 0
        for extra in v2_extra_candidates:
            fp.seek(store_hdr_pos + 248 + extra + val_desc_len)
            desc_start = fp.tell()
            desc_blob = fp.read(write_desc_len)
            if len(desc_blob) != write_desc_len:
                continue
            entries = _parse_block_descriptors(desc_blob, write_desc_cnt, zero_loc_has_dummy=True)
            if entries is None:
                entries = _parse_block_descriptors(desc_blob, write_desc_cnt, zero_loc_has_dummy=False)
            if entries is not None:
                break

        if entries is None:
            raise ValueError(
                f"No se pudo parsear la tabla de bloques FFU (v{major_ver}.{minor_ver}, "
                f"count={write_desc_cnt}, length={write_desc_len})."
            )

        payload_start = align_up(desc_start + write_desc_len, chunk_size)

        # Build virtual disk block map (last-writer wins, skipping InitialTable placeholder GPT)
        disk_map: dict[int, int] = {}
        disk_end_entries: list[tuple[int, int, int]] = []
        init_end = init_tbl_idx + init_tbl_cnt

        for idx, (p_blk_start, blk_cnt, locs) in enumerate(entries):
            if init_tbl_cnt > 0 and init_tbl_idx <= idx < init_end:
                continue
            for access, blk_idx in locs:
                if access == 0:  # DISK_BEGIN
                    for k in range(blk_cnt):
                        disk_map[blk_idx + k] = p_blk_start + k
                elif access == 2:  # DISK_END
                    disk_end_entries.append((blk_idx, blk_cnt, p_blk_start))

        sector_size, disk_guid, total_lbas, partitions = parse_gpt_from_reader(
            lambda off, ln: read_virtual_bytes(fp, disk_map, payload_start, block_size, off, ln)
        )

        return FfuInfo(
            path=ffu_path,
            chunk_size=chunk_size,
            block_size=block_size,
            major_version=major_ver,
            minor_version=minor_ver,
            fullflash_major=ff_major,
            fullflash_minor=ff_minor,
            platform_id=platform_id,
            os_version=manifest_kv.get("OSVersion", ""),
            manifest_platform=manifest_kv.get("DevicePlatformId0", ""),
            write_descriptor_count=write_desc_cnt,
            payload_start=payload_start,
            disk_map=disk_map,
            disk_end_entries=disk_end_entries,
            sector_size=sector_size,
            disk_guid=disk_guid,
            total_lbas=total_lbas,
            partitions=partitions,
        )


def print_ffu_info(info: FfuInfo) -> None:
    plat = info.platform_id or info.manifest_platform or "(desconocido)"
    print("=================================================================")
    print(f" FFU: {info.path.name}")
    print("=================================================================")
    print(f"  Formato FFU  : Store v{info.major_version}.{info.minor_version} (FullFlash {info.fullflash_major}.{info.fullflash_minor})")
    print(f"  Platform ID  : {plat}")
    if info.os_version:
        print(f"  OSVersion    : {info.os_version}")
    print(f"  Chunk / Blk  : {info.chunk_size // 1024} KiB / {info.block_size // 1024} KiB | Descriptores: {info.write_descriptor_count}")
    print(f"  GPT DiskGUID : {info.disk_guid} (sector={info.sector_size} B, total={(info.total_lbas * info.sector_size) // (1024 * 1024)} MiB)")
    print(f"  Particiones  : {len(info.partitions)}")
    for p in info.partitions:
        marker = " <-- MainOS" if p.name.lower() == "mainos" else ""
        print(f"    p{p.index:<2d} {p.name:<18s} {p.size_mib:8.1f} MiB  LBA {p.first_lba}..{p.last_lba}{marker}")


def find_partition(info: FfuInfo, name: str) -> GptPartition:
    target = name.lower()
    for p in info.partitions:
        if p.name.lower() == target:
            return p
    if target == "mainos":
        # Fallback: look for any partition containing "mainos" or largest BasicData partition
        for p in info.partitions:
            if "mainos" in p.name.lower():
                return p
        basic = [p for p in info.partitions if p.type_guid == "EBD0A0A2-B9E5-4433-87C0-68B6B72699C7"]
        if basic:
            basic.sort(key=lambda x: x.size_bytes, reverse=True)
            return basic[0]
    avail = ", ".join(p.name for p in info.partitions)
    raise ValueError(f"Partición '{name}' no encontrada en GPT. Disponibles: {avail}")


def extract_partition_image(info: FfuInfo, part: GptPartition, out_path: Path) -> int:
    """Extract only blocks overlapping `part`, rebased to byte 0 as a sparse raw image."""
    bs = info.block_size
    start_b = part.start_byte
    end_b = part.end_byte
    part_len = part.size_bytes

    first_blk = start_b // bs
    last_blk = (end_b - 1) // bs

    # Sort by payload_block to read input FFU sequentially (much faster!)
    ops: list[tuple[int, int]] = []
    for d_blk in range(first_blk, last_blk + 1):
        p_blk = info.disk_map.get(d_blk)
        if p_blk is not None:
            ops.append((p_blk, d_blk))
    ops.sort(key=lambda x: x[0])

    out_path.parent.mkdir(parents=True, exist_ok=True)
    written_bytes = 0
    with info.path.open("rb") as fin, out_path.open("wb") as fout:
        fout.truncate(part_len)
        total_ops = len(ops)
        last_pct = -1
        for i, (p_blk, d_blk) in enumerate(ops):
            blk_start = d_blk * bs
            blk_end = blk_start + bs
            ov_start = max(blk_start, start_b)
            ov_end = min(blk_end, end_b)
            ov_len = ov_end - ov_start
            if ov_len <= 0:
                continue
            in_blk_off = ov_start - blk_start
            fin.seek(info.payload_start + p_blk * bs + in_blk_off)
            buf = fin.read(ov_len)
            if not buf:
                continue
            # Skip writing all-zero chunks so output stays sparse
            if any(buf):
                fout.seek(ov_start - start_b)
                fout.write(buf)
                written_bytes += len(buf)
            pct = ((i + 1) * 100) // max(1, total_ops)
            if pct >= last_pct + 20 or i + 1 == total_ops:
                last_pct = pct
                print(
                    f"  [FFU->{part.name}] {pct:3d}% ({i + 1}/{total_ops} bloques, {written_bytes / (1024 * 1024):.1f} MiB)",
                    flush=True,
                )

    with out_path.open("rb") as chk:
        boot = chk.read(64)
    fs_tag = "NTFS" if boot[3:11] == b"NTFS    " else ("FAT" if b"FAT" in boot else "RAW")
    print(f"  [OK] Partición '{part.name}' extraída ({fs_tag}, {written_bytes / (1024 * 1024):.1f} MiB útiles / {part.size_mib:.1f} MiB lógicos).")
    return written_bytes


def extract_full_disk_image(info: FfuInfo, out_path: Path) -> None:
    bs = info.block_size
    total_blocks = (info.total_lbas * info.sector_size + bs - 1) // bs
    if info.disk_map:
        total_blocks = max(total_blocks, max(info.disk_map.keys()) + 1)
    for end_idx, blk_cnt, _p in info.disk_end_entries:
        total_blocks = max(total_blocks, max(end_idx, blk_cnt) + 1)

    full_map = dict(info.disk_map)
    for end_idx, blk_cnt, p_blk_start in info.disk_end_entries:
        dest_start = max(0, total_blocks - max(end_idx, blk_cnt))
        for k in range(blk_cnt):
            full_map[dest_start + k] = p_blk_start + k

    ops = sorted(((p_blk, d_blk) for d_blk, p_blk in full_map.items()), key=lambda x: x[0])
    out_path.parent.mkdir(parents=True, exist_ok=True)
    with info.path.open("rb") as fin, out_path.open("wb") as fout:
        fout.truncate(total_blocks * bs)
        for i, (p_blk, d_blk) in enumerate(ops):
            fin.seek(info.payload_start + p_blk * bs)
            buf = fin.read(bs)
            if any(buf):
                fout.seek(d_blk * bs)
                fout.write(buf)
            if (i + 1) % 1000 == 0 or i + 1 == len(ops):
                print(f"  [FFU->IMG] {i + 1}/{len(ops)} bloques...", flush=True)
    print(f"  [OK] Imagen completa guardada en {out_path} ({(total_blocks * bs) / (1024 * 1024):.1f} MiB lógicos).")


def inspect_pe_binary(path: Path) -> str:
    try:
        data = path.read_bytes()
    except OSError as exc:
        return f"error lectura: {exc}"
    if len(data) < 64 or data[:2] != b"MZ":
        return f"NO es PE válido ({len(data)} B)"
    pe_off = struct.unpack_from("<I", data, 0x3C)[0]
    if pe_off + 6 > len(data) or data[pe_off : pe_off + 4] != b"PE\x00\x00":
        return f"cabecera PE inválida ({len(data)} B)"
    machine = struct.unpack_from("<H", data, pe_off + 4)[0]
    arch = PE_MACHINES.get(machine, f"0x{machine:04X}")
    return f"{len(data) / 1024:.1f} KiB, PE {arch}"


def _find_7z_bin() -> str | None:
    for cand in ("7z", "7zz", "7za"):
        found = shutil.which(cand)
        if found:
            return found
    return None


def _extract_from_ntfs_with_7z(ntfs_img: Path, out_dir: Path, seven_zip: str) -> tuple[int, int]:
    print(f"==> Listando tabla NTFS ($MFT) con {Path(seven_zip).name} (sin sudo)...", flush=True)
    proc = subprocess.run(
        [seven_zip, "l", "-slt", "-ba", str(ntfs_img)],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        errors="replace",
    )
    if proc.returncode != 0:
        raise RuntimeError(f"7z falló al listar {ntfs_img}: {proc.stderr.strip()}")

    hal_paths: list[str] = []
    drv_paths: list[str] = []
    hal_re = re.compile(r"^windows/system32/halextqc[^/]*\.dll$", re.IGNORECASE)
    drv_re = re.compile(r"^windows/system32/driverstore/filerepository/([^/]+)/.+$", re.IGNORECASE)
    sys_drv_re = re.compile(r"^windows/system32/drivers/(qc[^/]*\.sys|qcom[^/]*\.sys)$", re.IGNORECASE)

    cur_path = ""
    cur_is_dir = False

    def commit_record() -> None:
        nonlocal cur_path, cur_is_dir
        if not cur_path or cur_is_dir:
            cur_path = ""
            cur_is_dir = False
            return
        norm = cur_path.replace("\\", "/").lstrip("/")
        if ":" not in norm:
            if hal_re.match(norm):
                hal_paths.append(cur_path)
            elif sys_drv_re.match(norm):
                drv_paths.append(cur_path)
            else:
                m = drv_re.match(norm)
                if m:
                    pkg = m.group(1).lower()
                    if any(pat in pkg for pat in DRIVER_PATTERNS):
                        drv_paths.append(cur_path)
        cur_path = ""
        cur_is_dir = False

    for line in proc.stdout.splitlines():
        if not line.strip():
            commit_record()
            continue
        if line.startswith("Path = "):
            cur_path = line[7:]
        elif line.startswith("Folder = "):
            cur_is_dir = line[9:].strip() == "+"
    commit_record()

    want = hal_paths + drv_paths
    if not want:
        print("  [WARN] No se encontraron HalExtQC*.dll ni paquetes Qualcomm en la imagen NTFS.")
        return 0, 0

    hal_out = out_dir / "hal_ext"
    drv_out = out_dir / "drivers"
    hal_out.mkdir(parents=True, exist_ok=True)
    drv_out.mkdir(parents=True, exist_ok=True)

    with tempfile.TemporaryDirectory(prefix="smp350_7z_") as tmp_s:
        tmp_dir = Path(tmp_s)
        list_file = tmp_dir / "files.lst"
        list_file.write_text("\n".join(want) + "\n", encoding="utf-8")
        extract_root = tmp_dir / "out"
        extract_root.mkdir()

        print(f"==> Extrayendo {len(hal_paths)} HAL DLL(s) y {len(drv_paths)} archivo(s) de drivers...", flush=True)
        ex = subprocess.run(
            [seven_zip, "x", "-y", f"-o{extract_root}", str(ntfs_img), f"@{list_file}"],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            errors="replace",
        )
        if ex.returncode not in (0, 1):
            raise RuntimeError(f"7z falló al extraer archivos: {ex.stderr.strip()}")

        hal_count = 0
        drv_pkgs: set[str] = set()

        for rel in hal_paths:
            src = extract_root / rel.replace("\\", "/")
            if src.is_file():
                dst = hal_out / src.name
                shutil.copy2(src, dst)
                pe_info = inspect_pe_binary(dst)
                print(f"  [+] HAL extraído: {dst.name} ({pe_info})")
                hal_count += 1

        for rel in drv_paths:
            norm = rel.replace("\\", "/").lstrip("/")
            src = extract_root / norm
            if not src.is_file():
                continue
            sm = sys_drv_re.match(norm)
            if sm:
                dst = drv_out / "system32_drivers" / src.name
                dst.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(src, dst)
                drv_pkgs.add(f"system32_drivers/{src.name}")
                continue
            m = drv_re.match(norm)
            if not m:
                continue
            pkg = m.group(1)
            sub_rel = norm.split("/", 5)[5] if norm.count("/") >= 5 else src.name
            dst = drv_out / pkg / sub_rel
            dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(src, dst)
            drv_pkgs.add(pkg)

        for pkg in sorted(drv_pkgs):
            print(f"  [+] Paquete driver extraído: {pkg}")

        return hal_count, len(drv_pkgs)


def _extract_from_ntfs_with_ntfstools(ntfs_img: Path, out_dir: Path) -> tuple[int, int]:
    ntfsls = shutil.which("ntfsls")
    ntfscat = shutil.which("ntfscat")
    if not ntfsls or not ntfscat:
        raise RuntimeError("Se requiere '7z' (p7zip-full) o 'ntfsls'/'ntfscat' (ntfs-3g) para leer NTFS sin root.")

    print("==> 7z no encontrado; usando ntfsls/ntfscat (ntfs-3g) sin sudo...", flush=True)

    def ls_dir(p: str) -> list[str]:
        res = subprocess.run([ntfsls, "-f", "-p", p, str(ntfs_img)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        if res.returncode != 0:
            return []
        return [x.strip() for x in res.stdout.splitlines() if x.strip()]

    win_dir = next((x for x in ls_dir("/") if x.lower() == "windows"), None)
    if not win_dir:
        raise RuntimeError("No se encontró directorio Windows/ en la imagen NTFS.")
    sys32_dir = next((x for x in ls_dir(f"/{win_dir}") if x.lower() == "system32"), None)
    if not sys32_dir:
        raise RuntimeError(f"No se encontró /{win_dir}/System32 en la imagen NTFS.")

    hal_out = out_dir / "hal_ext"
    hal_out.mkdir(parents=True, exist_ok=True)
    hal_count = 0
    for entry in ls_dir(f"/{win_dir}/{sys32_dir}"):
        if entry.lower().startswith("halextqc") and entry.lower().endswith(".dll"):
            dst = hal_out / entry
            with dst.open("wb") as fout:
                cat = subprocess.run(
                    [ntfscat, "-f", str(ntfs_img), f"/{win_dir}/{sys32_dir}/{entry}"],
                    stdout=fout,
                    stderr=subprocess.PIPE,
                )
            if cat.returncode == 0 and dst.stat().st_size > 0:
                print(f"  [+] HAL extraído: {dst.name} ({inspect_pe_binary(dst)})")
                hal_count += 1
            else:
                dst.unlink(missing_ok=True)
    return hal_count, 0


def extract_hal_from_ntfs_image(ntfs_img: Path, out_dir: Path) -> tuple[int, int]:
    seven_zip = _find_7z_bin()
    if seven_zip:
        return _extract_from_ntfs_with_7z(ntfs_img, out_dir, seven_zip)
    return _extract_from_ntfs_with_ntfstools(ntfs_img, out_dir)


def print_soc_advice(platform_id: str, out_dir: Path, hal_count: int) -> None:
    plat_up = platform_id.upper()
    print("")
    if hal_count > 0:
        print(f"[OK] Extensiones HAL listas en: {out_dir / 'hal_ext'}")
    else:
        print("[WARN] No se extrajo ningún archivo HalExtQC*.dll.")

    if any(tok in plat_up for tok in ("MSM8226", "MSM8926", "P6171", "RM-1066", "RM-1067", "RM-1072", "RM-1073")):
        print("  [INFO] FFU Snapdragon 400 (MSM8226/MSM8926, p. ej. Lumia 640 / 640 XL RM-1066):")
        print("         - USA 'hal_ext/' (HalExtQCTimer.dll y HalExtQCWdogTimer.dll) para arrancar Windows 8.1 RT en SM-P350.")
        print("         - NO mezcles qcpep/qcgpio de 'drivers/' en APQ8016 (relojes/GPIOs distintos).")
    elif any(tok in plat_up for tok in ("APQ8016", "MSM8916")):
        print("  [INFO] FFU Snapdragon 410 (APQ8016/MSM8916): coincide directamente con el SoC de la SM-P350.")


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Lector Microsoft FFU v1/v2 y extractor de MainOS / HAL Qualcomm para SM-P350 (Ubuntu)"
    )
    parser.add_argument("input_path", nargs="?", help="Ruta al archivo .ffu (o imagen raw con --from-ntfs-img)")
    parser.add_argument("--info", "--list", action="store_true", dest="info_only", help="Mostrar cabeceras FFU y tabla GPT sin extraer")
    parser.add_argument("--extract-partition", metavar="NAME", help="Extraer una partición GPT específica (ej. MainOS, EFIESP)")
    parser.add_argument("--full-disk", action="store_true", help="Convertir el FFU completo a imagen raw sparse (.img)")
    parser.add_argument("-o", "--output", help="Ruta de salida para --extract-partition o --full-disk")
    parser.add_argument("--extract-hal", metavar="OUT_DIR", help="Extraer directamente HalExtQC*.dll y drivers Qualcomm a OUT_DIR (sin sudo)")
    parser.add_argument("--from-ntfs-img", action="store_true", help="Tratar input_path como imagen NTFS raw o disco GPT (.img)")
    args = parser.parse_args()

    if not args.input_path:
        parser.print_help()
        return 1

    in_path = Path(args.input_path).expanduser().resolve()
    if not in_path.is_file():
        print(f"ERROR: No existe el archivo '{in_path}'.", file=sys.stderr)
        return 1

    if args.from_ntfs_img:
        out_dir = Path(args.extract_hal or "./extracted_apq8016").expanduser().resolve()
        with in_path.open("rb") as fp:
            head = fp.read(8192)
        if head[3:11] == b"NTFS    ":
            hal_n, drv_n = extract_hal_from_ntfs_image(in_path, out_dir)
            print_soc_advice(in_path.name, out_dir, hal_n)
            print(f"Resumen: {hal_n} HAL DLL(s), {drv_n} paquete(s) de driver en {out_dir}")
            return 0 if hal_n > 0 else 2

        # Otherwise try reading GPT from raw disk image and extracting MainOS slice
        with in_path.open("rb") as fp:
            def read_raw(off: int, ln: int) -> bytes:
                fp.seek(off)
                return fp.read(ln)

            sector_size, disk_guid, _total_lbas, parts = parse_gpt_from_reader(read_raw)
        print(f"==> Imagen de disco GPT detectada (sector={sector_size} B, DiskGUID={disk_guid}, {len(parts)} particiones)")
        dummy_info = FfuInfo(
            path=in_path, chunk_size=0, block_size=0, major_version=0, minor_version=0,
            fullflash_major=0, fullflash_minor=0, platform_id=in_path.name, os_version="",
            manifest_platform="", write_descriptor_count=0, payload_start=0, disk_map={},
            disk_end_entries=[], sector_size=sector_size, disk_guid=disk_guid,
            total_lbas=0, partitions=parts,
        )
        part = find_partition(dummy_info, args.extract_partition or "MainOS")
        with tempfile.TemporaryDirectory(prefix="smp350_raw_") as td:
            part_img = Path(td) / f"{part.name}.img"
            print(f"==> Copiando partición {part.name} ({part.size_mib:.1f} MiB)...")
            with in_path.open("rb") as fin, part_img.open("wb") as fout:
                fin.seek(part.start_byte)
                rem = part.size_bytes
                while rem > 0:
                    chunk = fin.read(min(4 * 1024 * 1024, rem))
                    if not chunk:
                        break
                    fout.write(chunk)
                    rem -= len(chunk)
            hal_n, drv_n = extract_hal_from_ntfs_image(part_img, out_dir)
            print_soc_advice(in_path.name, out_dir, hal_n)
            print(f"Resumen: {hal_n} HAL DLL(s), {drv_n} paquete(s) de driver en {out_dir}")
            return 0 if hal_n > 0 else 2

    info = parse_ffu(in_path)
    print_ffu_info(info)

    if args.info_only and not args.extract_partition and not args.full_disk and not args.extract_hal:
        return 0

    if args.full_disk:
        out_img = Path(args.output or in_path.with_suffix(".img"))
        extract_full_disk_image(info, out_img)
        return 0

    if args.extract_partition and not args.extract_hal:
        part = find_partition(info, args.extract_partition)
        out_img = Path(args.output or f"{part.name}.img")
        extract_partition_image(info, part, out_img)
        return 0

    if args.extract_hal:
        out_dir = Path(args.extract_hal).expanduser().resolve()
        part_name = args.extract_partition or "MainOS"
        part = find_partition(info, part_name)
        print(f"\n==> Extrayendo partición '{part.name}' ({part.size_mib:.1f} MiB) del FFU a directorio temporal...")
        with tempfile.TemporaryDirectory(prefix="smp350_ffu_") as td:
            tmp_mainos = Path(td) / f"{part.name}.img"
            extract_partition_image(info, part, tmp_mainos)
            hal_n, drv_n = extract_hal_from_ntfs_image(tmp_mainos, out_dir)
        print_soc_advice(info.platform_id or info.manifest_platform or in_path.name, out_dir, hal_n)
        print(f"Resumen: {hal_n} HAL DLL(s), {drv_n} paquete(s) de driver en {out_dir}")
        return 0 if hal_n > 0 else 2

    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        sys.exit(1)
