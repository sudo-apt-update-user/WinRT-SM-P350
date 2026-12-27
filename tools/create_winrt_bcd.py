#!/usr/bin/env python3
"""
create_winrt_bcd.py — Generador nativo en Linux/Python 3 de un almacén Windows UEFI BCD
(\\EFI\\Microsoft\\Boot\\BCD) en formato Registry Hive ('regf' v1.5).

No requiere Windows ni bcdboot.exe. Soporta:
  - Modo automático 'locate' (locate=custom:12000002 / locate=custom:22000002),
    compatible con cualquier partición GPT FAT32+NTFS (eMMC 'cache'+'userdata' o microSD).
  - Modo GPT explícito (--disk-guid, --esp-part-guid, --win-part-guid) usando el formato
    exacto BcdDeviceQualifiedPartitionData de 88 bytes de Microsoft.
  - Flags de bring-up SM-P350 (APQ8016 ARM32):
      nointegritychecks=on (0x16000048), testsigning=on (0x16000049),
      onecpu=on (0x26000060, opcional --smp), sos=on (0x26000091),
      bootlog=yes (0x26000090), nocrashautoreboot=yes (0x26000024).
"""

from __future__ import annotations

import argparse
import struct
import time
import uuid
from dataclasses import dataclass, field
from pathlib import Path

REG_SZ = 1
REG_BINARY = 3
REG_DWORD = 4
REG_MULTI_SZ = 7

# GUIDs estándar de Microsoft BCD
BOOTMGR_GUID = "{9dea862c-5cdd-4e70-acc1-f32b344d4795}"
DEFAULT_LOADER_GUID = "{63c1d2e0-8916-4350-a530-000000000001}"
GLOBAL_SETTINGS_GUID = "{7ea2e1ac-2e61-4728-aaa3-896d9d0a9f0e}"
BOOTLOADER_SETTINGS_GUID = "{6efb52bf-1766-41db-a6b3-0ee5eff72bd7}"
DBG_SETTINGS_GUID = "{4636856e-540f-4170-a130-a84776f4c654}"
EMS_SETTINGS_GUID = "{0ce4991b-e6b3-4b16-b23c-5e0d9250e5d9}"
BAD_MEMORY_GUID = "{5189b25c-5558-4bf2-bca4-289b11bd29e2}"


@dataclass
class RegValue:
    kind: int
    data: bytes

    @staticmethod
    def sz(text: str) -> "RegValue":
        return RegValue(REG_SZ, (text + "\x00").encode("utf-16le"))

    @staticmethod
    def multi_sz(items: list[str]) -> "RegValue":
        raw = b"".join((s + "\x00").encode("utf-16le") for s in items) + b"\x00\x00"
        return RegValue(REG_MULTI_SZ, raw)

    @staticmethod
    def dword(val: int) -> "RegValue":
        return RegValue(REG_DWORD, struct.pack("<I", val & 0xFFFFFFFF))

    @staticmethod
    def binary(data: bytes) -> "RegValue":
        return RegValue(REG_BINARY, data)

    @staticmethod
    def bcd_u64(val: int) -> "RegValue":
        return RegValue(REG_BINARY, struct.pack("<Q", val))

    @staticmethod
    def bcd_bool(flag: bool) -> "RegValue":
        return RegValue(REG_BINARY, b"\x01" if flag else b"\x00")


@dataclass
class RegKey:
    name: str
    subkeys: dict[str, "RegKey"] = field(default_factory=dict)
    values: dict[str, RegValue] = field(default_factory=dict)

    def get_or_create(self, *parts: str) -> "RegKey":
        cur = self
        for p in parts:
            if p not in cur.subkeys:
                cur.subkeys[p] = RegKey(p)
            cur = cur.subkeys[p]
        return cur

    def set_value(self, name: str, val: RegValue) -> None:
        self.values[name] = val


def guid_to_gpt_bytes(guid_str: str) -> bytes:
    """Convierte un GUID estándar a los 16 bytes mixed-endian usados por GPT y Windows BCD."""
    u = uuid.UUID(guid_str.strip().strip("{}"))
    return u.bytes_le


def bcd_device_locate(element_id: int) -> bytes:
    """Elemento BCD Device 'locate=custom:<element_id>' (46 bytes exactos)."""
    buf = bytearray(46)
    struct.pack_into("<I", buf, 0x10, 8)           # DeviceType = Locate (8)
    struct.pack_into("<I", buf, 0x18, 0x1E)        # Locate payload size (30)
    struct.pack_into("<I", buf, 0x24, element_id)  # Custom element ID (0x12000002 / 0x22000002)
    return bytes(buf)


def bcd_device_gpt_partition(disk_guid: str, part_guid: str) -> bytes:
    """Elemento BCD Device GPT Qualified Partition (88 bytes exactos, idéntico a bcdboot)."""
    buf = bytearray(88)
    struct.pack_into("<I", buf, 0x10, 6)           # DeviceType = Partition (6)
    struct.pack_into("<I", buf, 0x18, 0x48)        # Data size = 72
    buf[0x20:0x30] = guid_to_gpt_bytes(part_guid)  # Partition Unique GUID
    struct.pack_into("<I", buf, 0x34, 0)           # PartitionType = GPT (0)
    buf[0x38:0x48] = guid_to_gpt_bytes(disk_guid)  # Disk GUID
    return bytes(buf)


def build_bcd_tree(
    description: str = "Windows 8.1 RT (SM-P350)",
    locale: str = "en-US",
    timeout: int = 3,
    onecpu: bool = True,
    testsigning: bool = True,
    nointegritychecks: bool = True,
    sos: bool = True,
    bootlog: bool = True,
    disk_guid: str | None = None,
    esp_part_guid: str | None = None,
    win_part_guid: str | None = None,
    winload_path: str = r"\Windows\system32\winload.efi",
) -> RegKey:
    root = RegKey("BCD00000000")
    desc = root.get_or_create("Description")
    desc.set_value("KeyName", RegValue.sz("BCD00000000"))
    desc.set_value("System", RegValue.dword(1))
    desc.set_value("TreatAsSystem", RegValue.dword(1))

    if disk_guid and esp_part_guid:
        mgr_dev = bcd_device_gpt_partition(disk_guid, esp_part_guid)
    else:
        mgr_dev = bcd_device_locate(0x12000002)

    if disk_guid and win_part_guid:
        win_dev = bcd_device_gpt_partition(disk_guid, win_part_guid)
        os_dev = win_dev
    else:
        win_dev = bcd_device_locate(0x12000002)  # busca \Windows\system32\winload.efi
        os_dev = bcd_device_locate(0x22000002)   # busca \Windows

    def add_object(obj_guid: str, obj_type: int, elements: list[tuple[str, RegValue]]) -> None:
        obj = root.get_or_create("Objects", obj_guid)
        obj.get_or_create("Description").set_value("Type", RegValue.dword(obj_type))
        elems = obj.get_or_create("Elements")
        for eid, val in elements:
            elems.get_or_create(eid).set_value("Element", val)

    # {bootmgr}
    bootmgr_elems: list[tuple[str, RegValue]] = [
        ("11000001", RegValue.binary(mgr_dev)),
        ("12000002", RegValue.sz(r"\EFI\Microsoft\Boot\bootmgfw.efi")),
        ("12000004", RegValue.sz("Windows Boot Manager")),
        ("12000005", RegValue.sz(locale)),
        ("14000006", RegValue.multi_sz([GLOBAL_SETTINGS_GUID])),
        ("23000003", RegValue.sz(DEFAULT_LOADER_GUID)),
        ("24000001", RegValue.multi_sz([DEFAULT_LOADER_GUID])),
        ("25000004", RegValue.bcd_u64(timeout)),
    ]
    if nointegritychecks:
        bootmgr_elems.append(("16000048", RegValue.bcd_bool(True)))
    if testsigning:
        bootmgr_elems.append(("16000049", RegValue.bcd_bool(True)))
    add_object(BOOTMGR_GUID, 0x10100002, bootmgr_elems)

    # {default} Windows 8.1 RT ARM32 OS Loader
    loader_elems: list[tuple[str, RegValue]] = [
        ("11000001", RegValue.binary(win_dev)),
        ("12000002", RegValue.sz(winload_path)),
        ("12000004", RegValue.sz(description)),
        ("12000005", RegValue.sz(locale)),
        ("14000006", RegValue.multi_sz([BOOTLOADER_SETTINGS_GUID])),
        ("16000009", RegValue.bcd_bool(False)), # recoveryenabled = no (evita pantalla Recovery 0xc0000001)
        ("16000060", RegValue.bcd_bool(True)),  # isolatedcontext
        ("21000001", RegValue.binary(os_dev)),
        ("22000002", RegValue.sz(r"\Windows")),
        ("25000020", RegValue.bcd_u64(0)),      # nx = OptIn
        ("250000c2", RegValue.bcd_u64(1)),      # bootmenupolicy = Standard
        ("250000e0", RegValue.bcd_u64(1)),      # bootstatuspolicy = IgnoreAllFailures
        ("26000024", RegValue.bcd_bool(True)),  # nocrashautoreboot = yes (mantener BSOD visible)
    ]
    if nointegritychecks:
        loader_elems.append(("16000048", RegValue.bcd_bool(True)))
    if testsigning:
        loader_elems.append(("16000049", RegValue.bcd_bool(True)))
    if onecpu:
        loader_elems.append(("26000060", RegValue.bcd_bool(True)))  # onecpu = yes
    if bootlog:
        loader_elems.append(("26000090", RegValue.bcd_bool(True)))  # bootlog = yes
    if sos:
        loader_elems.append(("26000091", RegValue.bcd_bool(True)))  # sos = yes
    add_object(DEFAULT_LOADER_GUID, 0x10200003, loader_elems)

    # Objetos heredados estándar
    add_object(
        GLOBAL_SETTINGS_GUID,
        0x20100000,
        [("14000006", RegValue.multi_sz([DBG_SETTINGS_GUID, EMS_SETTINGS_GUID, BAD_MEMORY_GUID]))],
    )
    add_object(
        BOOTLOADER_SETTINGS_GUID,
        0x20200003,
        [("14000006", RegValue.multi_sz([GLOBAL_SETTINGS_GUID]))],
    )
    add_object(DBG_SETTINGS_GUID, 0x20100000, [("15000011", RegValue.bcd_u64(0))])
    add_object(EMS_SETTINGS_GUID, 0x20100000, [("16000020", RegValue.bcd_bool(False))])
    add_object(BAD_MEMORY_GUID, 0x20100000, [])

    return root


# ---------------------------------------------------------------------------
# Escritor mínimo y conforme a especificación de Windows Registry Hive (regf v1.5)
# ---------------------------------------------------------------------------

HBIN_SIZE = 4096
HBIN_HDR_SIZE = 32


def _win_filetime_now() -> int:
    # 100ns ticks desde 1601-01-01
    return int((time.time() + 11644473600) * 10_000_000)


def _minimal_sd() -> bytes:
    """Descriptor de seguridad self-relative mínimo (Owner=SYSTEM, Group=SYSTEM, DACL=Everyone Full)."""
    # SID S-1-5-18 (SYSTEM) = 12 bytes
    sid_sys = bytes([1, 1, 0, 0, 0, 0, 0, 5, 18, 0, 0, 0])
    # SID S-1-1-0 (Everyone) = 12 bytes
    sid_all = bytes([1, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0])
    # ACCESS_ALLOWED_ACE: type=0, flags=0, size=20, mask=0x000F003F (KEY_ALL_ACCESS), sid_all
    ace = struct.pack("<BBHI", 0, 0, 20, 0x000F003F) + sid_all
    # ACL header (8 bytes) + 1 ACE = 28 bytes
    dacl = struct.pack("<BBHHH", 2, 0, 8 + len(ace), 1, 0) + ace
    off_dacl = 20
    off_owner = off_dacl + len(dacl)
    off_group = off_owner + len(sid_sys)
    # SD header: Rev=1, Sbz1=0, Control=0x8004 (SE_SELF_RELATIVE | SE_DACL_PRESENT)
    hdr = struct.pack("<BBHIIII", 1, 0, 0x8004, off_owner, off_group, 0, off_dacl)
    return hdr + dacl + sid_sys + sid_sys


class HiveWriter:
    def __init__(self) -> None:
        self.bins: list[bytearray] = []
        self.cur_bin: bytearray | None = None
        self.cur_bin_base = 0
        self.cur_pos = 0
        self._new_bin()

    def _new_bin(self) -> None:
        if self.cur_bin is not None:
            # Sellar espacio libre restante como celda positiva (no asignada)
            rem = len(self.cur_bin) - self.cur_pos
            if rem >= 8:
                struct.pack_into("<i", self.cur_bin, self.cur_pos, rem)
            self.bins.append(self.cur_bin)
            self.cur_bin_base += len(self.cur_bin)

        b = bytearray(HBIN_SIZE)
        b[0:4] = b"hbin"
        struct.pack_into("<II", b, 4, self.cur_bin_base, HBIN_SIZE)
        self.cur_bin = b
        self.cur_pos = HBIN_HDR_SIZE

    def alloc_cell(self, payload: bytes) -> int:
        """Asigna una celda alineada a 8 bytes y devuelve su offset relativo a la primera hbin."""
        cell_size = (4 + len(payload) + 7) & ~7
        if cell_size > HBIN_SIZE - HBIN_HDR_SIZE:
            raise ValueError(f"Celda demasiado grande ({cell_size} bytes)")
        assert self.cur_bin is not None
        if self.cur_pos + cell_size > len(self.cur_bin):
            self._new_bin()
        offset = self.cur_bin_base + self.cur_pos
        struct.pack_into("<i", self.cur_bin, self.cur_pos, -cell_size)
        self.cur_bin[self.cur_pos + 4 : self.cur_pos + 4 + len(payload)] = payload
        self.cur_pos += cell_size
        return offset

    def patch_cell_u32(self, cell_offset: int, rel_in_payload: int, value: int) -> None:
        bin_idx = cell_offset // HBIN_SIZE
        in_bin = cell_offset % HBIN_SIZE
        target = self.cur_bin if bin_idx == len(self.bins) else self.bins[bin_idx]
        assert target is not None
        struct.pack_into("<I", target, in_bin + 4 + rel_in_payload, value)

    def build(self, root: RegKey, hive_name: str = r"\BCD") -> bytes:
        now = _win_filetime_now()

        # 1. Crear celda 'sk' (security key) compartida con auto-enlaces flink/blink
        sd = _minimal_sd()
        sk_payload = bytearray(struct.pack("<2sHIIII", b"sk", 0, 0, 0, 1, len(sd)) + sd)
        sk_off = self.alloc_cell(bytes(sk_payload))
        # Auto-enlazar flink = blink = sk_off
        self.patch_cell_u32(sk_off, 4, sk_off)
        self.patch_cell_u32(sk_off, 8, sk_off)

        sk_refs = 0

        def write_key(key: RegKey, parent_off: int, is_root: bool = False) -> int:
            nonlocal sk_refs
            sk_refs += 1

            # Escribir valores ('vk') y su lista de offsets
            val_offsets: list[int] = []
            max_vname_bytes = 0
            max_vdata_bytes = 0
            for vname, val in sorted(key.values.items(), key=lambda kv: kv[0].lower()):
                vname_bytes = vname.encode("ascii")
                max_vname_bytes = max(max_vname_bytes, len(vname_bytes) * 2)
                max_vdata_bytes = max(max_vdata_bytes, len(val.data))

                if len(val.data) <= 4:
                    # Inline en el campo data_offset con bit 31 activo en data_size
                    inline_raw = val.data.ljust(4, b"\x00")
                    data_size_field = len(val.data) | 0x80000000
                    data_off_field = struct.unpack("<I", inline_raw)[0]
                else:
                    data_size_field = len(val.data)
                    data_off_field = self.alloc_cell(val.data)

                vk = struct.pack(
                    "<2sHIIIHH",
                    b"vk",
                    len(vname_bytes),
                    data_size_field,
                    data_off_field,
                    val.kind,
                    0x0001,  # VALUE_COMP_NAME (ASCII)
                    0,
                ) + vname_bytes
                val_offsets.append(self.alloc_cell(vk))

            val_list_off = 0xFFFFFFFF
            if val_offsets:
                val_list_off = self.alloc_cell(b"".join(struct.pack("<I", o) for o in val_offsets))

            # Reservar primero esta celda 'nk' para conocer su offset (padre de las subclaves)
            kname_bytes = key.name.encode("ascii")
            flags = 0x0020 | (0x000C if is_root else 0x0000)  # KEY_COMP_NAME (+ ROOT/HIVE_ENTRY)
            nk_placeholder = struct.pack(
                "<2sHQIIIIIIIIIIIIIIIHH",
                b"nk",
                flags,
                now,
                0,                    # access_bits
                parent_off,
                len(key.subkeys),     # num_subkeys
                0,                    # num_volatile_subkeys
                0xFFFFFFFF,           # subkeys_list_off (parcheado abajo)
                0xFFFFFFFF,           # volatile_subkeys_list_off
                len(val_offsets),     # num_values
                val_list_off,
                sk_off,
                0xFFFFFFFF,           # class_name_off
                0,                    # max_subkey_name_len (parcheado)
                0,                    # max_subkey_class_len
                max_vname_bytes,
                max_vdata_bytes,
                0,                    # work_var
                len(kname_bytes),
                0,                    # class_name_len
            ) + kname_bytes
            nk_off = self.alloc_cell(nk_placeholder)

            # Escribir subclaves ordenadas case-insensitive y su índice 'lh' (hash FNV-like estándar WinXP+)
            if key.subkeys:
                sorted_subs = sorted(key.subkeys.values(), key=lambda k: k.name.lower())
                sub_entries = bytearray(struct.pack("<2sH", b"lh", len(sorted_subs)))
                max_sub_name = 0
                for sub in sorted_subs:
                    max_sub_name = max(max_sub_name, len(sub.name) * 2)
                    sub_off = write_key(sub, nk_off, is_root=False)
                    h = 0
                    for ch in sub.name.upper():
                        h = (h * 37 + ord(ch)) & 0xFFFFFFFF
                    sub_entries += struct.pack("<II", sub_off, h)
                lh_off = self.alloc_cell(bytes(sub_entries))
                # Parchear subkeys_list_off (rel 28) y max_subkey_name_len (rel 52) en payload nk
                self.patch_cell_u32(nk_off, 28, lh_off)
                self.patch_cell_u32(nk_off, 52, max_sub_name)

            return nk_off

        root_off = write_key(root, 0xFFFFFFFF, is_root=True)
        # Actualizar refcount de la celda sk (offset 12 dentro del payload sk)
        self.patch_cell_u32(sk_off, 12, sk_refs)

        # Finalizar último hbin
        assert self.cur_bin is not None
        rem = len(self.cur_bin) - self.cur_pos
        if rem >= 8:
            struct.pack_into("<i", self.cur_bin, self.cur_pos, rem)
        self.bins.append(self.cur_bin)
        bins_data = b"".join(self.bins)

        # Cabecera base 'regf' (4096 bytes)
        hdr = bytearray(4096)
        hdr[0:4] = b"regf"
        struct.pack_into("<II", hdr, 4, 1, 1)                # PrimarySeq = SecondarySeq = 1
        struct.pack_into("<Q", hdr, 12, now)                 # Timestamp
        struct.pack_into("<IIII", hdr, 20, 1, 5, 0, 1)       # Major=1, Minor=5, Type=0, Format=1
        struct.pack_into("<II", hdr, 36, root_off, len(bins_data))
        struct.pack_into("<I", hdr, 44, 1)                   # Clustering factor = 1
        fname_u16 = hive_name.encode("utf-16le")[:64]
        hdr[48 : 48 + len(fname_u16)] = fname_u16

        # Checksum XOR32 de los primeros 508 bytes (127 dwords)
        cksum = 0
        for i in range(0, 508, 4):
            cksum ^= struct.unpack_from("<I", hdr, i)[0]
        if cksum == 0:
            cksum = 1
        elif cksum == 0xFFFFFFFF:
            cksum = 0xFFFFFFFE
        struct.pack_into("<I", hdr, 508, cksum)

        return bytes(hdr) + bins_data


def main() -> int:
    parser = argparse.ArgumentParser(description="Genera un almacén Windows UEFI BCD nativo en Linux")
    parser.add_argument("-o", "--output", type=Path, required=True, help="Archivo BCD de salida")
    parser.add_argument("--description", default="Windows 8.1 RT (SM-P350)", help="Nombre en el menú de arranque")
    parser.add_argument("--locale", default="en-US", help="Locale BCD (default: en-US)")
    parser.add_argument("--timeout", type=int, default=3, help="Timeout en segundos (default: 3)")
    parser.add_argument("--smp", action="store_true", help="Desactivar onecpu (usar los 4 núcleos)")
    parser.add_argument("--disk-guid", default=None, help="GPT Disk GUID explícito (opcional; por defecto usa locate)")
    parser.add_argument("--esp-part-guid", default=None, help="GPT Unique Partition GUID de la ESP (cache)")
    parser.add_argument("--win-part-guid", default=None, help="GPT Unique Partition GUID de Windows (userdata)")
    parser.add_argument(
        "--winload-path",
        default=r"\Windows\system32\winload.efi",
        help=r"Ruta de winload.efi (ej: \Windows\System32\Boot\winload.efi para Win10 IoT Core)",
    )
    args = parser.parse_args()

    tree = build_bcd_tree(
        description=args.description,
        locale=args.locale,
        timeout=args.timeout,
        onecpu=not args.smp,
        disk_guid=args.disk_guid,
        esp_part_guid=args.esp_part_guid,
        win_part_guid=args.win_part_guid,
        winload_path=args.winload_path,
    )
    hive_bytes = HiveWriter().build(tree)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(hive_bytes)

    mode = "GPT explícito" if (args.disk_guid and args.win_part_guid) else "locate automático"
    print(
        f"[create_winrt_bcd] Escrito {args.output} ({len(hive_bytes)} bytes, modo={mode}, "
        f"onecpu={'OFF/SMP' if args.smp else 'ON/UP'}, testsigning=ON, nointegritychecks=ON, sos=ON)"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
