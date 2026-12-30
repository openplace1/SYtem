#include "disk/disk.h"

/* fsck DISK PARTITION [repair] or fsck LETTER [repair]: checks a file system that is not
   mounted (a mounted one is unmounted for the check and mounted again after). */

static int usage(void)
{
    out("Usage: fsck DISK PARTITION [repair] | fsck LETTER [repair]\n");
    return 2;
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 13)
        return -1;
    app_bind(api);
    static char line[256];
    char *words[5];
    unsigned count = split_words(line, sizeof(line), words, 5);
    unsigned disk = 0, partition = 0, next;
    char letter = 0;
    uint32_t number;
    if (count >= 3 && parse_number(words[1], &number) && parse_number(words[2], &partition))
    {
        disk = number;
        next = 3;
    }
    else if (count >= 2 && disk_letter_place(words[1], &disk, &partition, &letter))
        next = 2;
    else
        return usage();
    bool repair = false;
    if (next < count)
    {
        if (!same_word(words[next], "repair") || next + 1 != count)
            return usage();
        repair = true;
    }
    fs_volume_t volume;
    char mounted = disk_volume_letter(disk, partition, &volume);
    if (mounted == '/')
    {
        out("fsck: the system volume is in use; check it from another system.\n");
        return 1;
    }
    if (mounted && vfs_unmount(mounted) != FAT32_OK)
    {
        out("fsck: volume ");
        app_api->putc(mounted);
        out(" cannot be unmounted.\n");
        return 1;
    }
    static fs_check_t check;
    check.disk = disk;
    check.partition = partition;
    check.repair = repair;
    fat32_result_t result = sys_fs_check(&check);
    out(check.report);
    if (result == FAT32_UNSUPPORTED)
        out("fsck: this file system cannot be checked here.\n");
    else if (result == FAT32_NOT_FOUND)
        out("fsck: no such partition.\n");
    else if (result != FAT32_OK)
        out("fsck: the check could not finish.\n");
    else
    {
        out_number(check.problems);
        out(check.problems == 1 ? " problem" : " problems");
        out(repair && check.problems ? " found and repaired.\n" : " found.\n");
    }
    if (mounted)
    {
        char again = vfs_mount(disk, partition, mounted, false);
        if (again)
        {
            out("Mounted again as /");
            app_api->putc(again);
            out("\n");
        }
    }
    return result == FAT32_OK && (!check.problems || repair) ? 0 : 1;
}
