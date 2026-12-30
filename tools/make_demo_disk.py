#!/usr/bin/env python3
"""Create an MBR/FAT32 demo disk with BOOT.CFG, ATSTART.TXT, and binaries.

Root programs keep their file names in upper case; commands go to /BIN. Other files are
given as DISK/PATH.BIN=SOURCE and may sit in nested folders, such as /TESTS or /GUI/CORE; when
SOURCE is a folder, its files go into DISK/PATH. Names keep their spelling: a name that is not
a plain upper case 8.3 name gets VFAT long name entries before its 8.3 alias, as Windows and
the system write them. Folders that differ only in case are one folder."""

import pathlib
import struct
import subprocess
import sys

sys.path.insert(0, str(pathlib.Path(__file__).parent))
from long_names import long_path  # noqa: E402

SECTOR = 512
TOTAL_SECTORS = 256 * 1024  # 128 MiB
PARTITION_START = 2048


def u16(data, offset):
    return struct.unpack_from("<H", data, offset)[0]


def u32(data, offset):
    return struct.unpack_from("<I", data, offset)[0]


SHORT_CHARACTERS = set("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789!#$%&'()-@^_`{}~")
LONG_FORBIDDEN = set('"*/:<>?\\|')
LONG_PLACES = (1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30)  # the 13 UTF-16 units of a slot


def plain_short(name):
    """The 11 bytes of a plain upper case 8.3 name, or None for a name that needs a long one"""
    if name in (".", "..") or name != name.upper():
        return None
    stem, dot, extension = name.rpartition(".") if "." in name else (name, "", "")
    if not 1 <= len(stem) <= 8 or len(extension) > 3 or (dot and not extension) or \
            not set(stem + extension) <= SHORT_CHARACTERS:
        return None
    return stem.ljust(8).encode("ascii") + extension.ljust(3).encode("ascii")


def alias(name, taken):
    """An 8.3 alias for a long name that no other entry of the folder has: the name in upper
    case when that is a plain 8.3 name (Setup.bin: SETUP.BIN), else STEM~N.EXT"""
    upper = plain_short(name.upper())
    if upper and upper not in taken:
        return upper
    stem, _, extension = name.rpartition(".") if "." in name[1:] else (name, "", "")

    def clean(text):
        return "".join(c if c in SHORT_CHARACTERS else "_" for c in text.upper() if c not in " .")
    stem, extension = clean(stem) or "_", clean(extension)[:3]
    for number in range(1, 1000000):
        tail = f"~{number}"
        raw = (stem[:8 - len(tail)] + tail).ljust(8).encode("ascii") + extension.ljust(3).encode("ascii")
        if raw not in taken:
            return raw
    raise ValueError(f"no free alias for {name}")


def short_checksum(raw):
    total = 0
    for byte in raw:
        total = (((total & 1) << 7) + (total >> 1) + byte) & 0xFF
    return total


def directory_entry(name, attributes, cluster, size=0, taken=None):
    """The entries of one file or folder: long name slots (last one first), then the 8.3 entry.
    taken holds the 8.3 names already in the folder and gets this one."""
    if taken is None:
        taken = set()
    if not name or name in (".", "..") or len(name) > 255 or set(name) & LONG_FORBIDDEN or \
            name[-1] in " ." or any(ord(c) < 32 for c in name):
        raise ValueError(f"not a valid file name: {name!r}")
    raw = plain_short(name)
    if raw in taken:
        raise ValueError(f"two entries named {name} in one folder")
    entries = []
    if raw is None:
        raw = alias(name, taken)
        units = list(struct.unpack(f"<{len(name.encode('utf-16-le')) // 2}H", name.encode("utf-16-le")))
        if len(units) % 13:
            units.append(0)
        while len(units) % 13:
            units.append(0xFFFF)
        slots = len(units) // 13
        checksum = short_checksum(raw)
        for index in reversed(range(slots)):
            slot = bytearray(32)
            slot[0] = (index + 1) | (0x40 if index == slots - 1 else 0)
            slot[11] = 0x0F
            slot[13] = checksum
            for place, unit in zip(LONG_PLACES, units[index * 13:(index + 1) * 13]):
                struct.pack_into("<H", slot, place, unit)
            entries.append(slot)
    taken.add(raw)
    entry = bytearray(32)
    entry[:11] = raw
    entry[11] = attributes
    struct.pack_into("<H", entry, 20, cluster >> 16)
    struct.pack_into("<H", entry, 26, cluster & 0xFFFF)
    struct.pack_into("<I", entry, 28, size)
    entries.append(entry)
    return b"".join(entries)


def one_spelling(files):
    """Paths whose folders differ only in case go into the folder spelled first."""
    spelled = {}
    result = {}
    for path, data in files.items():
        parts = path.split("/")
        for depth in range(1, len(parts)):
            key = "/".join(parts[:depth]).upper()
            parts[depth - 1] = spelled.setdefault(key, "/".join(parts[:depth])).rsplit("/", 1)[-1]
        fixed = "/".join(parts)
        if any(other.upper() == fixed.upper() for other in result):
            raise ValueError(f"two files named {fixed}")
        result[fixed] = data
    return result


def dot_entry(name, cluster):
    entry = bytearray(32)
    entry[:11] = (name + " " * (11 - len(name))).encode("ascii")
    entry[11] = 0x10
    struct.pack_into("<H", entry, 20, cluster >> 16)
    struct.pack_into("<H", entry, 26, cluster & 0xFFFF)
    return entry


def main(image_path, shell_path, root_paths, command_paths, placed=()):
    image_path = pathlib.Path(image_path)
    with image_path.open("wb") as disk:
        disk.truncate(TOTAL_SECTORS * SECTOR)
    # Texts of the disk are files in tools/disk, placed under the same names.
    texts = pathlib.Path(__file__).parent / "disk"
    readme, guide, boot_cfg, atstart = (
        (texts / name).read_bytes() for name in ("DOCS/README.TXT", "DOCS/GUIDE.TXT", "BOOT.CFG", "ATSTART.TXT"))
    files = {"DOCS/README.TXT": readme}
    for root_path in root_paths:
        root_path = pathlib.Path(root_path)
        files[root_path.name.upper()] = root_path.read_bytes()
    files.update({
        "SHELL.BIN": pathlib.Path(shell_path).read_bytes(),
        "BOOT.CFG": boot_cfg,
        "ATSTART.TXT": atstart,
        "DOCS/GUIDE.TXT": guide,
        "SYSTEM/SHELL.BIN": pathlib.Path(shell_path).read_bytes(),
    })
    for command_path in command_paths:
        command_path = pathlib.Path(command_path)
        files[f"BIN/{command_path.name.upper()}"] = command_path.read_bytes()
    for item in placed:
        target, source = item.split("=", 1)
        source = pathlib.Path(source)
        if source.is_dir():
            for inner in sorted(source.iterdir()):
                if inner.is_file() and not inner.name.startswith("."):
                    files[f"{target.strip('/')}/{inner.name}".upper()] = inner.read_bytes()
        else:
            files[target.strip("/").upper()] = source.read_bytes()

    # System files get their long names (tools/long_names.py).
    files = {long_path(path): data for path, data in files.items()}
    write_volume(image_path, PARTITION_START, TOTAL_SECTORS - PARTITION_START, files, "SYTEMDATA")
    with image_path.open("r+b") as disk:
        mbr = bytearray(SECTOR)
        partition = 446
        mbr[partition + 4] = 0x0C
        struct.pack_into("<I", mbr, partition + 8, PARTITION_START)
        struct.pack_into("<I", mbr, partition + 12, TOTAL_SECTORS - PARTITION_START)
        mbr[510:512] = b"\x55\xAA"
        disk.seek(0)
        disk.write(mbr)
    print(image_path)


def write_volume(image_path, start, sectors, files, label):
    """Makes a FAT32 volume of sectors at sector start of the image (which must be large
    enough) and writes files {"DIR/NAME.EXT": bytes} into it, with long names where needed."""
    files = one_spelling(files)
    subprocess.run(
        ["mkfs.vfat", "-F", "32", "-s", "1", "-n", label,
         f"--offset={start}", str(image_path), str(sectors // 2)],
        check=True, stdout=subprocess.DEVNULL,
    )
    PARTITION_START = start
    with pathlib.Path(image_path).open("r+b") as disk:
        def read_sector(lba):
            disk.seek(lba * SECTOR)
            return bytearray(disk.read(SECTOR))

        def write_sector(lba, data):
            if len(data) != SECTOR:
                raise ValueError("sector size mismatch")
            disk.seek(lba * SECTOR)
            disk.write(data)

        boot = read_sector(PARTITION_START)
        reserved = u16(boot, 14)
        fat_count = boot[16]
        fat_sectors = u32(boot, 36)
        sectors_per_cluster = boot[13]
        root_cluster = u32(boot, 44)
        fsinfo_sector = u16(boot, 48)
        backup_boot_sector = u16(boot, 50)
        cluster_bytes = sectors_per_cluster * SECTOR
        data_start = PARTITION_START + reserved + fat_count * fat_sectors
        assert root_cluster == 2
        fat_start = PARTITION_START + reserved
        disk.seek(fat_start * SECTOR)
        fat = bytearray(disk.read(fat_sectors * SECTOR))
        next_cluster = root_cluster + 1

        def allocate(size):
            nonlocal next_cluster
            count = max(1, (size + cluster_bytes - 1) // cluster_bytes)
            first = next_cluster
            if (first + count) * 4 > len(fat):
                raise ValueError("FAT is full")
            for index in range(count):
                cluster = first + index
                following = cluster + 1 if index + 1 < count else 0x0FFFFFFF
                struct.pack_into("<I", fat, cluster * 4, following)
            next_cluster += count
            return first, count

        def write_chain(first, count, data):
            if len(data) > count * cluster_bytes:
                raise ValueError("cluster chain too short")
            for index in range(count):
                chunk = data[index * cluster_bytes:(index + 1) * cluster_bytes]
                disk.seek((data_start + (first + index - 2) * sectors_per_cluster) * SECTOR)
                disk.write(chunk.ljust(cluster_bytes, b"\0"))

        def directory_bytes(entries, capacity):
            data = b"".join(entries)  # each item holds the long name slots and the 8.3 entry
            if len(data) + 32 > capacity:
                raise ValueError("directory is too large")
            return data

        def cluster_offset(cluster):
            return (data_start + (cluster - 2) * sectors_per_cluster) * SECTOR

        # The 8.3 names each folder has given out, so aliases stay unique in it.
        taken = {}

        def parent_of(path):
            return path.rsplit("/", 1)[0] if "/" in path else ""

        def entry_in(path, attributes, cluster, size=0):
            return directory_entry(path.rsplit("/", 1)[-1], attributes, cluster, size,
                                   taken.setdefault(parent_of(path).upper(), set()))

        file_entries = {}
        for path, data in files.items():
            first, count = allocate(len(data))
            write_chain(first, count, data)
            file_entries[path] = entry_in(path, 0x20, first, len(data))

        # Every folder on a file path, parents before their subfolders.
        directories = sorted({path.rsplit("/", 1)[0] for path in files if "/" in path} |
                             {"/".join(path.split("/")[:depth])
                              for path in files for depth in range(1, path.count("/"))},
                             key=lambda name: (name.count("/"), name))

        directory_entries = {}
        for dirname in directories:
            children = [entry for path, entry in file_entries.items() if parent_of(path) == dirname]
            subfolders = [name for name in directories if parent_of(name) == dirname]
            # dot, dot-dot and the end marker, and up to 21 entries for a long folder name
            required = sum(len(entry) for entry in children) + 32 * (22 * len(subfolders) + 3)
            first, count = allocate(required)
            directory_entries[dirname] = (first, count, children, subfolders)

        for dirname, (first, count, children, subfolders) in directory_entries.items():
            parent = parent_of(dirname)
            entries = [dot_entry(".", first),
                       dot_entry("..", directory_entries[parent][0] if parent else 0), *children]
            entries += [entry_in(name, 0x10, directory_entries[name][0]) for name in subfolders]
            write_chain(first, count, directory_bytes(entries, count * cluster_bytes))

        root_sector = read_sector(data_start)
        entries = []
        if root_sector[11] == 0x08:
            entries.append(root_sector[:32])
        for path, entry in file_entries.items():
            if "/" not in path:
                entries.append(entry)
        for dirname, (first, _, _, _) in directory_entries.items():
            if "/" not in dirname:
                entries.append(entry_in(dirname, 0x10, first))
        # mkfs gives the root one cluster; longer listings continue in a chain from it.
        root_clusters = (sum(len(entry) for entry in entries) + 32 + cluster_bytes - 1) // cluster_bytes
        chain = [root_cluster]
        if root_clusters > 1:
            first, count = allocate((root_clusters - 1) * cluster_bytes)
            chain += range(first, first + count)
        for cluster, following in zip(chain, chain[1:] + [0x0FFFFFFF]):
            struct.pack_into("<I", fat, cluster * 4, following)
        root_data = directory_bytes(entries, len(chain) * cluster_bytes)
        for index, cluster in enumerate(chain):
            disk.seek(cluster_offset(cluster))
            disk.write(root_data[index * cluster_bytes:(index + 1) * cluster_bytes].ljust(cluster_bytes, b"\0"))

        for index in range(fat_count):
            disk.seek((fat_start + index * fat_sectors) * SECTOR)
            disk.write(fat)

        for relative in (fsinfo_sector, backup_boot_sector + fsinfo_sector):
            if relative == 0 or relative >= reserved:
                continue
            info = read_sector(PARTITION_START + relative)
            if u32(info, 0) == 0x41615252 and u32(info, 484) == 0x61417272:
                struct.pack_into("<II", info, 488, 0xFFFFFFFF, 0xFFFFFFFF)
                write_sector(PARTITION_START + relative, info)


if __name__ == "__main__":
    if len(sys.argv) < 3 or "--" not in sys.argv[3:]:
        raise SystemExit("usage: make_demo_disk.py OUTPUT.img SHELL.bin [ROOT.bin...] -- "
                         "[COMMAND.bin...] [-- DISK/PATH=SOURCE...]")
    separator = sys.argv.index("--", 3)
    rest = sys.argv[separator + 1:]
    placed = rest[rest.index("--") + 1:] if "--" in rest else []
    commands = rest[:rest.index("--")] if "--" in rest else rest
    main(sys.argv[1], sys.argv[2], sys.argv[3:separator], commands, placed)
