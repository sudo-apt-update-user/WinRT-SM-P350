#!/usr/bin/env python3
"""Repack an SM-T350 (gt58wifi) TWRP boot.img so lk2nd on SM-P350 (gt5note8wifi) boots it in RAM.

Why: lk2nd rejects T350's Qualcomm QCDT table with 'dtb not found' because SM-P350
has a different qcom,board-id. Extracting the first FDT (0xD00DFEED) from QCDT,
appending it directly to the zImage, and setting dt_size = 0 bypasses QCDT matching
while keeping the exact same MSM8916/APQ8016 kernel, USB ADB, and eMMC support.
"""
from __future__ import annotations

import struct
import sys
from pathlib import Path

FDT_MAGIC = b"\xd0\x0d\xfe\xed"


def align_up(n: int, page: int) -> int:
    return ((n + page - 1) // page) * page


def main() -> int:
    if len(sys.argv) < 3:
        print(f"Usage: {sys.argv[0]} <input_twrp.img> <output_twrp_p350.img>", file=sys.stderr)
        return 2

    src = Path(sys.argv[1])
    dst = Path(sys.argv[2])
    raw = src.read_bytes()

    if raw[:8] != b"ANDROID!":
        print("ERROR: Not a valid ANDROID! boot image", file=sys.stderr)
        return 1

    (
        kernel_size,
        kernel_addr,
        ramdisk_size,
        ramdisk_addr,
        second_size,
        second_addr,
        tags_addr,
        page_size,
        dt_size,
        os_ver,
    ) = struct.unpack_from("<10I", raw, 8)

    print(
        f"[repack_twrp] page={page_size} kernel={kernel_size} ramdisk={ramdisk_size} "
        f"second={second_size} dt={dt_size}"
    )

    off = page_size
    kernel = raw[off : off + kernel_size]
    off += align_up(kernel_size, page_size)
    ramdisk = raw[off : off + ramdisk_size]
    off += align_up(ramdisk_size, page_size)
    second = raw[off : off + second_size]
    off += align_up(second_size, page_size)
    dt = raw[off : off + dt_size]

    if dt_size > 0:
        fdt_pos = dt.find(FDT_MAGIC)
        if fdt_pos < 0:
            print("ERROR: Could not find FDT (0xD00DFEED) inside QCDT", file=sys.stderr)
            return 1
        fdt_len = struct.unpack_from(">I", dt, fdt_pos + 4)[0]
        dtb = dt[fdt_pos : fdt_pos + fdt_len]
        print(f"[repack_twrp] Extracted FDT ({fdt_len} bytes) from QCDT offset {fdt_pos}; appending to zImage")
        new_kernel = kernel + dtb
    else:
        print("[repack_twrp] Image already has dt_size=0; copying as-is")
        new_kernel = kernel

    hdr = bytearray(raw[:page_size])
    struct.pack_into("<I", hdr, 8, len(new_kernel))  # kernel_size
    struct.pack_into("<I", hdr, 40, 0)               # dt_size = 0

    out = bytearray(hdr)
    out.extend(new_kernel)
    out.extend(b"\x00" * (align_up(len(new_kernel), page_size) - len(new_kernel)))
    out.extend(ramdisk)
    out.extend(b"\x00" * (align_up(len(ramdisk), page_size) - len(ramdisk)))
    if second_size:
        out.extend(second)
        out.extend(b"\x00" * (align_up(len(second), page_size) - len(second)))

    dst.write_bytes(out)
    print(f"[repack_twrp] Wrote {dst} ({len(out)} bytes, dt_size=0)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
