#include "disk/disk.h"

/* format DISK PARTITION TYPE [LABEL] or format LETTER TYPE [LABEL]: a new file system
   (fat12, fat16, fat32, fat, exfat, ext4) on a partition (0: the whole disk), mounted after.
   A mounted volume is unmounted first; the root volume cannot be formatted. */

static int usage(void)
{
    out("Usage: format DISK PARTITION fat12|fat16|fat32|fat|exfat|ext4 [LABEL]\n"
        "       format LETTER fat12|fat16|fat32|fat|exfat|ext4 [LABEL]\n");
    return 2;
}

static disk_table_t table;

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 13)
        return -1;
    app_bind(api);
    static char line[256];
    char *words[6];
    unsigned count = split_words(line, sizeof(line), words, 6);
    unsigned disk = 0, partition = 0;
    char letter = 0;
    unsigned next;
    uint32_t number;
    if (count >= 3 && parse_number(words[1], &number))
    {
        disk = number;
        if (!parse_number(words[2], &number))
            return usage();
        partition = number;
        next = 3;
    }
    else if (count >= 3 && disk_letter_place(words[1], &disk, &partition, &letter))
        next = 2;
    else
    {
        if (count >= 3)
        {
            out("format: no volume ");
            out(words[1]);
            out(".\n");
            return 1;
        }
        return usage();
    }
    int kind;
    if (next >= count || !disk_mkfs_kind(words[next], &kind) || count > next + 2)
        return usage();
    const char *label = next + 1 < count ? words[next + 1] : 0;
    /* where the partition lies */
    uint32_t start = 0, sectors = 0;
    if (!disk_read_table(disk, &table))
    {
        out("format: no disk ");
        out_number(disk);
        out(".\n");
        return 1;
    }
    if (!partition)
    {
        if (table.table)
        {
            out("format: the disk has a partition table; give a partition number.\n");
            return 1;
        }
        sectors = table.sectors;
    }
    for (unsigned i = 0; i < table.count; ++i)
        if (table.parts[i].number == partition)
        {
            start = table.parts[i].start;
            sectors = table.parts[i].sectors;
        }
    if (!sectors)
    {
        out("format: no partition ");
        out_number(partition);
        out(" on disk ");
        out_number(disk);
        out(".\n");
        return 1;
    }
    fs_volume_t volume;
    char mounted = disk_volume_letter(disk, partition, &volume);
    if (mounted == '/')
    {
        out("format: this is the system volume.\n");
        return 1;
    }
    if (mounted && vfs_unmount(mounted) != FAT32_OK)
    {
        out("format: volume ");
        app_api->putc(mounted);
        out(" cannot be unmounted (files may be open).\n");
        return 1;
    }
    out("Formatting disk ");
    out_number(disk);
    out(" partition ");
    out_number(partition);
    out(" (");
    out_size(sectors);
    out(") as ");
    out(words[next]);
    out("...\n");
    mkfs_result_t result = disk_format(disk, start, sectors, kind, label);
    out(mkfs_error_text(result));
    out("\n");
    if (result != MKFS_OK)
        return 1;
    char got = vfs_mount(disk, partition, mounted ? mounted : 0, false);
    if (!got)
    {
        out("format: the new volume cannot be mounted.\n");
        return 1;
    }
    out("Mounted as /");
    app_api->putc(got);
    out("\n");
    return 0;
}
