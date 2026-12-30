#!/usr/bin/env python3
"""make_syboot_disk.py GPT.img MBR.img: the disks tools/tests/test_syboot.c reads with SYboot for
BIOS's partitions and FAT32 (bios_core.c): a GPT disk with a BIOS boot partition and an EFI
system partition, and an MBR disk with a FAT32 partition, each with the same files."""
import pathlib
import struct
import sys
import uuid

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from make_demo_disk import write_volume  # noqa: E402
from make_usb_image import BIOS_BOOT, EFI_SYSTEM, MIB, SECTOR, gpt  # noqa: E402

FILES = {
    "BOOT/KERNEL.ELF": bytes((i * 13 + 5) & 255 for i in range(300_001)),
    "BOOT/SYSTEM.IMG": bytes((i * 7 + (i >> 8)) & 255 for i in range(1_500_000)),
    "BOOT/SYBOOT.CFG": b"KERNEL=\\boot\\kernel.elf\r\n",
    "README.TXT": b"SYboot test volume\n",
}
VOLUME = 80 * MIB  # FAT32 wants enough clusters


def make_gpt(path):
    total = 2 * MIB + VOLUME + MIB
    with open(path, "wb") as f:
        f.truncate(total * SECTOR)
    write_volume(pathlib.Path(path), 2 * MIB, VOLUME, FILES, "SYBOOTTEST")
    mbr = bytearray(SECTOR)
    mbr[446:462] = struct.pack("<B3sB3sII", 0, b"\x00\x02\x00", 0xEE, b"\xff\xff\xff", 1, total - 1)
    mbr[510:512] = b"\x55\xAA"
    primary, entries, backup = gpt(total, [(BIOS_BOOT, MIB, 2 * MIB - 1, "BIOS boot"),
                                           (EFI_SYSTEM, 2 * MIB, 2 * MIB + VOLUME - 1, "EFI")], uuid.uuid4())
    with open(path, "r+b") as f:
        f.write(mbr)
        f.write(primary)
        f.write(entries)
        f.seek((total - 1 - len(entries) // SECTOR) * SECTOR)
        f.write(entries)
        f.write(backup)


def make_mbr(path):
    total = MIB + VOLUME
    with open(path, "wb") as f:
        f.truncate(total * SECTOR)
    write_volume(pathlib.Path(path), MIB, VOLUME, FILES, "SYBOOTTEST")
    mbr = bytearray(SECTOR)
    mbr[446:462] = struct.pack("<B3sB3sII", 0x80, b"\x00\x02\x00", 0x0C, b"\xff\xff\xff", MIB, VOLUME)
    mbr[510:512] = b"\x55\xAA"
    with open(path, "r+b") as f:
        f.write(mbr)


if __name__ == "__main__":
    make_gpt(sys.argv[1])
    make_mbr(sys.argv[2])
