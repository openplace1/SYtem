#!/usr/bin/env python3
"""Makes the live USB image: a GPT disk that starts with GRUB on BIOS and on UEFI.

  make_usb_image.py OUT.img KERNEL.elf SYSTEM-DISK.img GRUB-DIR [SYBOOT.EFI [SYBOOT.BIN [MBR.BIN]]]

GRUB-DIR holds boot.img, core.img (i386-pc; grub.cfg on the partition with /boot/sytem.id), BOOTX64.EFI and
BOOTIA32.EFI. Partition 1 is a BIOS boot partition with core.img, partition 2 the EFI system
partition (FAT32) with the EFI loaders, the kernel, grub.cfg and SYSTEM.IMG: the first
partition of SYSTEM-DISK.img, which GRUB loads as a module and the kernel uses as its RAM
disk. With SYBOOT.EFI, SYtem's own boot loader is there too (/boot/syboot.efi) and GRUB's
menu on 64-bit UEFI has an entry that starts it (README: SYboot); with SYBOOT.BIN (SYboot for
BIOS) also on BIOS, through GRUB's ntldr command. With MBR.BIN the BIOS starts SYboot without
GRUB: the MBR is SYboot's and the BIOS boot partition holds SYBOOT.BIN instead of core.img (UEFI
still starts GRUB). The disk installer (apps/disk/install.c) writes the GRUB layout to a hard
disk."""

import pathlib
import struct
import sys
import uuid
import zlib

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from make_demo_disk import write_volume  # noqa: E402

SECTOR = 512
MIB = 2048  # sectors
BIOS_BOOT = uuid.UUID("21686148-6449-6E6F-744E-656564454649")
EFI_SYSTEM = uuid.UUID("C12A7328-F81F-11D2-BA4B-00A0C93EC93B")
ENTRIES = 128

GRUB_CFG = b"""set timeout_style=hidden
set timeout=1
set default=0

# multiboot sets gfxpayload from the kernel's header (text on BIOS), so the VBE mode for the
# desktop is asked for after it; UEFI computers keep their GOP mode
menuentry "SYtem (live: system in RAM)" {
    multiboot /boot/kernel.elf live
    module /boot/system.img
    if [ "$grub_platform" = "pc" ]; then set gfxpayload=1024x768x32,800x600x32,auto; fi
    boot
}

menuentry "SYtem (live, recovery: text mode)" {
    multiboot /boot/kernel.elf live text
    module /boot/system.img
    boot
}
"""


def gpt(total, parts, disk_guid):
    """Primary header + entries and backup entries + header for parts [(type, start, end, name)]."""
    entries = bytearray(ENTRIES * 128)
    for index, (kind, start, end, name) in enumerate(parts):
        entry = memoryview(entries)[index * 128:(index + 1) * 128]
        entry[0:16] = kind.bytes_le
        entry[16:32] = uuid.uuid4().bytes_le
        struct.pack_into("<QQQ", entry, 32, start, end, 0)
        encoded = name.encode("utf-16-le")[:72]
        entry[56:56 + len(encoded)] = encoded
    entries_crc = zlib.crc32(entries)
    entry_sectors = len(entries) // SECTOR

    def header(current, backup, entries_lba):
        h = bytearray(SECTOR)
        struct.pack_into("<8sIIIIQQQQ16sQIII", h, 0, b"EFI PART", 0x00010000, 92, 0, 0, current, backup,
                         2 + entry_sectors, total - 2 - entry_sectors, disk_guid.bytes_le, entries_lba,
                         ENTRIES, 128, entries_crc)
        struct.pack_into("<I", h, 16, zlib.crc32(h[:92]))
        return h

    primary = header(1, total - 1, 2)
    backup = header(total - 1, 1, total - 1 - entry_sectors)
    return primary, entries, backup


SYBOOT_ENTRY = b"""
# SYtem's own boot loader (README: SYboot): the same kernel and RAM disk, without GRUB
if [ "$grub_platform" = "efi" ]; then
    if [ "$grub_cpu" = "x86_64" ]; then
        menuentry "SYtem (live, SYboot: own boot loader)" {
            chainloader /boot/syboot.efi
        }
    fi
fi
"""

SYBOOT_BIOS_ENTRY = b"""
# SYboot for BIOS: ntldr loads the whole file at 0x20000 in real mode with the drive in DL
if [ "$grub_platform" = "pc" ]; then
    menuentry "SYtem (live, SYboot: own boot loader)" {
        ntldr /boot/syboot.bin
    }
fi
"""


def main(out, kernel, system_disk, grub_dir, syboot=None, syboot_bin=None, syboot_mbr=None):
    grub_dir = pathlib.Path(grub_dir)
    boot_img = bytearray((grub_dir / "boot.img").read_bytes())
    core = bytearray((grub_dir / "core.img").read_bytes())
    system = pathlib.Path(system_disk).read_bytes()
    # The system volume is the first partition of the demo disk.
    start, count = struct.unpack_from("<II", system, 446 + 8)
    volume = system[start * SECTOR:(start + count) * SECTOR]
    files = {
        "EFI/BOOT/BOOTX64.EFI": (grub_dir / "BOOTX64.EFI").read_bytes(),
        "EFI/BOOT/BOOTIA32.EFI": (grub_dir / "BOOTIA32.EFI").read_bytes(),
        "BOOT/KERNEL.ELF": pathlib.Path(kernel).read_bytes(),
        "BOOT/SYSTEM.IMG": volume,
        "BOOT/GRUB/GRUB.CFG": GRUB_CFG + (SYBOOT_ENTRY if syboot else b"") + (SYBOOT_BIOS_ENTRY if syboot_bin else b""),
        # core.img for BIOS reads grub.cfg from the partition with this file on its disk
        "BOOT/SYTEM.ID": b"SYtem live\n",
    }
    if syboot:
        files["BOOT/SYBOOT.EFI"] = pathlib.Path(syboot).read_bytes()
    if syboot_bin:
        files["BOOT/SYBOOT.BIN"] = pathlib.Path(syboot_bin).read_bytes()
    content = sum(len(data) for data in files.values())
    esp_start = 2 * MIB
    esp_sectors = ((content // SECTOR) * 105 // 100 // MIB + 8) * MIB  # FAT and some room
    total = esp_start + esp_sectors + MIB
    path = pathlib.Path(out)
    with path.open("wb") as disk:
        disk.truncate(total * SECTOR)
    write_volume(path, esp_start, esp_sectors, files, "SYTEMLIVE")

    core_sectors = (len(core) + SECTOR - 1) // SECTOR
    if core_sectors > MIB:
        raise SystemExit("core.img does not fit the BIOS boot partition")
    # diskboot.img (the first sector of core.img) loads the rest from this block list.
    struct.pack_into("<QHH", core, 0x1F4, MIB + 1, core_sectors - 1, 0x820)
    mbr = bytearray(SECTOR)
    if syboot_mbr:
        # SYboot's MBR (boot/syboot/mbr.asm) loads SYBOOT.BIN from the BIOS boot partition
        core = bytearray(files["BOOT/SYBOOT.BIN"])
        core_sectors = (len(core) + SECTOR - 1) // SECTOR
        mbr[:440] = pathlib.Path(syboot_mbr).read_bytes()[:440]
        struct.pack_into("<QH", mbr, 0x1A8, MIB, core_sectors)
    else:
        mbr[:440] = boot_img[:440]
        struct.pack_into("<Q", mbr, 0x5C, MIB)  # boot.img loads core.img from here
        mbr[0x66:0x68] = b"\x90\x90"  # use the drive the BIOS started from
    struct.pack_into("<I", mbr, 440, zlib.crc32(volume[:4096]) & 0xFFFFFFFF)
    mbr[446:462] = struct.pack("<B3sB3sII", 0x80, b"\x00\x02\x00", 0xEE, b"\xff\xff\xff", 1,
                               min(total - 1, 0xFFFFFFFF))
    mbr[510:512] = b"\x55\xAA"
    primary, entries, backup = gpt(total, [(BIOS_BOOT, MIB, 2 * MIB - 1, "BIOS boot"),
                                           (EFI_SYSTEM, esp_start, esp_start + esp_sectors - 1, "SYtem live")],
                                   uuid.uuid4())
    with path.open("r+b") as disk:
        disk.write(mbr)
        disk.write(primary)
        disk.write(entries)
        disk.seek(MIB * SECTOR)
        disk.write(core)
        disk.seek((total - 1 - len(entries) // SECTOR) * SECTOR)
        disk.write(entries)
        disk.write(backup)
    print(path)


if __name__ == "__main__":
    if len(sys.argv) not in (5, 6, 7, 8):
        raise SystemExit(__doc__)
    main(*sys.argv[1:])
