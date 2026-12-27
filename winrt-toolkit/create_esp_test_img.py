#!/usr/bin/env python3
"""Creates a GPT FAT32 EFI System Partition (ESP) test microSD image for SM-P350.

Pre-populates the ESP with SM_P350Diag.efi and startup.nsh so the user can test
lk2nd -> EDK2 ARM32 -> SDHC2 microSD -> FAT32 -> SM_P350Diag.efi end-to-end on
real SM-P350 hardware even before deploying a Windows 8.1 RT WIM.
"""

import argparse
import os
import subprocess
import tempfile


def run(cmd: list[str]) -> None:
    print("+", " ".join(cmd))
    subprocess.run(cmd, check=True)


def create_esp_image(output_img: str, diag_efi: str | None, size_mb: int = 64) -> None:
    os.makedirs(os.path.dirname(os.path.abspath(output_img)), exist_ok=True)
    if os.path.exists(output_img):
        os.remove(output_img)

    # Create sparse raw disk image
    run(["truncate", "-s", f"{size_mb}M", output_img])

    # Create GPT with 1 EFI System Partition starting at sector 2048 (1 MiB)
    run([
        "sgdisk",
        "--clear",
        "--new=1:2048:0",
        "--typecode=1:EF00",
        "--change-name=1:SM_P350_ESP",
        output_img,
    ])

    # Format partition 1 as FAT32 in a temporary file and dd into sector 2048
    part_sectors = (size_mb * 1024 * 1024 // 512) - 2048 - 34
    with tempfile.TemporaryDirectory() as td:
        fat_img = os.path.join(td, "esp.fat")
        run(["truncate", "-s", str(part_sectors * 512), fat_img])
        run(["mkfs.vfat", "-F", "32", "-n", "SMP350_ESP", fat_img])

        # Create directory layout expected by Windows 8.1 RT ARM32
        for d in ["::/EFI", "::/EFI/Boot", "::/EFI/Microsoft", "::/EFI/Microsoft/Boot"]:
            run(["mmd", "-i", fat_img, d])

        startup_path = os.path.join(td, "startup.nsh")
        with open(startup_path, "w", encoding="ascii", newline="\r\n") as f:
            f.write(
                "@echo -off\n"
                "echo ============================================================\n"
                "echo  SM-P350 (APQ8016) UEFI ARM32 Bring-Up Test ESP\n"
                "echo ============================================================\n"
                "if exist fs0:\\SM_P350Diag.efi then\n"
                "  fs0:\\SM_P350Diag.efi\n"
                "endif\n"
                "if exist fs0:\\EFI\\Microsoft\\Boot\\bootmgfw.efi then\n"
                "  echo Found bootmgfw.efi! Run fs0:\\EFI\\Microsoft\\Boot\\bootmgfw.efi to boot WinRT.\n"
                "endif\n"
            )
        run(["mcopy", "-i", fat_img, startup_path, "::/startup.nsh"])

        if diag_efi and os.path.exists(diag_efi):
            run(["mcopy", "-i", fat_img, diag_efi, "::/SM_P350Diag.efi"])
            run(["mcopy", "-i", fat_img, diag_efi, "::/EFI/Boot/bootarm.efi"])

        # Write FAT32 partition into GPT image at offset 2048 * 512 = 1 MiB
        run([
            "dd",
            f"if={fat_img}",
            f"of={output_img}",
            "bs=512",
            "seek=2048",
            "conv=notrunc",
            "status=none",
        ])

    print(f"[create_esp_test_img] Created GPT FAT32 ESP image: {output_img} ({size_mb} MB)")


def main() -> None:
    p = argparse.ArgumentParser(description="Create SM-P350 UEFI FAT32 ESP test image")
    p.add_argument("-o", "--output", required=True)
    p.add_argument("--diag-efi", default=None)
    p.add_argument("--size-mb", type=int, default=64)
    args = p.parse_args()
    create_esp_image(args.output, args.diag_efi, args.size_mb)


if __name__ == "__main__":
    main()
