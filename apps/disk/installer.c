#include "disk/installer.h"

/* See installer.h. */

static uint8_t file[256 * 1024]; /* core.img and boot.img */
static uint8_t sector[512];
static char source[FS_PATH_CAPACITY * 2];
static char target[FS_PATH_CAPACITY * 2];
static uint32_t copied_files, copied_folders, failures, total_files;
static install_report_t reporter;

static const char grub_cfg[] =
    "set timeout_style=hidden\n"
    "set timeout=1\n"
    "set default=0\n"
    "\n"
    /* after multiboot, which sets gfxpayload from the kernel's header: the VBE framebuffer
       of BIOS computers for the desktop; UEFI ones keep their GOP mode */
    "menuentry \"SYtem\" {\n"
    "    multiboot /boot/kernel.elf\n"
    "    if [ \"$grub_platform\" = \"pc\" ]; then set gfxpayload=1024x768x32,800x600x32,auto; fi\n"
    "    boot\n"
    "}\n"
    "\n"
    "menuentry \"SYtem (recovery: text mode)\" {\n"
    "    multiboot /boot/kernel.elf text\n"
    "    boot\n"
    "}\n";

static const char first_run[] = "The first start of the desktop shows the welcome and removes this file.\n";

static uint32_t text_length(const char *text)
{
    uint32_t n = 0;
    while (text[n])
        ++n;
    return n;
}

static void report(const char *step, unsigned percent)
{
    if (reporter)
        reporter(step, percent > 100 ? 100 : percent);
}

/* Reads a whole file into file[] in parts (one read gives at most 128 KiB) */
static bool load(const char *path, uint32_t *size)
{
    *size = 0;
    for (;;)
    {
        uint32_t got = 0, want = sizeof(file) - *size < 65536 ? sizeof(file) - *size : 65536;
        if (!want || app_api->read_at(path, *size, file + *size, want, &got) != FAT32_OK)
            return false;
        *size += got;
        if (got < want)
            return *size != 0;
    }
}

static char *append(char *path, const char *name)
{
    uint32_t at = text_length(path);
    if (at && path[at - 1] != '/')
        path[at++] = '/';
    for (uint32_t i = 0; name[i] && at + 1 < FS_PATH_CAPACITY; ++i)
        path[at++] = name[i];
    path[at] = '\0';
    return path + at;
}

static bool same_upper(const char *a, const char *b)
{
    for (; *a && *b; ++a, ++b)
    {
        char x = *a >= 'a' && *a <= 'z' ? (char)(*a - 32) : *a;
        if (x != *b)
            return false;
    }
    return *a == *b;
}

/* The accounts and the homes of the running system stay behind: the new one starts fresh */
static bool left_out(unsigned depth, const char *name)
{
    return depth == 0 && (same_upper(name, "ACCOUNTS.CFG") || same_upper(name, "HOME"));
}

static void count_tree(unsigned depth)
{
    fs_entry_t e;
    for (uint32_t index = 0;; ++index)
    {
        uint32_t count = 0;
        if (vfs_list(source, index, &e, 1, &count) != FAT32_OK || !count)
            return;
        if ((e.name[0] == '.' && (!e.name[1] || (e.name[1] == '.' && !e.name[2]))) ||
            (e.flags & FS_ENTRY_VOLUME) || left_out(depth, e.name))
            continue;
        if (!(e.flags & FS_ENTRY_DIRECTORY))
        {
            ++total_files;
            continue;
        }
        uint32_t length = text_length(source);
        append(source, e.name);
        if (depth < 24)
            count_tree(depth + 1);
        source[length] = '\0';
    }
}

/* Copies the folder source to target, every file and folder below it. Entries are listed one
   at a time, so each level keeps only one entry on the stack. */
static void copy_tree(unsigned depth)
{
    fs_entry_t e;
    for (uint32_t index = 0;; ++index)
    {
        uint32_t count = 0;
        if (vfs_list(source, index, &e, 1, &count) != FAT32_OK || !count)
            return;
        if ((e.name[0] == '.' && (!e.name[1] || (e.name[1] == '.' && !e.name[2]))) ||
            (e.flags & FS_ENTRY_VOLUME) || left_out(depth, e.name))
            continue;
        uint32_t source_length = text_length(source), target_length = text_length(target);
        append(source, e.name);
        append(target, e.name);
        if (e.flags & FS_ENTRY_DIRECTORY)
        {
            if (fat32_make_directory(target) == FAT32_OK && depth < 24)
            {
                ++copied_folders;
                copy_tree(depth + 1);
            }
            else
                ++failures;
        }
        else if (fat32_copy(source, target) == FAT32_OK)
        {
            ++copied_files;
            /* the copy is most of the work: from 30 to 97 percent */
            if (total_files && (copied_files % 8 == 0 || copied_files == total_files))
                report(source, 30 + copied_files * 67 / total_files);
        }
        else
            ++failures;
        source[source_length] = '\0';
        target[target_length] = '\0';
    }
}

/* boot.img in the first sector loads core.img from the BIOS boot partition, whose block list
   it gets here; core.img finds the partition with /boot/sytem.id (grub/early-bios.cfg). */
static bool write_grub(unsigned disk, uint32_t start)
{
    uint32_t size;
    static uint8_t boot[512];
    if (!load("/BOOT/BOOT.IMG", &size) || size != 512)
        return false;
    for (unsigned i = 0; i < 512; ++i)
        boot[i] = file[i];
    if (!load("/BOOT/CORE.IMG", &size))
        return false;
    uint32_t core_sectors = (size + 511) / 512;
    if (core_sectors > INSTALL_BIOS_SECTORS)
        return false;
    uint64_t rest = (uint64_t)start + 1;
    for (unsigned i = 0; i < 8; ++i)
        file[0x1F4 + i] = (uint8_t)(rest >> (8 * i));
    file[0x1FC] = (uint8_t)(core_sectors - 1);
    file[0x1FD] = (uint8_t)((core_sectors - 1) >> 8);
    file[0x1FE] = 0x20;
    file[0x1FF] = 0x08;
    for (uint32_t i = size; i < core_sectors * 512; ++i)
        file[i] = 0;
    if (!disk_write(disk, start, core_sectors, file))
        return false;
    if (!disk_read(disk, 0, 1, sector))
        return false;
    for (unsigned i = 0; i < 440; ++i)
        sector[i] = boot[i];
    uint64_t core = start;
    for (unsigned i = 0; i < 8; ++i)
        sector[0x5C + i] = (uint8_t)(core >> (8 * i));
    sector[0x66] = 0x90; /* use the drive the BIOS started from */
    sector[0x67] = 0x90;
    sector[446] = 0x80; /* some BIOSes start only a disk with an active entry */
    return disk_write(disk, 0, 1, sector);
}

const char *install_check_source(void)
{
    uint32_t size;
    fat32_entry_t entry;
    if (!load("/BOOT/BOOT.IMG", &size) || !load("/BOOT/CORE.IMG", &size) ||
        fat32_stat("/BOOT/KERNEL.ELF", &entry) != FAT32_OK || fat32_stat("/BOOT/BOOTX64.EFI", &entry) != FAT32_OK)
        return "/BOOT has no GRUB or kernel (start the system from the USB image)";
    return 0;
}

const char *install_prepare(unsigned disk)
{
    disk_info_t info;
    if (!sys_disk_info(disk, &info) || !info.sectors)
        return "no such disk";
    if (info.sectors < INSTALL_MIN_SECTORS + INSTALL_ESP_SECTORS)
        return "the disk is too small (400 MiB at least)";
    fs_volume_t volume;
    for (unsigned i = 0; vfs_volume(i, &volume);)
    {
        if (volume.disk != disk)
        {
            ++i;
            continue;
        }
        if (volume.letter == '/')
            return "the system runs from this disk";
        if (vfs_unmount(volume.letter) != FAT32_OK)
            return "a volume of the disk cannot be unmounted (files may be open)";
    }
    return 0;
}

uint32_t install_free_space(const disk_table_t *table)
{
    if (!table->gpt)
        return 0;
    /* the gaps between partitions in order of their start, within the usable sectors */
    uint32_t best = 0, at = DISK_ALIGN, end = table->sectors > 34 ? table->sectors - 34 : 0;
    for (;;)
    {
        uint32_t next = end;
        const disk_part_t *following = 0;
        for (unsigned i = 0; i < table->count; ++i)
            if (table->parts[i].start >= at && table->parts[i].start < next)
            {
                next = table->parts[i].start;
                following = &table->parts[i];
            }
        uint32_t aligned = (at + DISK_ALIGN - 1) / DISK_ALIGN * DISK_ALIGN;
        if (next > aligned && next - aligned > best)
            best = next - aligned;
        if (!following)
            break;
        at = following->start + following->sectors;
    }
    return best;
}

static const disk_part_t *find_part(const disk_table_t *table, unsigned number)
{
    for (unsigned i = 0; i < table->count; ++i)
        if (table->parts[i].number == number)
            return &table->parts[i];
    return 0;
}

static char mount_letter(unsigned disk, unsigned number)
{
    return vfs_mount(disk, number, 0, false);
}

static bool put_in(char letter, const char *from, const char *to)
{
    char path[80] = {'/', letter, '\0'};
    append(path, to);
    return fat32_copy(from, path) == FAT32_OK;
}

static bool exists_in(char letter, const char *name)
{
    char path[80] = {'/', letter, '\0'};
    append(path, name);
    fat32_entry_t entry;
    return fat32_stat(path, &entry) == FAT32_OK;
}

static disk_table_t table;

const char *install_run(const install_plan_t *plan, install_report_t report_to)
{
    reporter = report_to;
    copied_files = copied_folders = failures = total_files = 0;
    const char *problem = install_check_source();
    if (problem)
        return problem;
    unsigned disk = plan->disk;
    uint8_t part_kind = plan->kind == MKFS_EXT4 ? PART_LINUX : plan->kind == MKFS_EXFAT ? PART_EXFAT : PART_FAT32;
    report("Preparing the disk", 1);
    if ((problem = install_prepare(disk)))
        return problem;
    disk_info_t info;
    (void)sys_disk_info(disk, &info);
    disk_part_t bios = {0}, esp = {0}, system = {0};
    bool shared_esp = false;
    if (plan->mode == INSTALL_WHOLE_DISK || plan->mode == INSTALL_FREE_SPACE)
    {
        if (plan->mode == INSTALL_WHOLE_DISK)
            disk_new_table(&table, disk, info.sectors, true);
        else if (!disk_read_table(disk, &table) || !table.gpt)
            return "the disk has no GPT partition table";
        else if (install_free_space(&table) < INSTALL_BIOS_SECTORS + INSTALL_ESP_SECTORS + INSTALL_MIN_SECTORS)
            return "the free space is too small (400 MiB at least)";
        if (!disk_add_partition(&table, INSTALL_BIOS_SECTORS, PART_BIOS_BOOT, &bios) ||
            !disk_add_partition(&table, INSTALL_ESP_SECTORS, PART_EFI, &esp) ||
            !disk_add_partition(&table, 0, part_kind, &system))
            return "the partitions do not fit";
        report("Writing the partition table", 4);
        if (!disk_write_table(&table))
            return "the partition table cannot be written";
    }
    else
    {
        if (!disk_read_table(disk, &table))
            return "the partition table cannot be read";
        const disk_part_t *found = find_part(&table, plan->system);
        if (!found)
            return "choose a partition for the system";
        system = *found;
        if (system.sectors < INSTALL_MIN_SECTORS)
            return "the system partition is too small (320 MiB at least)";
        found = find_part(&table, plan->esp);
        if (!found)
            return "choose an EFI system partition";
        esp = *found;
        if (plan->bios)
        {
            found = find_part(&table, plan->bios);
            if (!found || found->sectors < 64)
                return "the BIOS boot partition is too small";
            bios = *found;
        }
    }
    if (bios.sectors)
    {
        report("Writing GRUB for BIOS", 8);
        if (!write_grub(disk, bios.start))
            return "GRUB cannot be written";
    }
    report("Making the EFI system partition", 12);
    char e = mount_letter(disk, esp.number);
    shared_esp = e != 0 && plan->mode == INSTALL_PARTITIONS;
    if (!shared_esp)
    {
        if (e)
            (void)vfs_unmount(e);
        mkfs_result_t made = disk_format(disk, esp.start, esp.sectors, MKFS_FAT_AUTO, "SYTEM EFI");
        if (made != MKFS_OK)
            return mkfs_error_text(made);
        e = mount_letter(disk, esp.number);
    }
    if (!e)
        return "the EFI partition cannot be mounted";
    static const char *const dirs[] = {"EFI", "EFI/BOOT", "EFI/SYTEM", "boot", "boot/grub"};
    for (unsigned i = 0; i < 5; ++i)
    {
        char path[64] = {'/', e, '\0'};
        append(path, dirs[i]);
        (void)fat32_make_directory(path);
    }
    /* A shared EFI partition keeps another system's fallback loaders; SYtem's own copy
       stays in EFI/SYTEM for the firmware's boot menu. */
    bool fallback = !shared_esp || !exists_in(e, "EFI/BOOT/BOOTX64.EFI");
    if ((fallback && (!put_in(e, "/BOOT/BOOTX64.EFI", "EFI/BOOT/BOOTX64.EFI") ||
                      !put_in(e, "/BOOT/BOOTIA32.EFI", "EFI/BOOT/BOOTIA32.EFI"))) ||
        !put_in(e, "/BOOT/BOOTX64.EFI", "EFI/SYTEM/BOOTX64.EFI") ||
        !put_in(e, "/BOOT/KERNEL.ELF", "boot/kernel.elf"))
    {
        (void)vfs_unmount(e);
        return "the boot files cannot be copied to the EFI partition";
    }
    char cfg[64] = {'/', e, '\0'};
    append(cfg, "boot/grub/grub.cfg");
    char id[64] = {'/', e, '\0'};
    append(id, "boot/sytem.id");
    if (fat32_write_file(cfg, (const uint8_t *)grub_cfg, text_length(grub_cfg)) != FAT32_OK ||
        fat32_write_file(id, (const uint8_t *)"SYtem\n", 6) != FAT32_OK)
    {
        (void)vfs_unmount(e);
        return "grub.cfg cannot be written";
    }
    vfs_sync();
    (void)vfs_unmount(e);

    report("Making the system volume", 20);
    mkfs_result_t made = disk_format(disk, system.start, system.sectors, plan->kind, "SYTEM");
    if (made != MKFS_OK)
        return mkfs_error_text(made);
    char s = mount_letter(disk, system.number);
    if (!s)
        return "the system volume cannot be mounted";
    report("Counting the files", 26);
    source[0] = '/';
    source[1] = '\0';
    count_tree(0);
    report("Copying the system", 30);
    source[0] = '/';
    source[1] = '\0';
    target[0] = '/';
    target[1] = s;
    target[2] = '\0';
    copy_tree(0);
    char marker[64] = {'/', s, '\0'};
    append(marker, "SYSTEM/FIRSTRUN.TXT");
    (void)fat32_write_file(marker, (const uint8_t *)first_run, text_length(first_run));
    report("Finishing", 98);
    vfs_sync();
    (void)vfs_unmount(s);
    if (failures)
        return "some files were not copied; the disk may not start";
    report("Done", 100);
    return 0;
}

void install_counts(uint32_t *files, uint32_t *folders, uint32_t *failed)
{
    *files = copied_files;
    *folders = copied_folders;
    *failed = failures;
}
