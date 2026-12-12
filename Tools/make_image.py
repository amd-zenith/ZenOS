#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# SPDX-FileCopyrightText: 2026 Antonio Vázquez Blanco
#
# @file make_image.py
# Build a bootable UEFI disk image from an EFI executable.
#
# The image is a GPT disk, which is what real firmware offers as a boot entry,
# holding one EFI System Partition (FAT16) with:
#   /EFI/BOOT/BOOTX64.EFI
#   /startup.nsh
#
# Write it to a USB stick or mount it as virtual media:
#   python Tools/make_image.py ZenOS.efi -o ZenOS.img
#
# Pure Python (pyfatfs), so it runs anywhere without mtools/mkfs.vfat:
#   python -m pip install -r Tools/requirements.txt

import argparse
import struct
import sys
import tempfile
import uuid
import zlib
from pathlib import Path

from pyfatfs.PyFat import PyFat
from pyfatfs.PyFatFS import PyFatFS

# pyfatfs workarounds (as of 1.1.0 on Python 3.14): its clean-shutdown bookkeeping
# raises KeyError on a freshly mkfs'd FAT16 volume. We don't need the dirty bit
# for a throwaway boot image, so neutralise it.
PyFat._mark_clean = lambda self: None
PyFat._mark_dirty = lambda self: None

# EFI System Partition type GUID
ESP_TYPE = uuid.UUID("C12A7328-F81F-11D2-BA4B-00A0C93EC93B")
SEC = 512


def _make_fat(path: Path, size_bytes: int, efi_data: bytes) -> None:
    """Create a FAT16 volume of size_bytes at path holding ZenOS.efi as BOOTX64.EFI."""
    with path.open("wb") as f:   # pre-allocate; mkfs opens, doesn't create
        f.truncate(size_bytes)

    pf = PyFat()
    pf.mkfs(str(path), PyFat.FAT_TYPE_FAT16, size=size_bytes, label="ZENOS")
    try:
        pf.close()
    except Exception:
        pass

    fs = PyFatFS(str(path))
    try:
        fs.makedirs("/EFI/BOOT", recreate=True)
        with fs.openbin("/EFI/BOOT/BOOTX64.EFI", "w") as g:
            g.write(efi_data)
        with fs.openbin("/startup.nsh", "w") as g:
            g.write(b"\\EFI\\BOOT\\BOOTX64.EFI\r\n")
    finally:
        fs.close()

    # Verify the round-trip before anyone tries to boot it.
    fs = PyFatFS(str(path))
    try:
        size = fs.getsize("/EFI/BOOT/BOOTX64.EFI")
    finally:
        fs.close()
    if size != len(efi_data):
        sys.exit(f"error: BOOTX64.EFI size mismatch in the image ({size} != {len(efi_data)})")


def _read_efi(efi_path: Path) -> bytes:
    if not efi_path.is_file():
        sys.exit(f"error: EFI not found: {efi_path}")
    return efi_path.read_bytes()


def make_gpt_image(efi_path: Path, out_img: Path, esp_mb: int = 32, align: int = 2048) -> Path:
    """
    Build a GPT-partitioned disk image with a single EFI System Partition
    (FAT16) holding ZenOS.efi.
    """
    efi_data = _read_efi(efi_path)
    esp_sectors = esp_mb * 1024 * 1024 // SEC
    part_first = align
    part_last = part_first + esp_sectors - 1
    total = part_last + 1 + 33                      # + backup GPT (32 array + 1 header)
    backup_hdr = total - 1
    backup_arr = total - 33

    with tempfile.TemporaryDirectory() as tmp:
        esp = Path(tmp) / "esp.fat"
        _make_fat(esp, esp_sectors * SEC, efi_data)
        fat = esp.read_bytes()
    assert len(fat) == esp_sectors * SEC

    disk_guid = uuid.uuid4().bytes_le
    parr = bytearray(128 * 128)
    parr[0:128] = (ESP_TYPE.bytes_le + uuid.uuid4().bytes_le
                   + struct.pack("<QQQ", part_first, part_last, 0)
                   + "ZENOS".encode("utf-16-le").ljust(72, b"\0"))
    parr_crc = zlib.crc32(parr) & 0xffffffff

    def header(cur: int, other: int, arr_lba: int) -> bytes:
        h = bytearray(92)
        h[0:8] = b"EFI PART"
        struct.pack_into("<IIII", h, 8, 0x00010000, 92, 0, 0)       # rev, size, hdrCRC=0, rsvd
        struct.pack_into("<QQQQ", h, 24, cur, other, 34, total - 34)  # cur,bak,firstUsable,lastUsable
        h[56:72] = disk_guid
        struct.pack_into("<Q", h, 72, arr_lba)                      # partition array LBA
        struct.pack_into("<II", h, 80, 128, 128)                    # numParts, partSize
        struct.pack_into("<I", h, 88, parr_crc)
        struct.pack_into("<I", h, 16, zlib.crc32(h) & 0xffffffff)   # header CRC
        return bytes(h)

    mbr = bytearray(SEC)
    mbr[446:446 + 16] = (bytes([0x00, 0x00, 0x02, 0x00, 0xEE, 0xFF, 0xFF, 0xFF])
                         + struct.pack("<I", 1) + struct.pack("<I", min(total - 1, 0xFFFFFFFF)))
    mbr[510], mbr[511] = 0x55, 0xAA

    with out_img.open("wb") as f:
        f.truncate(total * SEC)
        f.seek(0);               f.write(mbr)
        f.seek(1 * SEC);         f.write(header(1, backup_hdr, 2))
        f.seek(2 * SEC);         f.write(parr)
        f.seek(part_first * SEC); f.write(fat)
        f.seek(backup_arr * SEC); f.write(parr)
        f.seek(backup_hdr * SEC); f.write(header(backup_hdr, 1, backup_arr))
    print(f"built {out_img} (GPT, {total * SEC // (1024 * 1024)} MiB; ESP {esp_mb} MiB FAT16 @ LBA {part_first})")
    print(f"  /EFI/BOOT/BOOTX64.EFI <- {efi_path} ({len(efi_data)} bytes)")
    return out_img


def main() -> None:
    ap = argparse.ArgumentParser(description="Build a bootable ZenOS disk image")
    ap.add_argument("efi", type=Path, help="Path to the .efi file")
    ap.add_argument("-o", "--out", type=Path, default=Path("ZenOS.img"),
                    help="Output image (default: ZenOS.img)")
    ap.add_argument("--size-mb", type=int, default=32, help="ESP size in MiB")
    a = ap.parse_args()
    make_gpt_image(a.efi, a.out, a.size_mb)


if __name__ == "__main__":
    main()
