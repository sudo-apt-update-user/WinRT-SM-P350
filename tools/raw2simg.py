#!/usr/bin/env python3
"""
raw2simg.py — Conversor puro Python 3 de imagen cruda (raw) a Android Sparse Image (.simg).

Compatible con lk2nd (cmd_flash_mmc_sparse_img) y fastboot flash en Ubuntu sin
depender de paquetes externos. Omite bloques de ceros usando CHUNK_TYPE_DONT_CARE
(y rellena el primer y último MiB con CHUNK_TYPE_FILL=0 para garantizar limpieza
de cabeceras NTFS/FAT32 en la eMMC).
"""

from __future__ import annotations

import argparse
import os
import struct
import sys
from pathlib import Path

SPARSE_HEADER_MAGIC = 0xED26FF3A
SPARSE_MAJOR_VERSION = 1
SPARSE_MINOR_VERSION = 0
FILE_HDR_SZ = 28
CHUNK_HDR_SZ = 12

CHUNK_TYPE_RAW = 0xCAC1
CHUNK_TYPE_FILL = 0xCAC2
CHUNK_TYPE_DONT_CARE = 0xCAC3

DEFAULT_BLK_SZ = 4096
# Máximo de bloques RAW por chunk (64 MiB) para mantener memoria baja y compatibilidad con fastboot -S
MAX_RAW_BLOCKS_PER_CHUNK = (64 * 1024 * 1024) // DEFAULT_BLK_SZ


def convert_raw_to_sparse(
    src_path: Path,
    dst_path: Path,
    blk_sz: int = DEFAULT_BLK_SZ,
    zero_edge_mb: int = 2,
) -> tuple[int, int, int]:
    """Convierte src_path (raw) a dst_path (Android sparse). Devuelve (total_blks, total_chunks, out_bytes)."""
    if blk_sz % 4096 != 0:
        raise ValueError("blk_sz debe ser múltiplo de 4096")

    raw_size = src_path.stat().st_size
    if raw_size == 0:
        raise ValueError("La imagen de entrada está vacía")

    total_blks = (raw_size + blk_sz - 1) // blk_sz
    edge_blks = (zero_edge_mb * 1024 * 1024) // blk_sz
    zero_block = b"\x00" * blk_sz

    total_chunks = 0

    with src_path.open("rb") as fin, dst_path.open("wb") as fout:
        # Reservar cabecera sparse (se reescribe al final con total_chunks real)
        fout.write(b"\x00" * FILE_HDR_SZ)

        cur_blk = 0
        pending_type: int | None = None
        pending_count = 0
        raw_chunk_hdr_pos = 0
        raw_chunk_blocks = 0

        def flush_non_raw() -> None:
            nonlocal pending_type, pending_count, total_chunks
            if pending_type is None or pending_count == 0:
                return
            if pending_type == CHUNK_TYPE_DONT_CARE:
                fout.write(struct.pack("<HHII", CHUNK_TYPE_DONT_CARE, 0, pending_count, CHUNK_HDR_SZ))
            elif pending_type == CHUNK_TYPE_FILL:
                fout.write(struct.pack("<HHIII", CHUNK_TYPE_FILL, 0, pending_count, CHUNK_HDR_SZ + 4, 0))
            total_chunks += 1
            pending_type = None
            pending_count = 0

        def flush_raw() -> None:
            nonlocal raw_chunk_hdr_pos, raw_chunk_blocks, total_chunks
            if raw_chunk_blocks == 0:
                return
            end_pos = fout.tell()
            fout.seek(raw_chunk_hdr_pos)
            fout.write(
                struct.pack(
                    "<HHII",
                    CHUNK_TYPE_RAW,
                    0,
                    raw_chunk_blocks,
                    CHUNK_HDR_SZ + raw_chunk_blocks * blk_sz,
                )
            )
            fout.seek(end_pos)
            total_chunks += 1
            raw_chunk_blocks = 0

        read_blocks = 1024  # 4 MiB por lectura
        while cur_blk < total_blks:
            batch_blks = min(read_blocks, total_blks - cur_blk)
            buf = fin.read(batch_blks * blk_sz)
            if len(buf) < batch_blks * blk_sz:
                buf = buf + b"\x00" * (batch_blks * blk_sz - len(buf))

            mv = memoryview(buf)
            for i in range(batch_blks):
                blk = mv[i * blk_sz : (i + 1) * blk_sz]
                is_zero = blk == zero_block

                if is_zero:
                    flush_raw()
                    # Primeros y últimos MiB usan FILL=0 explícito para borrar viejos superbloques ext4
                    ztype = (
                        CHUNK_TYPE_FILL
                        if (cur_blk < edge_blks or cur_blk >= total_blks - edge_blks)
                        else CHUNK_TYPE_DONT_CARE
                    )
                    if pending_type == ztype:
                        pending_count += 1
                    else:
                        flush_non_raw()
                        pending_type = ztype
                        pending_count = 1
                else:
                    flush_non_raw()
                    if raw_chunk_blocks == 0:
                        raw_chunk_hdr_pos = fout.tell()
                        fout.write(b"\x00" * CHUNK_HDR_SZ)
                    fout.write(blk)
                    raw_chunk_blocks += 1
                    if raw_chunk_blocks >= MAX_RAW_BLOCKS_PER_CHUNK:
                        flush_raw()

                cur_blk += 1

        flush_raw()
        flush_non_raw()

        out_size = fout.tell()
        fout.seek(0)
        fout.write(
            struct.pack(
                "<IHHHHIIII",
                SPARSE_HEADER_MAGIC,
                SPARSE_MAJOR_VERSION,
                SPARSE_MINOR_VERSION,
                FILE_HDR_SZ,
                CHUNK_HDR_SZ,
                blk_sz,
                total_blks,
                total_chunks,
                0,  # image_checksum (0 = no checksum, estándar Android fastboot)
            )
        )

    return total_blks, total_chunks, out_size


def main() -> int:
    parser = argparse.ArgumentParser(description="Convierte una imagen raw en Android Sparse Image (.simg)")
    parser.add_argument("input", type=Path, help="Imagen cruda de entrada (ej. winrt-userdata.raw)")
    parser.add_argument("output", type=Path, help="Imagen sparse de salida (ej. winrt-userdata.simg)")
    parser.add_argument("--block-size", type=int, default=DEFAULT_BLK_SZ, help="Tamaño de bloque (default: 4096)")
    parser.add_argument("--zero-edge-mb", type=int, default=2, help="MiB inicial/final rellenos con ceros explícitos")
    args = parser.parse_args()

    total_blks, total_chunks, out_size = convert_raw_to_sparse(
        args.input, args.output, blk_sz=args.block_size, zero_edge_mb=args.zero_edge_mb
    )
    in_mb = args.input.stat().st_size / (1024 * 1024)
    out_mb = out_size / (1024 * 1024)
    print(
        f"[raw2simg] OK: {args.input.name} ({in_mb:.1f} MiB) -> {args.output.name} "
        f"({out_mb:.1f} MiB, {total_blks} blocks, {total_chunks} chunks)"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
