#include "log_api.h"
#include "lib/region.h"
#include "shell_internal.h"
#include "runtime.h"
#include "app.h"
#include "ata.h"
#include "console.h"
#include "fat32.h"
#include "mbr.h"
#include "vfs.h"
#include "ids.h"
#include "elf_info.h"

#define MATCH(name, id) (APP_COMMAND_ID == (id) && same(command, (name)))
#define STRINGIFY_INNER(value) #value
#define STRINGIFY(value) STRINGIFY_INNER(value)

const char app_command_name[] = STRINGIFY(APP_COMMAND_NAME);

#define HELP_FILE "/System/Help.txt"

static bool same(const char *a, const char *b)
{
    while (*a && *a == *b)
    {
        ++a;
        ++b;
    }
    return *a == *b;
}

static char upper(char c)
{
    return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
}

bool shell_has_bin_suffix(const char *path)
{
    const char *name = path_basename(path);
    unsigned count = 0;
    while (name[count])
        ++count;
    return count >= 4 && upper(name[count - 4]) == '.' && upper(name[count - 3]) == 'B' &&
           upper(name[count - 2]) == 'I' && upper(name[count - 1]) == 'N';
}

static bool space(char c)
{
    return c == ' ' || c == '\t';
}

static unsigned split_arguments(char *text, char *args[4])
{
    unsigned count = 0;
    while (*text)
    {
        while (space(*text))
            ++text;
        if (!*text)
            break;
        if (count == 4)
            return 5;
        if (*text == '"')
        {
            /* "a name with spaces" is one argument */
            args[count++] = ++text;
            while (*text && *text != '"')
                ++text;
            if (*text)
                *text++ = '\0';
            continue;
        }
        args[count++] = text;
        while (*text && !space(*text))
            ++text;
        if (*text)
            *text++ = '\0';
    }
    return count;
}

static bool parse_unsigned(const char *text, unsigned *value)
{
    uint32_t number = 0;
    if (!*text)
        return false;
    while (*text)
    {
        if (*text < '0' || *text > '9')
            return false;
        unsigned digit = (unsigned)(*text++ - '0');
        if (number > (UINT32_MAX - digit) / 10)
            return false;
        number = number * 10 + digit;
    }
    *value = number;
    return true;
}

void shell_report_fs_error(fat32_result_t code)
{
    switch (code)
    {
    case FAT32_OK:
        break;
    case FAT32_NOT_MOUNTED:
        console_print(tr("No FAT32 volume mounted.\n"));
        break;
    case FAT32_NOT_FOUND:
        console_print(tr("Path not found.\n"));
        break;
    case FAT32_NOT_DIRECTORY:
        console_print(tr("Not a directory.\n"));
        break;
    case FAT32_IS_DIRECTORY:
        console_print(tr("Is a directory.\n"));
        break;
    case FAT32_IO_ERROR:
        console_print(tr("Disk I/O error.\n"));
        break;
    case FAT32_BAD_VOLUME:
        console_print(tr("Invalid FAT32 data or cluster chain.\n"));
        break;
    case FAT32_EXISTS:
        console_print(tr("Destination already exists.\n"));
        break;
    case FAT32_NO_SPACE:
        console_print(tr("Disk is full.\n"));
        break;
    case FAT32_INVALID_NAME:
        console_print(tr("Invalid path or file name.\n"));
        break;
    case FAT32_NOT_EMPTY:
        console_print(tr("Directory is not empty.\n"));
        break;
    case FAT32_TOO_LARGE:
        console_print(tr("File or wildcard result is too large.\n"));
        break;
    case FAT32_UNSUPPORTED:
        console_print(tr("This operation is not supported on this volume.\n"));
        break;
    case FAT32_PERMISSION:
        console_print(tr("Permission denied: protected system file.\n"));
        break;
    case FAT32_READ_ONLY:
        console_print(tr("The volume is read-only (mount shows why).\n"));
        break;
    }
}

bool shell_resolve(const char *input, char output[SHELL_PATH_MAX])
{
    if (path_resolve(input, output))
        return true;
    console_print(tr("Path is too long.\n"));
    return false;
}

/* The next line of text, ended in place; 0 at the end. */
static char *next_line(char **cursor)
{
    char *line = *cursor;
    if (!*line)
        return 0;
    char *end = line;
    while (*end && *end != '\n' && *end != '\r')
        ++end;
    char *next = end;
    if (*next == '\r')
        ++next;
    if (*next == '\n')
        ++next;
    *end = '\0';
    *cursor = next;
    return line;
}

static bool under_entry(const char *line)
{
    return line[0] == ' ' && line[1] == ' ';
}

/* Whether a line of HELP.TXT starts the entry of a command: its usage begins with the name. */
static bool entry_of(const char *line, const char *name)
{
    while (*name && *line == *name)
    {
        ++line;
        ++name;
    }
    return !*name && (!*line || *line == ' ');
}

/* The text of HELP.TXT: entries of a line with the usage of a command and lines under it. */
static void print_help(const char *name)
{
    static char text[16384];
    uint32_t size = 0;
    /* in Polish /System/Languages/HELP_PL.TXT, when it is there */
    if ((!region_polish() ||
         app_api->read_file("/System/Languages/HELP_PL.TXT", (uint8_t *)text, sizeof(text) - 1, &size) != FAT32_OK) &&
        app_api->read_file(HELP_FILE, (uint8_t *)text, sizeof(text) - 1, &size) != FAT32_OK)
    {
        console_print(tr("The help text cannot be read.\n"));
        return;
    }
    text[size] = '\0';
    char *cursor = text, *line;
    if (name)
    {
        bool found = false, inside = false, first = false;
        while ((line = next_line(&cursor)) != 0)
        {
            if (line[0] == '#' || !line[0])
                continue;
            if (!under_entry(line))
            {
                inside = !found && line[0] != ':' && entry_of(line, name);
                found = found || inside;
                first = inside;
                if (inside)
                    console_print(line);
                continue;
            }
            if (!inside)
                continue;
            console_print(first ? " - " : "");
            console_print(line + 2);
            console_putc('\n');
            first = false;
        }
        if (!found)
            console_print(tr("No help for that command.\n"));
        return;
    }
    /* The lines of :before, the list, then the lines of :after */
    for (int part = 0; part < 3; ++part)
    {
        cursor = text;
        bool inside = false, first = false;
        while ((line = next_line(&cursor)) != 0)
        {
            if (line[0] == '#' || !line[0])
                continue;
            if (!under_entry(line))
            {
                inside = part == 0   ? entry_of(line, ":before")
                         : part == 2 ? entry_of(line, ":after")
                                     : line[0] != ':';
                first = inside;
                if (inside && part == 1)
                {
                    console_print(tr("  "));
                    unsigned width = 0;
                    for (; line[width]; ++width)
                        console_putc(line[width]);
                    while (width++ < 29)
                        console_putc(' ');
                }
                continue;
            }
            if (!inside || (part == 1 && !first))
                continue;
            console_print(line + 2);
            console_putc('\n');
            first = false;
        }
        /* next_line ended the lines in place; they are joined again for the next part */
        for (uint32_t i = 0; i < size; ++i)
            if (!text[i])
                text[i] = '\n';
    }
}

static void print_hex8(uint8_t value)
{
    static const char digits[] = "0123456789ABCDEF";
    console_putc(digits[value >> 4]);
    console_putc(digits[value & 0x0F]);
}

static const char *type_name(uint8_t type)
{
    static const char *const names[] = {"?", "FAT12", "FAT16", "FAT32", "exFAT", "ext2", "ext3", "ext4"};
    return type < sizeof(names) / sizeof(names[0]) ? names[type] : "?";
}

static void print_size_kib(uint32_t kib)
{
    if (kib >= 10u * 1024u * 1024u)
    {
        console_print_u32(kib / (1024u * 1024u));
        console_print(tr(" GiB"));
    }
    else if (kib >= 10u * 1024u)
    {
        console_print_u32(kib / 1024u);
        console_print(tr(" MiB"));
    }
    else
    {
        console_print_u32(kib);
        console_print(tr(" KiB"));
    }
}

static void print_mount(void)
{
    fat32_volume_info_t info;
    if (!fat32_volume_info(&info))
    {
        console_print(tr("No FAT32 volume mounted.\n"));
        return;
    }
    fs_volume_t volume;
    bool described = vfs_volume(0, &volume);
    console_print(described ? type_name(volume.type) : "FAT32");
    console_print(tr(": disk "));
    console_print_u32(info.disk);
    console_print(tr(", partition "));
    console_print_u32(info.partition);
    console_print(tr(", start LBA "));
    console_print_u32(info.start_lba);
    console_print(tr(", sectors "));
    console_print_u32(info.total_sectors);
    console_putc('\n');
    for (unsigned index = 0; vfs_volume(index, &volume); ++index)
    {
        if (volume.letter == '/')
            console_print(tr("/  "));
        else
        {
            console_putc('/');
            console_putc(volume.letter);
            console_putc(' ');
        }
        console_print(type_name(volume.type));
        if (volume.label[0])
        {
            console_print(tr(" \""));
            console_print(volume.label);
            console_putc('"');
        }
        console_print(tr(", disk "));
        console_print_u32(volume.disk);
        console_print(tr(" partition "));
        console_print_u32(volume.partition);
        console_print(tr(", "));
        print_size_kib(volume.total_kib);
        console_print(tr(", free "));
        print_size_kib(volume.free_kib);
        if (volume.read_only)
            console_print(volume.reason == FS_READ_ONLY_JOURNAL ? ", read-only (journal needs recovery)"
                          : volume.reason == FS_READ_ONLY_FEATURES ? ", read-only (features this system cannot write)"
                          : volume.reason == FS_READ_ONLY_DIRTY    ? ", read-only (not unmounted cleanly: fsck LETTER repair)"
                                                                    : ", read-only");
        console_putc('\n');
    }
}

static void command_disks(void)
{
    bool any = false;
    for (unsigned i = 0; i < ATA_MAX_DEVICES; ++i)
    {
        const ata_device_t *device = ata_get_device(i);
        if (!device || !device->present)
            continue;
        any = true;
        disk_info_t disk;
        bool described = sys_disk_info(i, &disk);
        console_print(tr("disk "));
        console_print_u32(i);
        console_print(tr(": "));
        console_print(device->model);
        console_print(tr(" (512-byte sectors: "));
        console_print_u32(device->sectors);
        console_print(described && disk.gpt ? ", GPT)\n" : ")\n");
        unsigned last = described ? disk.partitions : 4;
        for (unsigned part = 1; part <= last; ++part)
        {
            mbr_partition_t entry;
            if (!mbr_get_partition(i, part, &entry))
                continue;
            console_print(tr("  p"));
            console_print_u32(part);
            console_print(tr(": type 0x"));
            print_hex8(entry.type);
            console_print(tr(", start LBA "));
            console_print_u32(entry.start_lba);
            console_print(tr(", sectors "));
            console_print_u32(entry.sectors);
            console_putc('\n');
        }
    }
    if (!any)
        console_print(tr("No ATA disks detected.\n"));
    print_mount();
}

static bool letter_argument(const char *text, char *letter)
{
    if (text[0] == '/')
        ++text;
    char c = text[0] >= 'a' && text[0] <= 'z' ? (char)(text[0] - 'a' + 'A') : text[0];
    if (c < 'D' || c > 'Z' || (text[1] && text[1] != '/') || (text[1] && text[2]))
        return false;
    *letter = c;
    return true;
}

/* mount: the volumes; mount DISK PART [LETTER] [ro]: another volume; mount DISK PART /: a new
   root volume; mount -u LETTER: unmount. */
static void command_mount(unsigned count, char *args[4])
{
    static const char usage[] = "Usage: mount | mount DISK PARTITION [LETTER|/] [ro] | mount -u LETTER\n";
    if (count == 0)
    {
        if (fat32_mount_first())
            print_mount();
        else
            console_print(tr("No supported volume found.\n"));
        return;
    }
    if (count == 2 && args[0][0] == '-' && args[0][1] == 'u' && !args[0][2])
    {
        char letter;
        if (!letter_argument(args[1], &letter))
        {
            console_print(usage);
            return;
        }
        fat32_result_t result = vfs_unmount(letter);
        if (result == FAT32_OK)
            console_print(tr("Unmounted.\n"));
        else
            shell_report_fs_error(result);
        return;
    }
    unsigned disk, partition;
    if (count < 2 || !parse_unsigned(args[0], &disk) || !parse_unsigned(args[1], &partition) ||
        disk >= ATA_MAX_DEVICES)
    {
        console_print(usage);
        return;
    }
    bool read_only = false;
    char letter = 0;
    bool root = false;
    for (unsigned i = 2; i < count; ++i)
    {
        if (args[i][0] == 'r' && args[i][1] == 'o' && !args[i][2])
            read_only = true;
        else if (args[i][0] == '/' && !args[i][1])
            root = true;
        else if (!letter_argument(args[i], &letter))
        {
            console_print(usage);
            return;
        }
    }
    if (root)
    {
        if (fat32_mount(disk, partition))
        {
            shell_cwd[0] = '/';
            shell_cwd[1] = '\0';
            shell_export_state();
            print_mount();
        }
        else
            console_print(tr("No supported volume found.\n"));
        return;
    }
    char mounted = vfs_mount(disk, partition, letter, read_only);
    if (!mounted)
    {
        console_print(tr("No supported volume found, or it is mounted already.\n"));
        return;
    }
    console_print(tr("Mounted as /"));
    console_putc(mounted);
    console_putc('\n');
}

static void print_column(uint32_t value, unsigned width)
{
    char digits[10];
    unsigned count = 0;
    do
    {
        digits[count++] = (char)('0' + value % 10);
        value /= 10;
    } while (value);
    while (width-- > count)
        console_putc(' ');
    while (count)
        console_putc(digits[--count]);
}

/* CPU is the share of the processor since the process started, TIME the processor time. */
static void command_ps(void)
{
    static const char *const states[] = {"", "ready  ", "running", "waiting", "exited "};
    console_print(tr("  PID PARENT STATE   CPU%     TIME     MEMORY PROGRAM\n"));
    process_info_t info;
    uint32_t pid = 0;
    while (app_api->process_next(pid, &info))
    {
        pid = info.pid;
        process_stats_t stats = {0};
        (void)app_api->process_stats(pid, &stats);
        uint32_t lifetime = app_api->milliseconds() - stats.started_ms;
        uint32_t share = lifetime >= 100 ? stats.cpu_ms / (lifetime / 100) : 0;
        print_column(info.pid, 5);
        print_column(info.parent, 7);
        console_putc(' ');
        console_print(info.state <= PROCESS_STATE_EXITED ? states[info.state] : "?      ");
        print_column(share < 100 ? share : 100, 4);
        console_putc('%');
        print_column(stats.cpu_ms / 1000, 6);
        console_putc('.');
        console_putc((char)('0' + stats.cpu_ms / 100 % 10));
        console_putc('s');
        print_column(info.memory_kib, 7);
        console_print(tr(" KiB "));
        console_print(info.name);
        if (info.flags & PROCESS_INFO_SYSTEM)
            console_print(tr(" [system]"));
        if (info.flags & PROCESS_INFO_KL)
            console_print(tr(" [kl]"));
        if (info.flags & PROCESS_INFO_DRIVER)
            console_print(tr(" [driver]"));
        if (stats.priority == PROCESS_PRIORITY_LOW)
            console_print(tr(" [low]"));
        console_putc('\n');
    }
}

static void print_hex(uint32_t value)
{
    console_print(tr(" 0x"));
    for (int shift = 28; shift >= 0; shift -= 4)
        console_putc("0123456789ABCDEF"[(value >> shift) & 15u]);
}

static const char *segment_name(uint32_t type)
{
    switch (type)
    {
    case 0:
        return "NULL    ";
    case ELF_LOAD:
        return "LOAD    ";
    case ELF_DYNAMIC:
        return "DYNAMIC ";
    case ELF_INTERP:
        return "INTERP  ";
    case 4:
        return "NOTE    ";
    case 6:
        return "PHDR    ";
    case ELF_TLS:
        return "TLS     ";
    case 0x6474E550u:
        return "EH_FRAME";
    case 0x6474E551u:
        return "STACK   ";
    case 0x6474E552u:
        return "RELRO   ";
    case 0x6474E553u:
        return "PROPERTY";
    default:
        return "OTHER   ";
    }
}

static void print_segments(const char *path, const elf_segment_t *segments, unsigned count)
{
    console_print(tr("Type     Offset     Address    File size  Memory     Access\n"));
    for (unsigned i = 0; i < count; ++i)
    {
        const elf_segment_t *segment = &segments[i];
        console_print(segment_name(segment->type));
        print_hex(segment->offset);
        print_hex(segment->address);
        print_hex(segment->file_size);
        print_hex(segment->memory_size);
        console_print(segment->flags & ELF_R ? " R" : " -");
        console_print(segment->flags & ELF_W ? "W" : "-");
        console_print(segment->flags & ELF_X ? "X\n" : "-\n");
        char interpreter[64];
        uint32_t read = 0;
        if (segment->type == ELF_INTERP &&
            app_api->read_at(path, segment->offset, (uint8_t *)interpreter, sizeof(interpreter) - 1,
                             &read) == FAT32_OK)
        {
            interpreter[read < segment->file_size ? read : segment->file_size] = '\0';
            console_print(tr("         interpreter: "));
            console_print(interpreter);
            console_putc('\n');
        }
    }
}

/* What the loader sees in an ELF file, and whether it runs it. */
static void command_elfinfo(const char *input)
{
    char path[SHELL_PATH_MAX];
    if (!shell_resolve(input, path))
        return;
    fat32_entry_t entry;
    fat32_result_t result = fat32_stat(path, &entry);
    if (result != FAT32_OK)
    {
        shell_report_fs_error(result);
        return;
    }
    if (entry.directory)
    {
        console_print(tr("elfinfo needs a file.\n"));
        return;
    }
    elf_header_t header = {0};
    uint32_t count = 0;
    if (app_api->read_at(path, 0, (uint8_t *)&header, sizeof(header), &count) != FAT32_OK)
    {
        console_print(tr("Cannot read the file.\n"));
        return;
    }
    console_print(path);
    console_print(tr(": "));
    console_print_u32(entry.size);
    console_print(tr(" bytes\n"));
    int problem = elf_check_header(&header, count, entry.size);
    if (problem == ELF_NOT_ELF || problem == ELF_32BIT)
    {
        console_print(elf_problem_text(problem));
        console_putc('\n');
        return;
    }
    console_print(header.ident[5] == ELF_LITTLE_ENDIAN ? "ELF64, little-endian, " : "ELF64, big-endian, ");
    console_print(header.machine == ELF_X86_64 ? "x86-64, " : "another processor, ");
    console_print(header.type == ELF_TYPE_EXEC  ? "executable (ET_EXEC)\n"
                  : header.type == ELF_TYPE_DYN ? "position-independent (ET_DYN)\n"
                  : header.type == 1            ? "object file (ET_REL)\n"
                                                : "another type\n");
    console_print(tr("Entry point:"));
    print_hex(header.entry);
    console_putc('\n');
    elf_segment_t segments[ELF_SEGMENT_LIMIT];
    uint32_t bytes = header.segment_count * ELF_SEGMENT_SIZE;
    if (problem == ELF_FINE &&
        (app_api->read_at(path, header.segments, (uint8_t *)segments, bytes, &count) != FAT32_OK ||
         count != bytes))
        problem = ELF_DAMAGED;
    if (problem == ELF_FINE)
    {
        uint32_t end = 0;
        print_segments(path, segments, header.segment_count);
        problem = elf_check_segments(&header, segments, entry.size, &end);
    }
    app_info_t info;
    if (elf_read_app_info(path, &info))
    {
        info.name[sizeof(info.name) - 1] = '\0';
        console_print(tr("App info: "));
        console_print(info.name);
        console_print(info.flags & APP_INFO_WINDOW ? " (opens its own windows)\n" : " (console program)\n");
    }
    console_print(problem == ELF_FINE ? "SYtem: " : "SYtem cannot run it: ");
    console_print(elf_problem_text(problem));
    console_putc('\n');
    if (problem == ELF_FINE && app_api->level_get(path))
        console_print(tr("Its level is kl, so it is refused; type level FILE app.\n"));
}

static void command_kill(const char *text)
{
    unsigned pid;
    if (!parse_unsigned(text, &pid) || !pid || pid > INT32_MAX)
    {
        console_print(tr("Usage: kill <pid>\n"));
        return;
    }
    int32_t result = app_api->kill((int32_t)pid);
    if (result == 0)
    {
        console_print(tr("Stopped process "));
        console_print_u32(pid);
        console_putc('\n');
    }
    else if (result == PROCESS_DENIED)
        console_print(tr("Permission denied: process is protected.\n"));
    else
        console_print(tr("No such process.\n"));
}

/* Processors as a list such as 0,2 */
static void print_processors(uint32_t mask)
{
    bool first = true;
    for (uint32_t i = 0; i < 32; ++i)
        if (mask & (1u << i))
        {
            if (!first)
                console_putc(',');
            console_print_u32(i);
            first = false;
        }
    console_putc('\n');
}

static void print_amount(uint32_t value, const char *unit)
{
    if (value == POWER_UNKNOWN)
        console_print(tr("unknown"));
    else
    {
        console_print_u32(value);
        console_print(unit);
    }
}

/* power: battery, AC adapter, power button and sleep; power suspend: S3 (API version 17) */
/* log shows the system log; log TEXT (the rest of the line) adds a line to it */
static void command_log(const char *line)
{
    if (app_api->version < 18)
    {
        console_print(tr("The system log is unavailable.\n"));
        return;
    }
    if (*line)
    {
        (void)app_api->log(LOG_ADD, (uintptr_t)line, 0);
        return;
    }
    static char text[LOG_CAPACITY + 1];
    int32_t size = app_api->log(LOG_READ, (uintptr_t)text, LOG_CAPACITY);
    if (size <= 0)
    {
        console_print(tr("The system log is empty.\n"));
        return;
    }
    text[size] = '\0';
    console_print(text);
}

static void command_power(unsigned count, char **args)
{
    if (app_api->version < 17)
    {
        console_print(tr("Power information unavailable.\n"));
        return;
    }
    if (count == 1 && same(args[0], "suspend"))
    {
        console_print(tr("Going to sleep (S3)...\n"));
        int32_t result = app_api->power(POWER_SUSPEND, 0);
        if (result == PROCESS_NO_SLEEP)
            console_print(tr("Sleep is off: S3=1 in BOOT.CFG turns it on, if the computer has S3.\n"));
        else if (result == PROCESS_DENIED)
            console_print(tr("Permission denied: power suspend must be typed at the system shell prompt.\n"));
        else if (result < 0)
            console_print(tr("The computer did not go to sleep.\n"));
        else
            console_print(tr("Awake again.\n"));
        return;
    }
    if (count)
    {
        console_print(tr("Usage: power [suspend]\n"));
        return;
    }
    power_status_t status;
    if (app_api->power(POWER_STATUS, (uintptr_t)&status) != 0)
    {
        console_print(tr("Power information unavailable.\n"));
        return;
    }
    const char *energy = status.flags & POWER_MILLIAMPS ? " mAh" : " mWh";
    const char *power = status.flags & POWER_MILLIAMPS ? " mA" : " mW";
    if (status.flags & POWER_BATTERY)
    {
        console_print(tr("Battery: "));
        print_amount(status.percent, "%");
        console_print(status.flags & POWER_CHARGING      ? tr(", charging")
                      : status.flags & POWER_DISCHARGING ? tr(", discharging")
                                                         : tr(", not charging"));
        if (status.minutes != POWER_UNKNOWN)
        {
            console_print(", ");
            console_print_u32(status.minutes / 60u);
            console_print(" h ");
            console_print_u32(status.minutes % 60u);
            console_print(status.flags & POWER_CHARGING ? tr(" min to full") : tr(" min left"));
        }
        if (status.flags & POWER_CRITICAL)
            console_print(tr(", critical"));
        console_putc('\n');
        console_print(tr("  Charge "));
        print_amount(status.remaining, energy);
        console_print(tr(" of "));
        print_amount(status.full, energy);
        console_print(tr(" (design "));
        print_amount(status.design, energy);
        console_print(tr("), rate "));
        print_amount(status.rate, power);
        console_print(tr(", voltage "));
        print_amount(status.voltage, " mV");
        console_putc('\n');
        if (status.model[0] || status.technology[0])
        {
            console_print(tr("  Model "));
            console_print(status.model[0] ? status.model : "?");
            if (status.technology[0])
            {
                console_print(", ");
                console_print(status.technology);
            }
            if (status.batteries > 1)
            {
                console_print(", ");
                console_print_u32(status.batteries);
                console_print(tr(" batteries"));
            }
            console_putc('\n');
        }
    }
    else if (status.flags & POWER_BATTERY_DEVICE)
        console_print(tr("Battery: none in the battery bay.\n"));
    else
        console_print(tr("Battery: none.\n"));
    if (status.flags & POWER_AC_KNOWN)
        console_print(status.flags & POWER_AC_ONLINE ? tr("AC adapter: plugged in.\n") : tr("AC adapter: unplugged.\n"));
    if (status.flags & POWER_LID)
        console_print(status.flags & POWER_LID_CLOSED ? tr("Lid: closed.\n") : tr("Lid: open.\n"));
    if (status.flags & POWER_BUTTON)
    {
        console_print(tr("Power button: watched, pressed "));
        console_print_u32(status.button_presses);
        console_print(tr(" times.\n"));
    }
    else
        console_print(tr("Power button: not watched.\n"));
    console_print(!(status.flags & POWER_S3)            ? tr("Sleep (S3): the firmware has none.\n")
                  : status.flags & POWER_S3_ENABLED     ? tr("Sleep (S3): on (power suspend).\n")
                                                        : tr("Sleep (S3): off; S3=1 in BOOT.CFG turns it on.\n"));
    if (status.message[0])
    {
        console_print("ACPI: ");
        console_print(status.message);
        console_putc('\n');
    }
}

/* cpu: the processors; cpu PID: where it may run; cpu PID LIST|all: changes that, with the
   rules of kill (API version 16) */
static void command_cpu(unsigned count, char **args)
{
    if (app_api->version < 16)
    {
        console_print(tr("Processor information unavailable.\n"));
        return;
    }
    if (!count)
    {
        cpu_info_t info;
        int32_t total = app_api->cpu(CPU_INFO, 0, (uintptr_t)&info);
        for (int32_t i = 0; i < total && app_api->cpu(CPU_INFO, (uint32_t)i, (uintptr_t)&info) > 0; ++i)
        {
            console_print(tr("Processor "));
            console_print_u32(info.index);
            console_print(tr(": APIC ID "));
            console_print_u32(info.apic_id);
            if (info.idle || !info.pid)
                console_print(tr(", idle"));
            else
            {
                console_print(tr(", runs PID "));
                console_print_u32(info.pid);
            }
            console_print(tr(", switches "));
            console_print_u32(info.switches);
            console_print(tr(", idle time "));
            console_print_u32(info.idle_ms);
            console_print(tr(" ms\n"));
        }
        return;
    }
    unsigned pid;
    if (count > 2 || !parse_unsigned(args[0], &pid) || !pid || pid > INT32_MAX)
    {
        console_print(tr("Usage: cpu [pid [processors|all]]\n"));
        return;
    }
    if (count == 2)
    {
        uint32_t mask = 0;
        if (same(args[1], "all"))
            mask = 0xFFFFFFFFu;
        else
            for (const char *c = args[1]; *c;)
            {
                unsigned index = 0;
                bool digits = false;
                while (*c >= '0' && *c <= '9')
                {
                    index = index * 10u + (unsigned)(*c++ - '0');
                    digits = true;
                }
                if (!digits || index >= 32 || (*c && *c != ',') || (*c == ',' && !c[1]))
                {
                    console_print(tr("Usage: cpu [pid [processors|all]]\n"));
                    return;
                }
                mask |= 1u << index;
                if (*c)
                    ++c;
            }
        if (mask == 0xFFFFFFFFu)
        {
            cpu_info_t info;
            int32_t total = app_api->cpu(CPU_INFO, 0, (uintptr_t)&info);
            mask = total > 0 && total < 32 ? (1u << total) - 1u : 1u;
        }
        int32_t result = app_api->cpu(CPU_SET_AFFINITY, pid, mask);
        if (result == PROCESS_DENIED)
        {
            console_print(tr("Permission denied: process is protected.\n"));
            return;
        }
        if (result == PROCESS_INVALID)
        {
            console_print(tr("No such processor.\n"));
            return;
        }
        if (result < 0)
        {
            console_print(tr("No such process.\n"));
            return;
        }
    }
    int32_t mask = app_api->cpu(CPU_GET_AFFINITY, pid, 0);
    if (mask < 0)
    {
        console_print(tr("No such process.\n"));
        return;
    }
    console_print(tr("Processors of PID "));
    console_print_u32(pid);
    console_print(": ");
    print_processors((uint32_t)mask);
}

static void print_text_column(const char *text, unsigned width)
{
    unsigned length = 0;
    for (; text[length]; ++length)
        console_putc(text[length]);
    do
        console_putc(' ');
    while (++length < width);
}

static void print_port(uint32_t port)
{
    bool started = false;
    for (int shift = 12; shift >= 0; shift -= 4)
    {
        uint32_t digit = (port >> shift) & 15u;
        if (digit || started || shift <= 4)
        {
            console_putc("0123456789ABCDEF"[digit]);
            started = true;
        }
    }
}

static void print_driver(const driver_info_t *info)
{
    static const char *const states[] = {"stopped", "running", "restarting", "failed"};
    print_text_column(info->name, 10);
    print_text_column(info->state <= DRIVER_FAILED ? states[info->state] : "?", 11);
    if (info->pid)
        print_column(info->pid, 4);
    else
        console_print(tr("   -"));
    console_putc(' ');
    unsigned width = 0;
    for (unsigned irq = 0; irq < 16; ++irq)
        if (info->irqs & (1u << irq))
        {
            if (width)
            {
                console_putc(',');
                ++width;
            }
            console_print_u32(irq);
            width += irq < 10 ? 1 : 2;
        }
    if (!width)
    {
        console_putc('-');
        ++width;
    }
    while (width++ < 5)
        console_putc(' ');
    print_column(info->interrupts, 10);
    console_print(tr("  "));
    for (uint32_t i = 0; i < info->port_ranges; ++i)
    {
        if (i)
            console_putc(',');
        print_port(info->ports[i][0]);
        if (info->ports[i][1] != info->ports[i][0])
        {
            console_putc('-');
            print_port(info->ports[i][1]);
        }
    }
    if (!info->port_ranges && !info->pci_vendor)
        console_putc('-');
    /* A PCI card stands where the ports would. */
    if (info->pci_vendor)
    {
        console_print(tr("PCI "));
        for (int shift = 28; shift >= 0; shift -= 4)
        {
            console_putc("0123456789ABCDEF"[((uint32_t)info->pci_vendor << 16 | info->pci_device) >> shift & 15u]);
            if (shift == 16)
                console_putc(':');
        }
    }
    if (info->role == DRIVER_ROLE_CLOCK)
        console_print(tr(" [clock]"));
    else if (info->role == DRIVER_ROLE_INPUT)
        console_print(tr(" [input]"));
    else if (info->role == DRIVER_ROLE_NETWORK)
        console_print(tr(" [network]"));
    else if (info->role == DRIVER_ROLE_CD)
        console_print(tr(" [cd]"));
    else if (info->role == DRIVER_ROLE_USB)
        console_print(tr(" [usb]"));
    else if (info->role == DRIVER_ROLE_SOUND)
        console_print(tr(" [sound]"));
    else if (info->role == DRIVER_ROLE_DISPLAY)
        console_print(tr(" [display]"));
    if (info->manual)
        console_print(tr(" [manual]"));
    if (info->restarts)
    {
        console_print(tr(" [restarts: "));
        console_print_u32(info->restarts);
        console_putc(']');
    }
    if (!info->pid && info->end_reason == PROCESS_END_FAULT)
    {
        console_print(tr(" [fault "));
        console_print_u32(info->end_vector);
        console_putc(']');
    }
    else if (!info->pid && info->end_reason == PROCESS_END_MEMORY)
        console_print(tr(" [out of memory]"));
    else if (!info->pid && info->end_reason == PROCESS_END_STACK)
        console_print(tr(" [stack overflow]"));
    console_putc('\n');
}

/* Lists the drivers of /Drivers/DRIVERS.CFG. The kernel accepts start, stop and restart only
   from driver typed at the system shell prompt, and prints itself why a driver cannot start. */
static void command_driver(unsigned count, char *args[4])
{
    driver_info_t info;
    if (!count)
    {
        if (!app_api->driver_info(0, &info))
        {
            console_print(tr("No drivers; /Drivers/DRIVERS.CFG names them.\n"));
            return;
        }
        console_print(tr("NAME      STATE       PID IRQ  INTERRUPTS  PORTS\n"));
        for (uint32_t index = 0; app_api->driver_info(index, &info); ++index)
            print_driver(&info);
        return;
    }
    uint32_t action = same(args[0], "start") ? DRIVER_START
                      : same(args[0], "stop") ? DRIVER_STOP
                      : same(args[0], "restart") ? DRIVER_RESTART
                      : same(args[0], "autostart") ? DRIVER_AUTOSTART
                      : same(args[0], "manual") ? DRIVER_MANUAL
                      : same(args[0], "install") ? DRIVER_INSTALL
                      : same(args[0], "remove") ? DRIVER_REMOVE
                                                 : 0;
    if (!action || count < 2 || (action != DRIVER_START && count > 2))
    {
        console_print("Usage: driver [start NAME [args] | stop NAME | restart NAME |\n"
                      "              autostart NAME | manual NAME | install ID | remove ID]\n");
        return;
    }
    char options[DRIVER_ARGS_CAPACITY];
    unsigned length = 0;
    for (unsigned i = 2; i < count; ++i)
    {
        if (i > 2)
            options[length++] = ' ';
        for (const char *word = args[i]; *word; ++word)
        {
            if (length + 2 >= sizeof(options))
            {
                console_print(tr("The arguments are too long.\n"));
                return;
            }
            options[length++] = *word;
        }
    }
    options[length] = '\0';
    int32_t result = app_api->driver_control(args[1], action, options);
    if (result == PROCESS_NOT_FOUND)
    {
        console_print(action >= DRIVER_INSTALL ? tr("No such driver in /Store/Drivers or /Drivers/STORE.CFG.\n")
                                               : tr("No such driver; type driver to list them.\n"));
        return;
    }
    if (action >= DRIVER_INSTALL && result == PROCESS_INVALID)
    {
        console_print(tr("The store's driver cannot be installed or removed (see /Store/Drivers).\n"));
        return;
    }
    if (action >= DRIVER_INSTALL && result == 0)
    {
        console_print(action == DRIVER_INSTALL ? tr("The driver is installed.\n") : tr("The driver is removed.\n"));
        return;
    }
    if (result == PROCESS_DENIED)
        console_print(tr("Permission denied: type driver at the system shell prompt.\n"));
    else if (result == PROCESS_BUSY)
        console_print(tr("The driver is already running.\n"));
    else if (result == PROCESS_NO_SUCH)
        console_print(tr("The driver is not running.\n"));
    else if (result == PROCESS_INVALID && action >= DRIVER_AUTOSTART)
        console_print(tr("Cannot change /Drivers/DRIVERS.CFG.\n"));
    else if (result > 0)
    {
        console_print(tr("Driver started as process "));
        console_print_u32((uint32_t)result);
        console_putc('\n');
    }
    else if (result == 0)
        console_print(action == DRIVER_STOP        ? "Driver stopped.\n"
                      : action == DRIVER_RESTART   ? "Driver restarting.\n"
                      : action == DRIVER_AUTOSTART ? "The driver starts with the system.\n"
                                                   : "The driver starts only with driver start.\n");
}

/* Lists the USB devices the USB driver reported. */
static void command_usb(void)
{
    device_info_t info;
    bool any = false;
    for (uint32_t index = 0; app_api->device_info(index, &info); ++index)
    {
        if (info.kind != DEVICE_USB)
            continue;
        if (!any)
            console_print(tr("BUS PORT  ADDR ID         CLASS   NAME\n"));
        any = true;
        console_print_u32(info.bus); /* 0-3 UHCI, 4-7 xHCI */
        console_print(tr("   "));
        console_print_u32(info.slot);
        unsigned width = info.slot > 9 ? 2 : 1;
        if (info.sectors)
        {
            console_putc('.');
            console_print_u32(info.sectors);
            width += info.sectors > 9 ? 3 : 2;
        }
        for (; width < 6; ++width)
            console_putc(' ');
        console_print_u32(info.function);
        for (width = info.function > 99 ? 3 : info.function > 9 ? 2 : 1; width < 5; ++width)
            console_putc(' ');
        print_hex8((uint8_t)(info.vendor >> 8));
        print_hex8((uint8_t)info.vendor);
        console_putc(':');
        print_hex8((uint8_t)(info.device >> 8));
        print_hex8((uint8_t)info.device);
        console_print(tr("  "));
        print_hex8((uint8_t)(info.class_code >> 16));
        print_hex8((uint8_t)(info.class_code >> 8));
        print_hex8((uint8_t)info.class_code);
        console_print(tr("  "));
        console_print(info.name);
        console_putc('\n');
    }
    if (any)
        return;
    driver_info_t driver;
    bool running = false;
    for (uint32_t index = 0; app_api->driver_info(index, &driver); ++index)
        if (driver.role == DRIVER_ROLE_USB && driver.pid)
            running = true;
    console_print(running ? "No USB devices.\n" : "The USB driver does not run; driver start USB starts it.\n");
}

void shell_execute(char *line)
{
    while (space(*line))
        ++line;
    if (!*line)
        return;
    char *command = line;
    while (*line && !space(*line))
        ++line;
    if (*line)
        *line++ = '\0';
    while (space(*line))
        ++line;
    if (MATCH("echo", CMD_ECHO))
    {
        console_print(line);
        console_putc('\n');
        return;
    }
    if (MATCH("set", CMD_SET))
    {
        command_set(line);
        return;
    }
    if (MATCH("unset", CMD_UNSET))
    {
        command_unset(line);
        return;
    }
    if (MATCH("atstart", CMD_ATSTART))
    {
        command_atstart(line);
        return;
    }
    if (MATCH("log", CMD_LOG))
    {
        command_log(line);
        return;
    }
    char *args[4] = {0};
    unsigned count = split_arguments(line, args);
    if (count > 4)
    {
        console_print(tr("Too many arguments.\n"));
        return;
    }
    if (MATCH("help", CMD_HELP) && count <= 1)
        print_help(count ? args[0] : 0);
    else if (MATCH("pwd", CMD_PWD) && !count)
    {
        console_print(shell_cwd);
        console_putc('\n');
    }
    else if (MATCH("cd", CMD_CD) && count <= 1)
    {
        char path[SHELL_PATH_MAX];
        if (!shell_resolve(count ? args[0] : "/", path))
            return;
        fat32_entry_t entry;
        fat32_result_t result = fat32_stat(path, &entry);
        if (result != FAT32_OK)
            shell_report_fs_error(result);
        else if (!entry.directory)
            shell_report_fs_error(FAT32_NOT_DIRECTORY);
        else
        {
            unsigned i = 0;
            do
            {
                shell_cwd[i] = path[i];
            } while (path[i++] && i < SHELL_PATH_MAX);
            shell_export_state();
        }
    }
    else if (MATCH("ls", CMD_LS) && count <= 1)
        command_ls(count ? args[0] : 0);
    else if (MATCH("cat", CMD_CAT) && count == 1)
        command_cat(args[0]);
    else if (MATCH("find", CMD_FIND))
        command_find(count, args);
    else if (MATCH("grep", CMD_GREP))
        command_grep(count, args);
    else if (MATCH("wc", CMD_WC))
        command_wc(count, args);
    else if (MATCH("head", CMD_HEAD))
        command_head_tail(count, args, false);
    else if (MATCH("tail", CMD_TAIL))
        command_head_tail(count, args, true);
    else if (MATCH("date", CMD_DATE) && !count)
        command_date();
    else if (MATCH("touch", CMD_TOUCH) && count == 1)
    {
        char path[SHELL_PATH_MAX];
        if (shell_resolve(args[0], path))
            shell_report_fs_error(fat32_create_file(path));
    }
    else if (MATCH("mkdir", CMD_MKDIR) && count == 1)
    {
        char path[SHELL_PATH_MAX];
        if (shell_resolve(args[0], path))
            shell_report_fs_error(fat32_make_directory(path));
    }
    else if (MATCH("rm", CMD_RM) && count == 1)
        command_remove(args[0], false);
    else if (MATCH("rmdir", CMD_RMDIR) && count == 1)
        command_remove(args[0], true);
    else if (MATCH("edit", CMD_EDIT) && count == 1)
    {
        char path[SHELL_PATH_MAX];
        if (shell_resolve(args[0], path) && !path_has_glob(path))
            shell_edit(path);
        else if (path_has_glob(args[0]))
            console_print(tr("Editor needs an exact filename.\n"));
    }
    else if (MATCH("cp", CMD_CP) && count == 2)
        command_copy_move(args[0], args[1], false);
    else if (MATCH("mv", CMD_MV) && count == 2)
        command_copy_move(args[0], args[1], true);
    else if (MATCH("run", CMD_RUN) && count == 1)
        command_run(args[0]);
    else if (MATCH("disks", CMD_DISKS) && !count)
        command_disks();
    else if (MATCH("mount", CMD_MOUNT))
        command_mount(count, args);
    else if (MATCH("mem", CMD_MEM) && !count)
    {
        if (!shell_has_memory_info)
            console_print(tr("Memory information unavailable.\n"));
        else
        {
            console_print(tr("Conventional memory: "));
            console_print_u32(shell_lower_kib);
            console_print(tr(" KiB; memory above 1 MiB: "));
            console_print_u32(shell_memory_kib);
            console_print(tr(" KiB\n"));
        }
        memory_info_t memory;
        app_api->memory_info(&memory);
        console_print(tr("Free memory: "));
        console_print_u32(memory.free_kib);
        console_print(tr(" of "));
        console_print_u32(memory.total_kib);
        console_print(tr(" KiB; processes: "));
        console_print_u32(memory.processes);
        console_putc('\n');
    }
    else if (MATCH("about", CMD_ABOUT) && !count)
    {
        const char *loader = app_api->env_get("LOADER");
        console_print("SYtem 0.7 - x86-64 Ring 0/Ring 3, ");
        console_print(loader && loader[0] ? loader : "GRUB");
        console_print(tr(", FAT32, external programs.\n"));
    }
    else if (MATCH("level", CMD_LEVEL) && (count == 1 || count == 2))
    {
        char path[SHELL_PATH_MAX];
        uint8_t magic[4] = {0};
        uint32_t read = 0;
        if (!shell_resolve(args[0], path) || path_has_glob(path))
            console_print(tr("Usage: level <file> [kl|app]\n"));
        else
        {
            fat32_entry_t entry;
            fat32_result_t result = fat32_stat(path, &entry);
            if (result != FAT32_OK)
                shell_report_fs_error(result);
            else if (entry.directory)
                console_print(tr("Level needs a file.\n"));
            else if (count == 1)
            {
                console_print(path);
                console_print(app_api->level_get(path) ? " = kl (Ring 0)\n"
                                                       : " = app (Ring 3)\n");
            }
            else if (!same(args[1], "kl") && !same(args[1], "app"))
                console_print(tr("Usage: level <file> [kl|app]\n"));
            else if (same(args[1], "kl") &&
                     app_api->read_at(path, 0, magic, sizeof(magic), &read) == FAT32_OK && read == 4 &&
                     elf_magic(magic))
                console_print(tr("ELF programs run only at app level (Ring 3).\n"));
            else if (app_api->level_set(path, same(args[1], "kl")))
                console_print(tr("Program level saved.\n"));
            else
                console_print(tr("Program level unchanged.\n"));
        }
    }
    else if (MATCH("ps", CMD_PS) && !count)
        command_ps();
    else if (MATCH("elfinfo", CMD_ELFINFO) && count == 1)
        command_elfinfo(args[0]);
    else if (MATCH("kill", CMD_KILL) && count == 1)
        command_kill(args[0]);
    else if (MATCH("driver", CMD_DRIVER))
        command_driver(count, args);
    else if (MATCH("cpu", CMD_CPU))
        command_cpu(count, args);
    else if (MATCH("power", CMD_POWER))
        command_power(count, args);
    else if (MATCH("usb", CMD_USB) && !count)
        command_usb();
    else if (MATCH("clear", CMD_CLEAR) && !count)
        console_clear();
    else if (MATCH("reboot", CMD_REBOOT) && !count)
        app_api->reboot();
    else if (MATCH("halt", CMD_HALT) && !count)
        app_api->halt();
    else if (APP_COMMAND_ID == CMD_RUN && shell_has_bin_suffix(command) && !count)
        command_run(command);
    else
    {
        console_print(tr("Unknown command or wrong arguments. Type help.\n"));
    }
}
