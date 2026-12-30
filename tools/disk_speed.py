#!/usr/bin/env python3
"""disk_speed.py ISO DISK MKFS_IMAGE WORK [MiB]: measures the disk drivers in QEMU without KVM.
/Tests/SPEED.ELF writes and reads a file on an IDE disk with DMA and with PIO (boot option
"pio"), and on an NVMe disk with interrupts and polled (boot option "polled"). Prints a table;
the numbers depend on the host, so it checks only that every run worked and that each driver
reports the way it was asked to use; QEMU's trace of the NVMe device shows that completions
arrived as MSI-X messages with interrupts and as none when polled. DISK is copied, never
changed."""
import os, re, shutil, subprocess, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import smoke


def boot(iso, system, options, extra, trace=None):
    command = ["qemu-system-x86_64", "-cdrom", iso, "-m", "256M", "-boot", "d", "-display", "none",
               "-serial", "stdio", "-monitor", "none", "-no-reboot",
               "-fw_cfg", f"name=opt/sytem/cmdline,string=text {options}".strip(),
               "-drive", f"file={system},format=raw,if=ide,index=0"] + extra
    if trace:
        command += ["-trace", "pci_nvme_irq_msix", "-D", trace]
    return subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)


def measure(iso, system, options, extra, folder, mib, trace=None):
    process = boot(iso, system, options, extra, trace)
    try:
        start = smoke.read_until(process, b"sytem:/> ", 120)
        output = smoke.type_line(process, f"/Tests/SPEED.ELF {folder} {mib}", timeout=600)
    finally:
        process.terminate()
        try:
            process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            process.kill()
    speeds = dict(re.findall(r"speed: (write|read) (\d+) KiB/s", output))
    if len(speeds) != 2:
        raise AssertionError(f"SPEED in {folder} with '{options}' failed:\n{output[-1500:]}")
    return start, int(speeds["write"]), int(speeds["read"])


def main():
    iso, disk, mkfs, work = sys.argv[1:5]
    mib = int(sys.argv[5]) if len(sys.argv) > 5 else 8
    os.makedirs(work, exist_ok=True)
    system = os.path.join(work, "system.img")
    nvme = os.path.join(work, "nvme.img")
    shutil.copyfile(disk, system)
    with open(nvme, "wb") as f:
        f.truncate(64 << 20)
    subprocess.run([mkfs, nvme, "fat32", "0", str(64 * 2048), "NVME"], check=True, stdout=subprocess.DEVNULL)
    nvme_drive = ["-drive", f"file={nvme},format=raw,if=none,id=n0", "-device", "nvme,serial=SPEED,drive=n0"]
    rows = []
    for name, options, extra, folder, expect in (
            ("IDE, DMA", "", [], "/Tests", "IDE disks: DMA (bus master)"),
            ("IDE, PIO", "pio", [], "/Tests", None),
            ("NVMe, interrupts", "", nvme_drive, "/D", "interrupts by MSI"),
            ("NVMe, polled", "polled", nvme_drive, "/D", "NVMe: 1 I/O queue, polled")):
        trace = os.path.join(work, "trace.txt") if extra else None
        if trace and os.path.exists(trace):
            os.remove(trace)
        start, write, read = measure(iso, system, options, extra, folder, mib, trace)
        if trace:
            with open(trace, errors="replace") as f:
                log = f.read()
            messages = log.count("pci_nvme_irq_msix")
            # the pin line is traced even while the command register disables INTx
            if options == "polled" and messages:
                raise AssertionError(f"{name}: {messages} MSI-X interrupts while polled")
            if options != "polled" and messages < 100:
                raise AssertionError(f"{name}: only {messages} MSI-X interrupts")
            name += f" ({messages} MSI-X)"
        if expect and expect not in start:
            raise AssertionError(f"{name}: the boot did not say {expect!r}:\n{start[-2500:]}")
        if name == "IDE, PIO" and "IDE disks: DMA" in start:
            raise AssertionError("the pio option left DMA on")
        rows.append((name, write, read))
    print(f"Disk speed in QEMU without KVM, {mib} MiB file (KiB/s):")
    for name, write, read in rows:
        print(f"  {name:30} write {write:7}  read {read:7}")


if __name__ == "__main__":
    main()
