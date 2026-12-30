#!/usr/bin/env python3
"""Turns SYboot's ELF (linked from 0x1000 by boot/syboot/syboot.ld) into a UEFI application:
a PE32+ image whose one section .text holds the code and data at the same addresses, and a
.reloc section with no fixups, so the firmware may load it anywhere (the code only uses
addresses relative to itself). An ELF with relocations is refused: a pointer stored in data
would be wrong wherever the firmware puts the image.

    make_efi.py SYBOOT.ELF SYBOOT.EFI
"""

import struct
import sys

IMAGE_BASE = 0x10000000
SECTION_ALIGN = 0x1000
FILE_ALIGN = 0x200
TEXT_RVA = 0x1000


def align(value, to):
    return (value + to - 1) // to * to


def read_elf(data):
    if data[:4] != b"\x7fELF" or data[4] != 2 or data[5] != 1:
        raise SystemExit("make_efi: not a little-endian ELF64 file")
    (entry, phoff, shoff) = struct.unpack_from("<QQQ", data, 24)
    phentsize, phnum, shentsize, shnum = struct.unpack_from("<HHHH", data, 54)
    for i in range(shnum):
        sh_type, = struct.unpack_from("<I", data, shoff + i * shentsize + 4)
        sh_size, = struct.unpack_from("<Q", data, shoff + i * shentsize + 32)
        if sh_type in (4, 9) and sh_size:  # SHT_RELA, SHT_REL
            raise SystemExit("make_efi: the ELF has relocations; SYboot must not store addresses in data")
    segments = []
    for i in range(phnum):
        p_type, _, p_offset, p_vaddr, _, p_filesz, p_memsz, _ = struct.unpack_from("<IIQQQQQQ", data,
                                                                                    phoff + i * phentsize)
        if p_type == 1 and p_memsz:
            segments.append((p_offset, p_vaddr, p_filesz, p_memsz))
    if not segments:
        raise SystemExit("make_efi: nothing to load")
    return entry, segments


def build(data):
    entry, segments = read_elf(data)
    low = min(v for _, v, _, _ in segments)
    if low < TEXT_RVA:
        raise SystemExit(f"make_efi: the image starts at {low:#x}, below {TEXT_RVA:#x}")
    end = max(v + m for _, v, _, m in segments)
    file_end = max(v + f for _, v, f, _ in segments)
    body = bytearray(file_end - TEXT_RVA)
    for offset, vaddr, filesz, _ in segments:
        body[vaddr - TEXT_RVA:vaddr - TEXT_RVA + filesz] = data[offset:offset + filesz]
    text_raw = align(len(body), FILE_ALIGN)
    body += bytes(text_raw - len(body))
    reloc_rva = align(end, SECTION_ALIGN)
    # one block without fixups (type 0 entries only pad): the image is relocatable but needs nothing
    reloc = struct.pack("<IIHH", TEXT_RVA, 12, 0, 0)
    reloc_raw = align(len(reloc), FILE_ALIGN)
    image_size = align(reloc_rva + len(reloc), SECTION_ALIGN)
    headers = 0x200
    out = bytearray(headers)
    out[0:2] = b"MZ"
    struct.pack_into("<I", out, 0x3C, 0x40)
    out[0x40:0x44] = b"PE\0\0"
    # COFF: x86-64, two sections, optional header 240 bytes, an executable image
    struct.pack_into("<HHIIIHH", out, 0x44, 0x8664, 2, 0, 0, 0, 240, 0x0222)
    o = 0x58
    struct.pack_into("<HBBIIIII", out, o, 0x20B, 1, 0, text_raw, reloc_raw, align(end, FILE_ALIGN) - file_end
                     if end > file_end else 0, entry, TEXT_RVA)
    struct.pack_into("<Q", out, o + 24, IMAGE_BASE)
    struct.pack_into("<IIHHHHHHI", out, o + 32, SECTION_ALIGN, FILE_ALIGN, 0, 0, 0, 0, 0, 0, 0)
    struct.pack_into("<IIIHH", out, o + 56, image_size, headers, 0, 10, 0)  # subsystem 10: EFI application
    struct.pack_into("<QQQQII", out, o + 72, 0x10000, 0x10000, 0x10000, 0x10000, 0, 16)
    struct.pack_into("<II", out, o + 112 + 5 * 8, reloc_rva, len(reloc))  # base relocation table
    s = o + 240
    struct.pack_into("<8sIIIIIIHHI", out, s, b".text", end - TEXT_RVA, TEXT_RVA, text_raw, headers, 0, 0, 0, 0,
                     0xE0000060)
    struct.pack_into("<8sIIIIIIHHI", out, s + 40, b".reloc", len(reloc), reloc_rva, reloc_raw,
                     headers + text_raw, 0, 0, 0, 0, 0x42000040)
    if s + 80 > headers:
        raise SystemExit("make_efi: headers too large")
    return bytes(out) + bytes(body) + reloc + bytes(reloc_raw - len(reloc))


def main(argv):
    if len(argv) != 3:
        raise SystemExit(__doc__)
    with open(argv[1], "rb") as f:
        data = f.read()
    with open(argv[2], "wb") as f:
        f.write(build(data))


if __name__ == "__main__":
    main(sys.argv)
