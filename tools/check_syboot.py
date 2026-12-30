#!/usr/bin/env python3
"""SYboot starts SYtem on UEFI (README: SYboot): a GPT disk whose EFI system partition has
SYboot as \\EFI\\BOOT\\BOOTX64.EFI, the kernel and the system volume as \\boot\\system.img starts
in QEMU with OVMF to the shell prompt, as a live system from its RAM disk, with the framebuffer
of the firmware; then with a \\boot\\syboot.cfg naming other files and options, and with one
that is wrong (SYboot says so and waits for a key).

SYboot for BIOS (SYBOOT.BIN) in QEMU with SeaBIOS: the live USB image with SYboot's MBR to the
desktop on a VBE framebuffer, the image with GRUB whose menu entry starts SYBOOT.BIN through
ntldr, an MBR disk with a FAT32 partition and a syboot.cfg, and a wrong syboot.cfg.

    check_syboot.py SYBOOT.EFI KERNEL.elf DEMO-DISK.img WORK-DIR OVMF_CODE OVMF_VARS [SYBOOT.BIN MBR.BIN GRUB-DIR]
"""

import os
import pathlib
import re
import shutil
import struct
import sys
import uuid

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from check_install import Machine  # noqa: E402
from smoke import Qmp, taskbar_shown, wait_screen  # noqa: E402
from make_demo_disk import write_volume  # noqa: E402
import make_usb_image  # noqa: E402
from make_usb_image import EFI_SYSTEM, MIB, SECTOR, gpt  # noqa: E402


def make_disk(path, files):
    content = sum(len(data) for data in files.values())
    start = MIB
    # at least 160 MiB: a FAT32 volume with too few clusters is not one to the firmware
    sectors = max(((content // SECTOR) * 105 // 100 // MIB + 8) * MIB, 160 * MIB)
    total = start + sectors + MIB
    disk = pathlib.Path(path)
    with disk.open("wb") as f:
        f.truncate(total * SECTOR)
    write_volume(disk, start, sectors, files, "SYBOOT")
    mbr = bytearray(SECTOR)
    mbr[446:462] = struct.pack("<B3sB3sII", 0, b"\x00\x02\x00", 0xEE, b"\xff\xff\xff", 1, min(total - 1, 0xFFFFFFFF))
    mbr[510:512] = b"\x55\xAA"
    primary, entries, backup = gpt(total, [(EFI_SYSTEM, start, start + sectors - 1, "EFI")], uuid.uuid4())
    with disk.open("r+b") as f:
        f.write(mbr)
        f.write(primary)
        f.write(entries)
        f.seek((total - 1 - len(entries) // SECTOR) * SECTOR)
        f.write(entries)
        f.write(backup)


def boot(work, files, code, vars_file, qmp=None):
    disk = os.path.join(work, "syboot.img")
    make_disk(disk, files)
    return Machine("efi", [disk], work, vars_file, code, qmp)


def stop(machine):
    machine.process.kill()
    machine.process.wait()


def bios_mbr_disk(path, files, loader, mbr_code):
    """An MBR disk (no GPT): SYboot's MBR, SYBOOT.BIN in the gap at 1 MiB, FAT32 at 4 MiB."""
    content = sum(len(data) for data in files.values())
    start = 4 * MIB
    sectors = max(((content // SECTOR) * 105 // 100 // MIB + 8) * MIB, 80 * MIB)
    disk = pathlib.Path(path)
    with disk.open("wb") as f:
        f.truncate((start + sectors) * SECTOR)
    write_volume(disk, start, sectors, files, "SYBOOT")
    mbr = bytearray(SECTOR)
    mbr[:440] = mbr_code[:440]
    struct.pack_into("<QH", mbr, 0x1A8, MIB, (len(loader) + SECTOR - 1) // SECTOR)
    mbr[446:462] = struct.pack("<B3sB3sII", 0x80, b"\x00\x02\x00", 0x0C, b"\xff\xff\xff", start, sectors)
    mbr[510:512] = b"\x55\xAA"
    with disk.open("r+b") as f:
        f.write(mbr)
        f.seek(MIB * SECTOR)
        f.write(loader)


def check_bios(syboot, kernel, demo_disk, work, syboot_bin, syboot_mbr, grub_dir, kernel_bytes, volume):
    results = []
    loader = pathlib.Path(syboot_bin).read_bytes()
    mbr_code = pathlib.Path(syboot_mbr).read_bytes()
    image = os.path.join(work, "usb.img")

    # 4. the live USB image with SYboot's MBR: the desktop on the VBE framebuffer SYboot set
    make_usb_image.main(image, kernel, demo_disk, grub_dir, syboot, syboot_bin, syboot_mbr)
    qmp_path = os.path.join(work, "qmp.sock")
    machine = Machine("bios", [image], work, qmp=qmp_path)
    try:
        text = machine.until(rb"SYtem kernel[^\n]*\n", 90)
        for want in ("SYboot (BIOS)", "kernel \\boot\\kernel.elf", "module \\boot\\system.img", "screen ",
                     "starting the kernel", "SYtem kernel | x86-64 | SYboot-BIOS"):
            if want not in text:
                raise AssertionError(f"SYboot for BIOS did not say {want!r}:\n{text[-3000:]}")
        wait_screen(Qmp(qmp_path), os.path.join(work, "screen.ppm"), taskbar_shown, "the desktop through SYboot's MBR", 150)
    finally:
        stop(machine)
    results.append("BIOS: SYboot's MBR, the live image to the desktop on a VBE framebuffer")

    # 5. GRUB's menu entry: ntldr starts SYBOOT.BIN (the entry made the default for the test)
    plain = make_usb_image.GRUB_CFG
    make_usb_image.GRUB_CFG = plain.replace(b"set default=0", b'set default="SYtem (live, SYboot: own boot loader)"')
    try:
        make_usb_image.main(image, kernel, demo_disk, grub_dir, syboot, syboot_bin)
    finally:
        make_usb_image.GRUB_CFG = plain
    machine = Machine("bios", [image], work)
    try:
        text = machine.until(rb"sytem:[^\n]*> $", 120)
        if "SYboot (BIOS)" not in text or "SYtem kernel | x86-64 | SYboot-BIOS" not in text:
            raise AssertionError(f"GRUB did not start SYboot:\n{text[-3000:]}")
        if "SYtem 0.7 | x86-64 | SYboot-BIOS" not in text:
            raise AssertionError(f"the shell does not name SYboot:\n{text[-3000:]}")
        log = machine.run("cat /SYSTEM/LOG.TXT")
        if not re.search(r"Boot loader: SYboot-BIOS screen \d+x\d+; panel none; EDID (none|\d+x\d+); VBE 32-bit:.* 1024x768", log):
            raise AssertionError(f"the log has no line of SYboot about the screen:\n{log[-3000:]}")
    finally:
        stop(machine)
    results.append("BIOS: GRUB's menu entry starts SYBOOT.BIN, the shell and the log name it")

    # 6. an MBR disk with a FAT32 partition, syboot.cfg naming other files and options
    disk = os.path.join(work, "mbr.img")
    config = b"KERNEL=/sytem/k.elf\r\nMODULE=/sytem/disk.img\r\nOPTIONS=live pio text\r\n"
    bios_mbr_disk(disk, {"SYTEM/K.ELF": kernel_bytes, "SYTEM/DISK.IMG": volume, "BOOT/SYBOOT.CFG": config},
                  loader, mbr_code)
    machine = Machine("bios", [disk], work)
    try:
        text = machine.until(rb"sytem:[^\n]*> $", 120)
        if "kernel \\sytem\\k.elf" not in text or "module \\sytem\\disk.img" not in text or re.search(r"screen \d+x\d+", text):
            raise AssertionError(f"syboot.cfg was not followed on BIOS:\n{text[-3000:]}")
        disks = machine.run("disks")
        if "RAM disk" not in disks:
            raise AssertionError(f"no RAM disk as the system volume:\n{disks}")
        log = machine.run("cat /SYSTEM/LOG.TXT")
        if "Boot loader: SYboot-BIOS screen text (the text option)" not in log:
            raise AssertionError(f"the log has no line of SYboot about the screen:\n{log[-3000:]}")
    finally:
        stop(machine)
    results.append("BIOS: an MBR disk, syboot.cfg with the text option, SYboot's screen line in the log")

    # 7. a wrong line: SYboot says which and waits for a key
    bios_mbr_disk(disk, {"BOOT/KERNEL.ELF": kernel_bytes, "BOOT/SYBOOT.CFG": b"KERNEL=\\boot\\kernel.elf\r\nTIMEOUT=5\r\n"},
                  loader, mbr_code)
    machine = Machine("bios", [disk], work)
    try:
        machine.until(rb"has a line other than", 60)
    finally:
        stop(machine)
    results.append("BIOS: a wrong syboot.cfg is refused")
    return results


def main(syboot, kernel, demo_disk, work, code, vars_file, syboot_bin=None, syboot_mbr=None, grub_dir=None):
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(work)
    kernel_bytes = pathlib.Path(kernel).read_bytes()
    system = pathlib.Path(demo_disk).read_bytes()
    first, count = struct.unpack_from("<II", system, 446 + 8)
    volume = system[first * SECTOR:(first + count) * SECTOR]
    results = []
    if syboot_bin:
        results += check_bios(syboot, kernel, demo_disk, work, syboot_bin, syboot_mbr, grub_dir, kernel_bytes, volume)
    if not (os.path.exists(code) and os.path.exists(vars_file)):
        print("check_syboot: " + "; ".join(results + ["no OVMF, UEFI skipped"]))
        return 0
    loader = pathlib.Path(syboot).read_bytes()

    # 1. no configuration: \boot\kernel.elf, \boot\system.img as the RAM disk, live, to the desktop
    # on the framebuffer the firmware left
    qmp_path = os.path.join(work, "qmp.sock")
    machine = boot(work, {"EFI/BOOT/BOOTX64.EFI": loader, "BOOT/KERNEL.ELF": kernel_bytes,
                          "BOOT/SYSTEM.IMG": volume}, code, vars_file, qmp_path)
    try:
        text = machine.until(rb"SYtem kernel[^\n]*\n", 60)
        for want in ("SYboot", "kernel \\boot\\kernel.elf", "module \\boot\\system.img", "starting the kernel",
                     "SYtem kernel | x86-64 | SYboot"):
            if want not in text:
                raise AssertionError(f"SYboot did not say {want!r}:\n{text[-3000:]}")
        wait_screen(Qmp(qmp_path), os.path.join(work, "screen.ppm"), taskbar_shown, "the desktop through SYboot", 120)
    finally:
        stop(machine)
    results.append("live from its RAM disk to the desktop on the firmware's framebuffer")

    # 2. syboot.cfg: other names and options (text mode from QEMU's command line)
    config = b"# test\r\nKERNEL=/sytem/k.elf\r\nMODULE=/sytem/disk.img\r\nOPTIONS=live pio\r\n"
    machine = boot(work, {"EFI/BOOT/BOOTX64.EFI": loader, "SYTEM/K.ELF": kernel_bytes, "SYTEM/DISK.IMG": volume,
                          "BOOT/SYBOOT.CFG": config}, code, vars_file)
    try:
        text = machine.until(rb"sytem:[^\n]*> $", 90)
        if "kernel \\sytem\\k.elf" not in text or "module \\sytem\\disk.img" not in text:
            raise AssertionError(f"syboot.cfg was not followed:\n{text[-3000:]}")
        disks = machine.run("disks")
        if "RAM disk" not in disks or "disk 9 partition 0" not in disks:
            raise AssertionError(f"no RAM disk as the system volume:\n{disks}")
    finally:
        stop(machine)
    results.append("syboot.cfg names the kernel, the module and options")

    # 3. a wrong line: SYboot says which and waits
    machine = boot(work, {"EFI/BOOT/BOOTX64.EFI": loader, "BOOT/KERNEL.ELF": kernel_bytes,
                          "BOOT/SYBOOT.CFG": b"KERNEL=\\boot\\kernel.elf\r\nTIMEOUT=5\r\n"}, code, vars_file)
    try:
        machine.until(rb"has a line other than", 60)
    finally:
        stop(machine)
    results.append("a wrong syboot.cfg is refused")
    shutil.rmtree(work, ignore_errors=True)
    print("check_syboot: " + "; ".join(results))
    return 0


if __name__ == "__main__":
    if len(sys.argv) not in (7, 10):
        raise SystemExit(__doc__)
    sys.exit(main(*sys.argv[1:]))
