#!/usr/bin/env python3
"""check_install.py USB.img WORK-DIR [OVMF_CODE OVMF_VARS]

Starts copies of the live USB image with SeaBIOS and (when the OVMF files exist) with UEFI
firmware, installs the system with "install 1 yes" on a blank disk (from the UEFI start when
there is one), then starts the installed disk alone with both firmwares and checks that the system volume is that disk's third
partition. The same once more onto an NVMe disk; then "install 1 free yes" next to a partition
that must stay (GRUB for BIOS then finds its EFI partition, number 3, by /boot/sytem.id); then
the installer of the desktop, which the live system opens, driven by keys. Only image files in
WORK-DIR are written."""

import os
import re
import select
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import uuid
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from make_usb_image import gpt  # noqa: E402
from smoke import Qmp, taskbar_shown, wait_screen  # noqa: E402

PROMPT = rb"sytem:[^\n]*> $"


class Machine:
    def __init__(self, firmware, disks, work, vars_file=None, code=None, qmp=None):
        args = ["qemu-system-x86_64" if firmware == "efi" else "qemu-system-x86_64", "-m", "512",
                "-serial", "stdio", "-display", "none", "-accel", "kvm", "-accel", "tcg", "-vga", "std",
                "-no-reboot"]
        if qmp:
            args += ["-qmp", f"unix:{qmp},server=on,wait=off"]  # started to the desktop
        else:
            args += ["-fw_cfg", "name=opt/sytem/cmdline,string=text"]
        if firmware == "efi":
            shutil.copyfile(vars_file, os.path.join(work, "vars.fd"))
            args += ["-drive", f"if=pflash,format=raw,readonly=on,file={code}",
                     "-drive", f"if=pflash,format=raw,file={os.path.join(work, 'vars.fd')}"]
        for index, disk in enumerate(disks):
            if disk.startswith("nvme:"):
                args += ["-drive", f"file={disk[5:]},format=raw,if=none,id=nvme{index}",
                         "-device", f"nvme,serial=SYTEM{index},drive=nvme{index}"]
            else:
                args += ["-drive", f"file={disk},format=raw,if=ide,index={index}"]
        self.process = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                        stderr=subprocess.STDOUT)
        self.output = ""

    def until(self, pattern, timeout):
        data = bytearray()
        end = time.monotonic() + timeout
        while not re.search(pattern, bytes(data)):
            left = end - time.monotonic()
            if left <= 0:
                raise AssertionError(f"timeout; output:\n{self.text(data)[-3000:]}")
            ready, _, _ = select.select([self.process.stdout], [], [], left)
            if ready:
                chunk = os.read(self.process.stdout.fileno(), 4096)
                if not chunk:
                    raise AssertionError(f"QEMU ended; output:\n{self.text(data)[-3000:]}")
                data += chunk
        text = self.text(data)
        self.output += text
        return text

    @staticmethod
    def text(data):
        return re.sub(r"\x1b\[[0-9;=?]*[A-Za-z]", "", data.decode("utf-8", "replace"))

    def run(self, command, timeout=60):
        self.process.stdin.write((command + "\n").encode())
        self.process.stdin.flush()
        return self.until(PROMPT, timeout)

    def stop(self):
        self.process.terminate()
        try:
            self.process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            self.process.kill()


def session(firmware, disks, work, efi, commands):
    machine = Machine(firmware, disks, work, *efi)
    try:
        machine.until(PROMPT, 180)
        return [machine.run(command, timeout) for command, timeout in commands]
    finally:
        machine.stop()


KEEP = b"SYtem check: this partition stays" * 15


def disk_with_partition(path, megabytes):
    """A GPT disk whose first partition (100 MiB of basic data) starts with KEEP"""
    total = megabytes * 2048
    basic = uuid.UUID("EBD0A0A2-B9E5-4433-87C0-68B6B72699C7")
    primary, entries, backup = gpt(total, [(basic, 2048, 2048 + 100 * 2048 - 1, "keep")], uuid.uuid4())
    mbr = bytearray(512)
    mbr[446:462] = struct.pack("<B3sB3sII", 0, b"\x00\x02\x00", 0xEE, b"\xff\xff\xff", 1, total - 1)
    mbr[510:512] = b"\x55\xAA"
    with open(path, "wb") as disk:
        disk.truncate(total * 512)
        disk.write(mbr + primary + entries)
        disk.seek(2048 * 512)
        disk.write(KEEP)
        disk.seek((total - 1 - len(entries) // 512) * 512)
        disk.write(entries + backup)


def check_installed(firmwares, work, efi, disk, partition, what):
    for started in firmwares:
        copy = os.path.join(work, f"installed-{started}.img")
        shutil.copyfile(disk, copy)
        mount, listing = session(started, [copy], work, efi, [("mount", 30), ("ls /System", 30)])
        if not re.search(rf"/  FAT32 \"SYTEM\", disk 0 partition {partition}", mount):
            raise AssertionError(f"{what}, started with {started}:\n{mount}")
        if "FIRSTRUN.TXT" not in listing:
            raise AssertionError(f"{what}: no /System/FIRSTRUN.TXT for the welcome:\n{listing}")
        os.remove(copy)


def free_space_install(usb, work, efi, firmwares):
    firmware = firmwares[-1]
    live = os.path.join(work, "live-free.img")
    disk = os.path.join(work, "disk-free.img")
    shutil.copyfile(usb, live)
    disk_with_partition(disk, 800)
    install, = session(firmware, [live, disk], work, efi, [("install 1 free yes", 600)])
    if "SYtem is installed on disk 1" not in install:
        raise AssertionError(f"install in the free space failed:\n{install}")
    with open(disk, "rb") as f:
        f.seek(2048 * 512)
        if f.read(len(KEEP)) != KEEP:
            raise AssertionError("install in the free space changed the partition that was there")
    check_installed(firmwares, work, efi, disk, 4, "installed in the free space")
    print(f"PASS install in the free space next to a partition, which stays; starts with {' and '.join(firmwares)}")
    os.remove(live)
    os.remove(disk)


def desktop_installer(usb, work, efi, firmwares):
    """The live system starts to the desktop and opens the installer: Enter, Down (the blank
    disk), Enter, Enter (erase the disk), Enter (Install)."""
    firmware = firmwares[-1]
    live = os.path.join(work, "live-gui.img")
    disk = os.path.join(work, "disk-gui.img")
    shutil.copyfile(usb, live)
    with open(disk, "wb") as f:
        f.truncate(400 << 20)
    temporary = tempfile.TemporaryDirectory()
    qmp_path = os.path.join(temporary.name, "qmp.sock")
    dump = os.path.join(temporary.name, "screen.ppm")
    machine = Machine(firmware, [live, disk], work, *efi, qmp=qmp_path)
    try:
        time.sleep(1)
        qmp = Qmp(qmp_path)
        wait_screen(qmp, dump, taskbar_shown, "the live desktop starts", 180)
        time.sleep(4)  # the installer opens over it
        for key in ("ret", "down", "ret", "ret", "ret"):
            qmp.key(key)
            time.sleep(1.5)
        text = machine.until(rb"Installer: [^\n]*\n", 900)
        if "SYtem is installed on disk 1." not in text:
            raise AssertionError(f"the installer of the desktop failed:\n{text[-3000:]}")
    finally:
        machine.stop()
        temporary.cleanup()
    check_installed(firmwares, work, efi, disk, 3, "installed by the installer of the desktop")
    print("PASS the live desktop opens the installer, which installs on the disk chosen with the keys")
    os.remove(live)
    os.remove(disk)


def main(usb, work, code=None, vars_file=None):
    os.makedirs(work, exist_ok=True)
    firmwares = ["bios"]
    if code and vars_file and os.path.exists(code) and os.path.exists(vars_file):
        firmwares.append("efi")
    else:
        print("SKIP install with UEFI: no OVMF firmware")
    efi = (vars_file, code)
    if len(firmwares) == 2:
        # the live system with SeaBIOS; the installation itself runs once, with UEFI
        live = os.path.join(work, "live-bios.img")
        shutil.copyfile(usb, live)
        mount, = session("bios", [live], work, efi, [("mount", 30)])
        if "disk 9 partition 0" not in mount:
            raise AssertionError(f"bios: the live system does not run from its RAM disk:\n{mount}")
        print("PASS the USB image starts with SeaBIOS (system in RAM)")
        os.remove(live)
    for firmware in firmwares[-1:]:
        live = os.path.join(work, f"live-{firmware}.img")
        disk = os.path.join(work, f"disk-{firmware}.img")
        shutil.copyfile(usb, live)
        with open(disk, "wb") as f:
            f.truncate(400 << 20)
        mount, install = session(firmware, [live, disk], work, efi,
                                 [("mount", 30), ("install 1 yes", 600)])
        if "disk 9 partition 0" not in mount:
            raise AssertionError(f"{firmware}: the live system does not run from its RAM disk:\n{mount}")
        if "SYtem is installed on disk 1" not in install:
            raise AssertionError(f"{firmware}: install failed:\n{install}")
        for started in firmwares:
            copy = os.path.join(work, f"installed-{firmware}-{started}.img")
            shutil.copyfile(disk, copy)
            mount, = session(started, [copy], work, efi, [("mount", 30)])
            if not re.search(r"/  FAT32 \"SYTEM\", disk 0 partition 3", mount):
                raise AssertionError(f"installed with {firmware}, started with {started}:\n{mount}")
            os.remove(copy)
        files = re.search(r"(\d+) files and (\d+) folders copied", install)
        print(f"PASS install from the USB image ({firmware}): {files.group(1)} files, "
              f"starts with {' and '.join(firmwares)}")
        os.remove(live)
        os.remove(disk)
    # The same onto an NVMe disk (disk 10), which then starts alone
    firmware = firmwares[-1]
    live = os.path.join(work, "live-nvme.img")
    disk = os.path.join(work, "disk-nvme.img")
    shutil.copyfile(usb, live)
    with open(disk, "wb") as f:
        f.truncate(400 << 20)
    install, = session(firmware, [live, "nvme:" + disk], work, efi, [("install 10 yes", 600)])
    if "SYtem is installed on disk 10" not in install:
        raise AssertionError(f"install on NVMe failed:\n{install}")
    for started in firmwares:
        mount, = session(started, ["nvme:" + disk], work, efi, [("mount", 30)])
        if not re.search(r"/  FAT32 \"SYTEM\", disk 10 partition 3", mount):
            raise AssertionError(f"installed on NVMe, started with {started}:\n{mount}")
    print(f"PASS install on an NVMe disk ({firmware}), starts from it with {' and '.join(firmwares)}")
    os.remove(live)
    os.remove(disk)
    free_space_install(usb, work, efi, firmwares)
    desktop_installer(usb, work, efi, firmwares)


if __name__ == "__main__":
    if len(sys.argv) not in (3, 5):
        raise SystemExit(__doc__)
    main(*sys.argv[1:])
