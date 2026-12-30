#!/usr/bin/env python3
"""check_fs.py ISO DISK MKFS_IMAGE WORK: formats FAT12, FAT16, FAT32, exFAT and ext4 volumes with
the system's mkfs (and ext4 volumes with mke2fs when it is installed), lets /Tests/FSTEST.ELF
work each of them in QEMU, then checks them with fsck.fat, e2fsck and tools/check_exfat.py.
Volumes go on the extra IDE disks; DISK is copied, never changed."""
import os, re, select, shutil, subprocess, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import smoke

iso, disk, mkfs, work = sys.argv[1:5]
os.makedirs(work, exist_ok=True)
here = os.path.dirname(os.path.abspath(__file__))


def image(name, kind, megabytes, label, extra=None):
    path = os.path.join(work, name + ".img")
    if os.path.exists(path):
        os.remove(path)
    with open(path, "wb") as f:
        f.truncate(megabytes << 20)
    if kind == "mke2fs":
        subprocess.run(["mke2fs", "-q", "-t", "ext4", "-L", label] + (extra or []) + [path], check=True)
    else:
        subprocess.run([mkfs, path, kind, "0", str(megabytes * 2048), label], check=True, stdout=subprocess.DEVNULL)
    return path


def prompt(process, timeout):
    data = bytearray()
    end = time.monotonic() + timeout
    while not re.search(rb"sytem:[^\n]*> $", bytes(data)):
        left = end - time.monotonic()
        if left <= 0:
            raise AssertionError("no prompt after:\n" + data.decode("latin1")[-2000:])
        ready, _, _ = select.select([process.stdout], [], [], left)
        if ready:
            chunk = os.read(process.stdout.fileno(), 4096)
            if not chunk:
                raise AssertionError("QEMU stopped:\n" + data.decode("latin1")[-2000:])
            data += chunk
    return data.decode("latin1")


def run(volumes):
    system = os.path.join(work, "system.img")
    shutil.copyfile(disk, system)
    extra = []
    for index, path in zip([1, 3], volumes):
        extra += ["-drive", f"file={path},format=raw,if=ide,index={index}"]
    process = smoke.start_qemu(iso, system, None, extra)
    output = ""
    try:
        output += smoke.read_until(process, b"> ", 90)
        for letter in "DE"[:len(volumes)]:
            process.stdin.write(f"/Tests/FSTEST.ELF /{letter}\n".encode())
            process.stdin.flush()
            answer = prompt(process, 400)
            output += answer
            if "FSTEST OK" not in answer:
                raise AssertionError(f"FSTEST on /{letter} failed:\n{answer[-1500:]}")
        for letter in "DE"[:len(volumes)]:
            process.stdin.write(f"mount -u {letter}\n".encode())
            process.stdin.flush()
            answer = prompt(process, 60)
            output += answer
            if "rror" in answer or "annot" in answer:
                raise AssertionError(f"unmounting /{letter}:\n{answer}")
    finally:
        process.terminate()
        try:
            process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            process.kill()
    return output


def check(kind, path):
    if kind.startswith("fat"):
        if not shutil.which("fsck.fat"):
            return "skipped (no fsck.fat)"
        result = subprocess.run(["fsck.fat", "-n", path], capture_output=True, text=True)
    elif kind == "exfat":
        result = subprocess.run([sys.executable, "-I", os.path.join(here, "check_exfat.py"), path],
                                capture_output=True, text=True)
        if "problems: none" not in result.stdout:
            raise AssertionError(f"exFAT check of {path}:\n{result.stdout[-1500:]}")
    else:
        if not shutil.which("e2fsck"):
            return "skipped (no e2fsck)"
        result = subprocess.run(["e2fsck", "-fn", path], capture_output=True, text=True)
    if result.returncode != 0:
        raise AssertionError(f"{kind} check of {path} failed:\n{result.stdout[-1500:]}{result.stderr[-500:]}")
    return "clean"


def tools_run():
    """fdisk, format, FSTEST and fsck of the system itself on a blank disk with a GPT."""
    path = os.path.join(work, "blank.img")
    if os.path.exists(path):
        os.remove(path)
    with open(path, "wb") as f:
        f.truncate(300 << 20)
    system = os.path.join(work, "system.img")
    shutil.copyfile(disk, system)
    process = smoke.start_qemu(iso, system, None, ["-drive", f"file={path},format=raw,if=ide,index=1"])
    output = ""
    commands = ["fdisk 1 new gpt", "fdisk 1 add 100 exfat", "fdisk 1 add 60 fat32", "fdisk 1 add rest linux",
                "format 1 1 exfat Dane", "format 1 2 fat32 FAT", "format 1 3 ext4 Linux",
                "/Tests/FSTEST.ELF /D", "/Tests/FSTEST.ELF /E", "/Tests/FSTEST.ELF /F",
                "fsck D", "fsck E", "fsck F", "mount -u D", "mount -u E", "mount -u F"]
    try:
        output += smoke.read_until(process, b"> ", 90)
        for command in commands:
            process.stdin.write((command + "\n").encode())
            process.stdin.flush()
            output += prompt(process, 400)
    finally:
        process.terminate()
        try:
            process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            process.kill()
    for phrase in ["Mounted as /D", "Mounted as /E", "Mounted as /F", "0 problems found."]:
        if phrase not in output:
            raise AssertionError(f"disk tools: missing {phrase!r}:\n{output[-3000:]}")
    if output.count("FSTEST OK") != 3 or output.count("0 problems found.") != 3:
        raise AssertionError(f"disk tools:\n{output[-3000:]}")
    if shutil.which("sfdisk"):
        table = subprocess.run(["sfdisk", "-d", path], capture_output=True, text=True).stdout
        if table.count("start=") != 3 or "label: gpt" not in table:
            raise AssertionError(f"sfdisk does not read the table:\n{table}")
    starts = [2048, 206848, 329728]
    sizes = [204800, 122880, None]
    data = open(path, "rb").read()
    results = []
    for kind, start, size in zip(["exfat", "fat32", "ext4"], starts, sizes):
        part = os.path.join(work, f"part-{kind}.img")
        end = start * 512 + size * 512 if size else len(data) - 34 * 512
        with open(part, "wb") as f:
            f.write(data[start * 512:end])
        results.append(f"{kind} {check(kind, part)}")
    print("PASS disk tools: fdisk, format, FSTEST and fsck; " + ", ".join(results))


def debugfs(path, commands):
    result = subprocess.run(["debugfs", "-w", "-f", "-", path], input=commands, capture_output=True,
                            text=True, check=True)
    return result.stdout


def file_of(path, name):
    return subprocess.run(["debugfs", "-R", f"cat {name}", path], capture_output=True,
                          check=True).stdout


def journal_image(name, checksums):
    """An ext4 volume as Linux leaves it when the power goes in the middle of its work: the
    journal holds a committed transaction that changes OLD.TXT and one whose block starts with
    the journal's own magic number (stored escaped), a block of TWO.TXT written and then
    revoked, and a last transaction for THREE.TXT that never reached its commit block."""
    path = image(name, "mke2fs", 32, "JOURNAL", ["-b", "1024"])
    files = {"OLD.TXT": b"old content\n", "TWO.TXT": b"second file\n", "THREE.TXT": b"third file\n",
             "FOUR.TXT": b"plain four\n"}
    for file_name, data in files.items():
        source = os.path.join(work, "source.bin")
        with open(source, "wb") as f:
            f.write(data)
        debugfs(path, f"write {source} {file_name}\n")
    blocks = {}
    for file_name in files:
        out = subprocess.run(["debugfs", "-R", f"bmap {file_name} 0", path], capture_output=True,
                             text=True, check=True).stdout
        blocks[file_name] = int(out.split()[-1])
    contents = {"new": b"N" * 1024, "revoked": b"R" * 1024, "never": b"U" * 1024,
                "escaped": bytes.fromhex("c03b3998") + b"E" * 1020}
    for key, data in contents.items():
        with open(os.path.join(work, key + ".bin"), "wb") as f:
            f.write(data)
    j = lambda key: os.path.join(work, key + ".bin")
    debugfs(path, f"jo{' -c' if checksums else ''}\n"
                  f"jw -b {blocks['OLD.TXT']} {j('new')}\n"
                  f"jw -b {blocks['FOUR.TXT']} {j('escaped')}\n"
                  f"jw -b {blocks['TWO.TXT']} {j('revoked')}\n"
                  f"jw -r {blocks['TWO.TXT']}\n"
                  f"jw -b {blocks['THREE.TXT']} -c {j('never')}\n"
                  "jc\n")
    features = subprocess.run(["dumpe2fs", "-h", path], capture_output=True, text=True).stdout
    if "needs_recovery" not in features:
        raise AssertionError(f"debugfs left no journal to recover in {path}")
    reference = path + ".e2fsck"
    shutil.copyfile(path, reference)
    subprocess.run(["e2fsck", "-fy", reference], capture_output=True)
    return path, reference


def journal_run():
    """The system replays such journals at mount like e2fsck does, then writes the volume
    (FSTEST), and e2fsck finds it clean with the same files as its own recovery."""
    if not all(shutil.which(tool) for tool in ("mke2fs", "debugfs", "e2fsck", "dumpe2fs")):
        print("SKIP journal recovery (no mke2fs, debugfs, e2fsck or dumpe2fs)")
        return
    plain, plain_reference = journal_image("journal", False)
    summed, summed_reference = journal_image("journal-csum", True)
    output = run([plain, summed])
    if output.count("ext4: journal recovered") < 2:
        raise AssertionError(f"no journal recovery at mount:\n{output[-3000:]}")
    for path, reference in ((plain, plain_reference), (summed, summed_reference)):
        if "clean" != check("ext4", path):
            raise AssertionError(f"e2fsck after the recovery of {path}")
        for name in ("OLD.TXT", "TWO.TXT", "THREE.TXT", "FOUR.TXT"):
            ours, theirs = file_of(path, name), file_of(reference, name)
            if ours != theirs:
                raise AssertionError(f"{name} of {path} after recovery: {ours!r}, e2fsck: {theirs!r}")
        if file_of(path, "OLD.TXT") != b"N" * 12 or file_of(path, "TWO.TXT") != b"second file\n" or \
                file_of(path, "THREE.TXT") != b"third file\n" or file_of(path, "FOUR.TXT")[:4] != bytes.fromhex("c03b3998"):
            raise AssertionError(f"recovery of {path} did not follow commit, revoke and escape")
    print("PASS ext4 journal recovery: committed transactions replayed, revoked block and "
          "uncommitted transaction left out, escaped magic restored, plain and checksummed (v3) "
          "journals; FSTEST afterwards and e2fsck clean")


pairs = [[("fat12", 4), ("fat16", 32)], [("fat32", 80), ("exfat", 64)], [("ext4", 96)]]
if shutil.which("mke2fs"):
    pairs[-1].append(("mke2fs", 64))
for pair in pairs:
    volumes = [image(f"{kind}", kind, size, kind.upper()[:11]) for kind, size in pair]
    run(volumes)
    for (kind, _), path in zip(pair, volumes):
        print(f"PASS file system {kind}: FSTEST OK, check {check(kind, path)}")
tools_run()
journal_run()
