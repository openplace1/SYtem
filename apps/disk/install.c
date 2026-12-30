#include "disk/installer.h"

/* install DISK [fat32|exfat|ext4] [free] [yes]: puts the running system on a hard disk so it
   starts there with GRUB on BIOS and on UEFI computers (see installer.h). Without free the disk
   gets a new GPT:
     1  BIOS boot (1 MiB): GRUB's core.img, which boot.img in the first sector loads
     2  EFI system (64 MiB, FAT): EFI/BOOT/BOOTX64.EFI, BOOTIA32.EFI, boot/kernel.elf, grub.cfg
     3  the system volume (the rest): a copy of every file of the system volume
   and every partition of the disk is lost, so the command asks first. With free the same three
   partitions go into the largest free space of a GPT disk and the others stay. The system disk
   is refused. */

static int fail(const char *a, const char *b)
{
    out("install: ");
    out(a);
    if (b)
        out(b);
    out("\n");
    return 1;
}

static unsigned last_percent = 1000;
static const char *last_step;

static void report(const char *step, unsigned percent)
{
    /* the copy reports each file; the console gets each step and every tenth percent */
    bool copying = percent >= 30 && percent < 98;
    if (copying && last_step && percent / 10 == last_percent / 10)
        return;
    if (!copying || !last_step || last_percent < 30)
    {
        out(copying ? "Copying the system" : step);
        out("...\n");
    }
    if (copying)
    {
        out("  ");
        out_number(percent);
        out("%\n");
    }
    last_step = step;
    last_percent = percent;
}

static bool ask(unsigned disk, const disk_info_t *info, bool free)
{
    static char answer[16];
    if (free)
        out("SYtem will be put in the free space of disk ");
    else
        out("All data on disk ");
    out_number(disk);
    out(" (");
    out(info->model);
    out(", ");
    out_size(info->sectors);
    out(free ? "); its partitions stay.\n" : ") will be erased.\n");
    app_api->read_line("Type YES to install SYtem there: ", answer, sizeof(answer));
    return answer[0] == 'Y' && answer[1] == 'E' && answer[2] == 'S' && !answer[3];
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 13)
        return -1;
    app_bind(api);
    static char line[256];
    char *words[6];
    unsigned count = split_words(line, sizeof(line), words, 6);
    uint32_t disk;
    install_plan_t plan = {.mode = INSTALL_WHOLE_DISK, .kind = MKFS_FAT32};
    bool yes = false;
    if (count < 2 || !parse_number(words[1], &disk))
    {
        out("Usage: install DISK [fat32|exfat|ext4] [free] [yes]\n"
            "Puts SYtem on a disk (see fdisk) that starts with GRUB on BIOS and UEFI; free keeps\n"
            "the partitions of a GPT disk and uses its free space.\n");
        return 2;
    }
    for (unsigned i = 2; i < count; ++i)
        if (same_word(words[i], "yes"))
            yes = true;
        else if (same_word(words[i], "free"))
            plan.mode = INSTALL_FREE_SPACE;
        else if (same_word(words[i], "fat32"))
            plan.kind = MKFS_FAT32;
        else if (same_word(words[i], "exfat"))
            plan.kind = MKFS_EXFAT;
        else if (same_word(words[i], "ext4"))
            plan.kind = MKFS_EXT4;
        else
            return fail("unknown word ", words[i]);
    plan.disk = disk;
    disk_info_t info;
    if (!sys_disk_info(disk, &info) || !info.sectors)
        return fail("no such disk", 0);
    const char *problem = install_check_source();
    if (!problem)
        problem = install_prepare(disk);
    if (problem)
        return fail(problem, 0);
    if (!yes && !ask(disk, &info, plan.mode == INSTALL_FREE_SPACE))
    {
        out("Nothing changed.\n");
        return 1;
    }
    problem = install_run(&plan, report);
    uint32_t files, folders, failed;
    install_counts(&files, &folders, &failed);
    if (files || folders)
    {
        out_number(files);
        out(" files and ");
        out_number(folders);
        out(" folders copied");
        if (failed)
        {
            out(", ");
            out_number(failed);
            out(" failed");
        }
        out(".\n");
    }
    if (problem)
        return fail(problem, 0);
    out("SYtem is installed on disk ");
    out_number(disk);
    out(". Remove the USB stick (or CD) and restart.\n");
    return 0;
}
