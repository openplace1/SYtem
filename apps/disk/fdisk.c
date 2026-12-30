#include "disk/disk.h"

/* fdisk: partition tables.
     fdisk                          disks, partitions and their volumes
     fdisk DISK new mbr|gpt         an empty table
     fdisk DISK add SIZE|rest TYPE  a partition of SIZE MiB (TYPE: fat32, exfat, linux, efi, bios)
     fdisk DISK del NUMBER
     fdisk DISK active NUMBER       the partition the BIOS boots (MBR)
   A table changes only while no volume of the disk is mounted. */

static int usage(void)
{
    out("Usage: fdisk [DISK new mbr|gpt | DISK add SIZE_MIB|rest fat32|exfat|linux|efi|bios |\n"
        "             DISK del NUMBER | DISK active NUMBER]\n");
    return 2;
}

static disk_table_t table;

static void list_disk(unsigned disk, const disk_info_t *info)
{
    out("disk ");
    out_number(disk);
    out(": ");
    out(info->model[0] ? info->model : "disk");
    out(info->kind == DISK_KIND_SATA   ? " (SATA), "
        : info->kind == DISK_KIND_NVME ? " (NVMe), "
        : info->kind == DISK_KIND_USB  ? " (USB), "
        : info->kind == DISK_KIND_RAM  ? " (RAM), "
                                       : " (IDE), ");
    out_size(info->sectors);
    if (!disk_read_table(disk, &table))
    {
        out(", cannot be read\n");
        return;
    }
    out(!table.table ? ", no partition table" : table.gpt ? ", GPT" : ", MBR");
    out("\n");
    fs_volume_t volume;
    if (!table.table && disk_volume_letter(disk, 0, &volume))
    {
        out("  whole disk: ");
        out(fs_type_name(volume.type));
        out(", volume ");
        app_api->putc(volume.letter);
        out("\n");
    }
    for (unsigned i = 0; i < table.count; ++i)
    {
        const disk_part_t *p = &table.parts[i];
        out("  ");
        out_number(p->number);
        out(p->active ? "* " : "  ");
        out(disk_kind_name(p->kind));
        out(", start ");
        out_number(p->start);
        out(", ");
        out_size(p->sectors);
        char letter = disk_volume_letter(disk, p->number, &volume);
        if (letter)
        {
            out(", ");
            out(fs_type_name(volume.type));
            out(" volume ");
            app_api->putc(letter);
            if (volume.label[0])
            {
                out(" \"");
                out(volume.label);
                out("\"");
            }
        }
        out("\n");
    }
}

static bool mounted(unsigned disk)
{
    fs_volume_t v;
    for (unsigned i = 0; vfs_volume(i, &v); ++i)
        if (v.disk == disk)
        {
            out("fdisk: volume ");
            app_api->putc(v.letter);
            out(" of this disk is mounted; unmount it first (mount -u LETTER).\n");
            return true;
        }
    return false;
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 13)
        return -1;
    app_bind(api);
    static char line[256];
    char *words[6];
    unsigned count = split_words(line, sizeof(line), words, 6);
    if (count == 1)
    {
        disk_info_t info;
        for (unsigned disk = 0; disk < 16; ++disk)
            if (sys_disk_info(disk, &info) && info.present)
                list_disk(disk, &info);
        return 0;
    }
    uint32_t disk;
    if (count < 3 || !parse_number(words[1], &disk))
        return usage();
    disk_info_t info;
    if (!sys_disk_info(disk, &info) || !info.present)
    {
        out("fdisk: no disk ");
        out_number(disk);
        out(".\n");
        return 1;
    }
    if (mounted(disk))
        return 1;
    if (same_word(words[2], "new") && count == 4)
    {
        bool gpt = same_word(words[3], "gpt");
        if (!gpt && !same_word(words[3], "mbr"))
            return usage();
        disk_new_table(&table, disk, info.sectors, gpt);
    }
    else
    {
        if (!disk_read_table(disk, &table))
        {
            out("fdisk: the disk cannot be read.\n");
            return 1;
        }
        if (!table.table)
        {
            out("fdisk: the disk has no partition table; make one with fdisk DISK new mbr|gpt.\n");
            return 1;
        }
        uint32_t number;
        if (same_word(words[2], "add") && count == 5)
        {
            uint32_t mib = 0;
            uint8_t kind;
            if ((!same_word(words[3], "rest") && (!parse_number(words[3], &mib) || !mib)) ||
                !disk_kind_parse(words[4], &kind))
                return usage();
            disk_part_t added;
            if (!disk_add_partition(&table, mib * 2048u, kind, &added))
            {
                out("fdisk: no free space or partition number for it.\n");
                return 1;
            }
            out("Partition ");
            out_number(added.number);
            out(": ");
            out_size(added.sectors);
            out(" from sector ");
            out_number(added.start);
            out(".\n");
        }
        else if (same_word(words[2], "del") && count == 4 && parse_number(words[3], &number))
        {
            if (number > 4 && !table.gpt)
            {
                out("fdisk: logical partitions go with their extended partition.\n");
                return 1;
            }
            if (!disk_remove_partition(&table, number))
            {
                out("fdisk: no partition ");
                out_number(number);
                out(".\n");
                return 1;
            }
        }
        else if (same_word(words[2], "active") && count == 4 && parse_number(words[3], &number))
        {
            if (table.gpt)
            {
                out("fdisk: GPT disks boot through their EFI or BIOS boot partition.\n");
                return 1;
            }
            bool found = false;
            for (unsigned i = 0; i < table.count; ++i)
            {
                table.parts[i].active = table.parts[i].number == number;
                found |= table.parts[i].active;
            }
            if (!found)
            {
                out("fdisk: no partition ");
                out_number(number);
                out(".\n");
                return 1;
            }
        }
        else
            return usage();
    }
    if (!disk_write_table(&table))
    {
        out("fdisk: writing the table failed.\n");
        return 1;
    }
    out("Partition table written.\n");
    list_disk(disk, &info);
    return 0;
}
