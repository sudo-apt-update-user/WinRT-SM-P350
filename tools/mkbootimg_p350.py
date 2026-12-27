#!/usr/bin/env python3
"""Android Boot Image v0 packer for Samsung Galaxy Tab A 8.0 S-Pen (SM-P350 / APQ8016).

Builds standard Android boot images (compatible with Samsung aboot and lk2nd fastboot)
with optional DTB append, Samsung SEANDROIDENFORCE footer, and Odin-flashable .tar output.
"""

import argparse
import hashlib
import os
import struct
import tarfile

BOOT_MAGIC = b"ANDROID!"
SEANDROID_FOOTER = b"SEANDROIDENFORCE"


def align_up(value: int, page_size: int) -> int:
    return (value + page_size - 1) // page_size * page_size


def pad_bytes(data: bytes, page_size: int) -> bytes:
    rem = len(data) % page_size
    if rem == 0:
        return data
    return data + b"\x00" * (page_size - rem)


def build_bootimg(
    kernel_path: str,
    output_path: str,
    ramdisk_path: str | None = None,
    dtb_path: str | None = None,
    cmdline: str = "",
    board: str = "",
    base: int = 0x80000000,
    kernel_offset: int = 0x00008000,
    ramdisk_offset: int = 0x02000000,
    second_offset: int = 0x00F00000,
    tags_offset: int = 0x01E00000,
    page_size: int = 2048,
    append_dtb: bool = False,
    seandroid: bool = False,
    odin_tar_path: str | None = None,
    odin_member_name: str = "boot.img",
) -> None:
    with open(kernel_path, "rb") as f:
        kernel = f.read()

    ramdisk = b""
    if ramdisk_path:
        with open(ramdisk_path, "rb") as f:
            ramdisk = f.read()

    dt_data = b""
    if dtb_path:
        with open(dtb_path, "rb") as f:
            dtb_bytes = f.read()
        if append_dtb:
            kernel = kernel + dtb_bytes
        else:
            dt_data = dtb_bytes

    kernel_addr = base + kernel_offset
    ramdisk_addr = base + ramdisk_offset
    second_addr = base + second_offset
    tags_addr = base + tags_offset

    # Compute SHA-1 ID exactly as AOSP mkbootimg does (kernel, ramdisk, second, dt)
    sha = hashlib.sha1()
    sha.update(kernel)
    sha.update(struct.pack("<I", len(kernel)))
    sha.update(ramdisk)
    sha.update(struct.pack("<I", len(ramdisk)))
    sha.update(b"")
    sha.update(struct.pack("<I", 0))
    if dt_data:
        sha.update(dt_data)
        sha.update(struct.pack("<I", len(dt_data)))
    img_id = sha.digest().ljust(32, b"\x00")

    name_bytes = board.encode("ascii")[:16].ljust(16, b"\x00")
    cmdline_bytes = cmdline.encode("ascii")
    if len(cmdline_bytes) > 512 + 1024:
        raise ValueError("cmdline exceeds maximum Android bootimg length")
    cmdline_main = cmdline_bytes[:512].ljust(512, b"\x00")
    cmdline_extra = cmdline_bytes[512:].ljust(1024, b"\x00")

    # Android boot_img_hdr v0 (with Qualcomm dt_size in unused[0])
    header = struct.pack(
        "<8s10I16s512s32s1024s",
        BOOT_MAGIC,
        len(kernel),
        kernel_addr,
        len(ramdisk),
        ramdisk_addr,
        0,  # second_size
        second_addr,
        tags_addr,
        page_size,
        len(dt_data),  # dt_size (QCOM) / header_version=0
        0,  # os_version
        name_bytes,
        cmdline_main,
        img_id,
        cmdline_extra,
    )
    header = pad_bytes(header, page_size)

    image = bytearray()
    image.extend(header)
    image.extend(pad_bytes(kernel, page_size))
    if ramdisk:
        image.extend(pad_bytes(ramdisk, page_size))
    if dt_data:
        image.extend(pad_bytes(dt_data, page_size))
    if seandroid:
        image.extend(SEANDROID_FOOTER)

    os.makedirs(os.path.dirname(os.path.abspath(output_path)), exist_ok=True)
    with open(output_path, "wb") as f:
        f.write(image)

    print(
        f"[mkbootimg_p350] Wrote {output_path} ({len(image)} bytes; "
        f"kernel={len(kernel)}, ramdisk={len(ramdisk)}, dt={len(dt_data)}, "
        f"seandroid={seandroid})"
    )

    if odin_tar_path:
        os.makedirs(os.path.dirname(os.path.abspath(odin_tar_path)), exist_ok=True)
        with tarfile.open(odin_tar_path, "w", format=tarfile.USTAR_FORMAT) as tf:
            tf.add(output_path, arcname=odin_member_name)
        print(f"[mkbootimg_p350] Wrote Odin archive {odin_tar_path} (member={odin_member_name})")


def main() -> None:
    p = argparse.ArgumentParser(description="Build Android boot image for SM-P350")
    p.add_argument("--kernel", required=True)
    p.add_argument("--ramdisk", default=None)
    p.add_argument("--dtb", default=None)
    p.add_argument("--append-dtb", action="store_true")
    p.add_argument("--cmdline", default="")
    p.add_argument("--board", default="SM-P350")
    p.add_argument("--base", type=lambda x: int(x, 0), default=0x80000000)
    p.add_argument("--kernel-offset", type=lambda x: int(x, 0), default=0x00008000)
    p.add_argument("--ramdisk-offset", type=lambda x: int(x, 0), default=0x02000000)
    p.add_argument("--tags-offset", type=lambda x: int(x, 0), default=0x01E00000)
    p.add_argument("--pagesize", type=int, default=2048)
    p.add_argument("--seandroid", action="store_true")
    p.add_argument("--odin-tar", default=None)
    p.add_argument("--odin-member", default="boot.img")
    p.add_argument("-o", "--output", required=True)
    args = p.parse_args()

    build_bootimg(
        kernel_path=args.kernel,
        output_path=args.output,
        ramdisk_path=args.ramdisk,
        dtb_path=args.dtb,
        cmdline=args.cmdline,
        board=args.board,
        base=args.base,
        kernel_offset=args.kernel_offset,
        ramdisk_offset=args.ramdisk_offset,
        tags_offset=args.tags_offset,
        page_size=args.pagesize,
        append_dtb=args.append_dtb,
        seandroid=args.seandroid,
        odin_tar_path=args.odin_tar,
        odin_member_name=args.odin_member,
    )


if __name__ == "__main__":
    main()
