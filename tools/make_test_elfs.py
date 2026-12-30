#!/usr/bin/env python3
"""Write small ELF files that SYtem refuses, each for its own reason: ELF32.ELF (a 32-bit i386
program of the old SYtem), ELFDYN.ELF (dynamically linked, with an interpreter) and ELFTLS.ELF
(thread-local storage). Their code would only exit; the loader must stop them with a clear
message first."""

import struct
import sys
from pathlib import Path

PT_LOAD, PT_INTERP, PT_TLS = 1, 3, 7
BASE = 0x00400000
# mov eax, SYS_EXIT (0); xor ebx, ebx; int 0x80
CODE = bytes([0xB8, 0, 0, 0, 0, 0x31, 0xDB, 0xCD, 0x80])


def elf64(extra):
    """An x86-64 ET_EXEC with one loadable segment and the extra program headers given as
    (type, payload) pairs; payloads follow the headers in the file."""
    count = 1 + len(extra)
    headers_end = 64 + 56 * count
    payloads = b""
    segments = []
    for kind, payload in extra:
        segments.append((kind, headers_end + len(payloads), payload))
        payloads += payload
    code_offset = headers_end + len(payloads)
    size = code_offset + len(CODE)
    ident = b"\x7fELF" + bytes([2, 1, 1, 0]) + bytes(8)
    header = ident + struct.pack("<HHIQQQIHHHHHH", 2, 62, 1, BASE + code_offset, 64, 0, 0, 64, 56,
                                 count, 64, 0, 0)
    table = struct.pack("<IIQQQQQQ", PT_LOAD, 5, 0, BASE, BASE, size, size, 0x1000)
    for kind, offset, payload in segments:
        table += struct.pack("<IIQQQQQQ", kind, 4, offset, BASE + offset, BASE + offset, len(payload),
                             len(payload), 4)
    return header + table + payloads + CODE


def elf32():
    """A static i386 program as the 32-bit SYtem ran it"""
    ident = b"\x7fELF" + bytes([1, 1, 1, 0]) + bytes(8)
    entry = 0x08048000 + 52 + 32
    header = ident + struct.pack("<HHIIIIIHHHHHH", 2, 3, 1, entry, 52, 0, 0, 52, 32, 1, 40, 0, 0)
    size = 52 + 32 + len(CODE)
    table = struct.pack("<8I", PT_LOAD, 0, 0x08048000, 0x08048000, size, size, 5, 0x1000)
    return header + table + CODE


def main(folder):
    out = Path(folder)
    out.mkdir(parents=True, exist_ok=True)
    (out / "elf32.elf").write_bytes(elf32())
    (out / "elfdyn.elf").write_bytes(elf64([(PT_INTERP, b"/lib/ld-linux-x86-64.so.2\0")]))
    (out / "elftls.elf").write_bytes(elf64([(PT_TLS, bytes(16))]))


if __name__ == "__main__":
    if len(sys.argv) != 2:
        raise SystemExit("usage: make_test_elfs.py FOLDER")
    main(sys.argv[1])
