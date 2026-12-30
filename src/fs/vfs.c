#include "vfs.h"
#include "fs_driver.h"
#include "ata.h"
#include "mbr.h"
#include "pmm.h"
#include "process.h"
#include "rtc.h"
#include "scheduler.h"
#include "timer.h"
#include "vmm.h"

#include <stddef.h>
#include <stdint.h>

/* ---- The volume lock: one process works on the volumes at a time ---- */

#define PAUSE_MS 4u

static process_t *holder;
static uint32_t depth;
static uint32_t pause_from;

/* While booting no process exists and nothing else can use the volumes. */
void fat32_lock(void)
{
    process_t *self = process_current;
    if (!self)
        return;
    while (holder && holder != self)
        scheduler_block(&holder, 0);
    if (!depth++)
    {
        holder = self;
        pause_from = timer_milliseconds();
    }
}

void fat32_unlock(void)
{
    if (!process_current || holder != process_current || !depth)
        return;
    if (!--depth)
    {
        holder = 0;
        scheduler_wake(&holder);
    }
}

void fat32_release(const struct process *process)
{
    if (!process || holder != process)
        return;
    holder = 0;
    depth = 0;
    scheduler_wake(&holder);
}

bool fat32_busy(void)
{
    return holder != 0;
}

/* kl programs keep running alone, as they always did. */
bool fat32_may_sleep(void)
{
    process_t *self = process_current;
    return self && holder == self && !(self->flags & PROCESS_KERNEL_LEVEL);
}

void fat32_pause(void)
{
    process_t *self = process_current;
    if (!self || holder != self || (self->flags & PROCESS_KERNEL_LEVEL) ||
        timer_milliseconds() - pause_from < PAUSE_MS)
        return;
    scheduler_pause();
    pause_from = timer_milliseconds();
}

/* ---- Helpers for the drivers ---- */

static char upper(char c)
{
    return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
}

bool fs_same_name(const char *a, const char *b)
{
    while (*a && upper(*a) == upper(*b))
    {
        ++a;
        ++b;
    }
    return *a == *b;
}

bool fs_same_bytes(const char *a, const char *b)
{
    while (*a && *a == *b)
    {
        ++a;
        ++b;
    }
    return *a == *b;
}

unsigned fs_length(const char *text)
{
    unsigned length = 0;
    while (text[length])
        ++length;
    return length;
}

void fs_copy_text(char *target, const char *source, unsigned capacity)
{
    unsigned i = 0;
    for (; capacity && i + 1 < capacity && source[i]; ++i)
        target[i] = source[i];
    if (capacity)
        target[i] = '\0';
}

void fs_copy(void *target, const void *source, uint32_t count)
{
    uint8_t *to = target;
    const uint8_t *from = source;
    for (uint32_t i = 0; i < count; ++i)
        to[i] = from[i];
}

void fs_zero(void *target, uint32_t count)
{
    uint8_t *to = target;
    for (uint32_t i = 0; i < count; ++i)
        to[i] = 0;
}

bool fs_next_component(const char **path, char name[FS_NAME_CAPACITY])
{
    const char *p = *path;
    while (*p == '/')
        ++p;
    if (!*p)
    {
        *path = p;
        return false;
    }
    unsigned length = 0;
    while (*p && *p != '/')
    {
        if (length + 1 < FS_NAME_CAPACITY)
            name[length++] = *p;
        ++p;
    }
    name[length] = '\0';
    *path = p;
    return true;
}

fat32_result_t fs_split(const char *path, char parent[FS_PATH_CAPACITY], char name[FS_NAME_CAPACITY])
{
    unsigned length = fs_length(path);
    if (!length || path[0] != '/' || length >= FS_PATH_CAPACITY)
        return FAT32_INVALID_NAME;
    unsigned slash = 0;
    for (unsigned i = 0; i < length; ++i)
        if (path[i] == '/')
            slash = i;
    if (slash == length - 1 || length - slash - 1 >= FS_NAME_CAPACITY)
        return FAT32_INVALID_NAME;
    fs_copy_text(name, path + slash + 1, FS_NAME_CAPACITY);
    unsigned parent_length = slash ? slash : 1;
    fs_copy(parent, path, parent_length);
    parent[parent_length] = '\0';
    return fs_valid_name(name) ? FAT32_OK : FAT32_INVALID_NAME;
}

bool fs_valid_name(const char *name)
{
    unsigned length = fs_length(name);
    if (!length || length >= FS_NAME_CAPACITY || fs_same_bytes(name, ".") || fs_same_bytes(name, ".."))
        return false;
    for (unsigned i = 0; i < length; ++i)
    {
        uint8_t c = (uint8_t)name[i];
        if (c < 32 || c == 127 || c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' ||
            c == '"' || c == '<' || c == '>' || c == '|')
            return false;
    }
    return name[length - 1] != '.' && name[length - 1] != ' ';
}

static bool short_char(char c)
{
    c = upper(c);
    return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '$' ||
           c == '~' || c == '!' || c == '#' || c == '%' || c == '&' || c == '\'' || c == '(' ||
           c == ')' || c == '@' || c == '^' || c == '`' || c == '{' || c == '}';
}

/* True when name fits 8.3 as it is (letters in any case). */
static bool fits_short(const char *name)
{
    unsigned base = 0, extension = 0;
    bool dot = false;
    if (!*name || *name == '.')
        return false;
    for (const char *p = name; *p; ++p)
    {
        if (*p == '.')
        {
            if (dot || !p[1])
                return false;
            dot = true;
        }
        else if (!short_char(*p))
            return false;
        else if (dot ? ++extension > 3 : ++base > 8)
            return false;
    }
    return base > 0;
}

void fs_make_alias(const char *name, char alias[13])
{
    unsigned length = 0;
    if (fits_short(name))
    {
        for (; name[length]; ++length)
            alias[length] = upper(name[length]);
        alias[length] = '\0';
        return;
    }
    uint32_t hash = 2166136261u;
    for (const char *p = name; *p; ++p)
        hash = (hash ^ (uint8_t)*p) * 16777619u;
    const char *dot = 0;
    for (const char *p = name; *p; ++p)
        if (*p == '.')
            dot = p;
    for (const char *p = name; *p && p != dot && length < 2; ++p)
        if (short_char(*p))
            alias[length++] = upper(*p);
    while (length < 2)
        alias[length++] = '_';
    static const char hex[] = "0123456789ABCDEF";
    for (int shift = 12; shift >= 0; shift -= 4)
        alias[length++] = hex[(hash >> (unsigned)shift) & 15];
    alias[length++] = '~';
    alias[length++] = '1';
    if (dot && dot != name)
    {
        unsigned extension = 0;
        for (const char *p = dot + 1; *p && extension < 3; ++p)
            if (short_char(*p))
            {
                if (!extension)
                    alias[length++] = '.';
                alias[length++] = upper(*p);
                ++extension;
            }
    }
    alias[length] = '\0';
}

static const uint16_t month_days[12] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};

static bool leap(unsigned year)
{
    return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
}

uint32_t fs_time_from_parts(uint16_t year, uint8_t month, uint8_t day, uint8_t hour, uint8_t minute,
                            uint8_t second)
{
    if (year < 1970 || month < 1 || month > 12 || day < 1)
        return 0;
    uint32_t days = 0;
    for (unsigned y = 1970; y < year; ++y)
        days += leap(y) ? 366 : 365;
    days += month_days[month - 1] + (month > 2 && leap(year)) + day - 1u;
    return days * 86400u + hour * 3600u + minute * 60u + second;
}

void fs_time_parts(uint32_t seconds, uint16_t *year, uint8_t *month, uint8_t *day, uint8_t *hour,
                   uint8_t *minute, uint8_t *second)
{
    uint32_t days = seconds / 86400u, rest = seconds % 86400u;
    *hour = (uint8_t)(rest / 3600u);
    *minute = (uint8_t)(rest / 60u % 60u);
    *second = (uint8_t)(rest % 60u);
    unsigned y = 1970;
    while (days >= (leap(y) ? 366u : 365u))
        days -= leap(y++) ? 366u : 365u;
    unsigned m = 12;
    while (m > 1 && days < (uint32_t)month_days[m - 1] + (m > 2 && leap(y)))
        --m;
    days -= (uint32_t)month_days[m - 1] + (m > 2 && leap(y));
    *year = (uint16_t)y;
    *month = (uint8_t)m;
    *day = (uint8_t)(days + 1);
}

uint32_t fs_now(void)
{
    rtc_time_t time;
    if (!rtc_read(&time))
        return 0;
    return fs_time_from_parts(time.year, time.month, time.day, time.hour, time.minute, time.second);
}

bool fs_utf16_to_utf8(const uint16_t *units, unsigned count, char *text, unsigned capacity)
{
    unsigned used = 0;
    for (unsigned i = 0; i < count; ++i)
    {
        uint32_t code = units[i];
        if (code >= 0xD800 && code < 0xDC00 && i + 1 < count && units[i + 1] >= 0xDC00 &&
            units[i + 1] < 0xE000)
            code = 0x10000 + ((code - 0xD800) << 10) + (units[++i] - 0xDC00);
        else if (code >= 0xD800 && code < 0xE000)
            code = 0xFFFD;
        uint8_t bytes[4];
        unsigned size;
        if (code < 0x80)
            bytes[0] = (uint8_t)code, size = 1;
        else if (code < 0x800)
            bytes[0] = (uint8_t)(0xC0 | code >> 6), bytes[1] = (uint8_t)(0x80 | (code & 63)), size = 2;
        else if (code < 0x10000)
            bytes[0] = (uint8_t)(0xE0 | code >> 12), bytes[1] = (uint8_t)(0x80 | (code >> 6 & 63)),
            bytes[2] = (uint8_t)(0x80 | (code & 63)), size = 3;
        else
            bytes[0] = (uint8_t)(0xF0 | code >> 18), bytes[1] = (uint8_t)(0x80 | (code >> 12 & 63)),
            bytes[2] = (uint8_t)(0x80 | (code >> 6 & 63)), bytes[3] = (uint8_t)(0x80 | (code & 63)),
            size = 4;
        if (used + size >= capacity)
            return false;
        for (unsigned b = 0; b < size; ++b)
            text[used++] = (char)bytes[b];
    }
    text[used] = '\0';
    return true;
}

int fs_utf8_to_utf16(const char *text, uint16_t *units, unsigned capacity)
{
    unsigned count = 0;
    const uint8_t *p = (const uint8_t *)text;
    while (*p)
    {
        uint32_t code;
        unsigned extra;
        if (*p < 0x80)
            code = *p, extra = 0;
        else if ((*p & 0xE0) == 0xC0)
            code = *p & 0x1F, extra = 1;
        else if ((*p & 0xF0) == 0xE0)
            code = *p & 0x0F, extra = 2;
        else if ((*p & 0xF8) == 0xF0)
            code = *p & 0x07, extra = 3;
        else
            return -1;
        ++p;
        for (unsigned i = 0; i < extra; ++i, ++p)
        {
            if ((*p & 0xC0) != 0x80)
                return -1;
            code = code << 6 | (*p & 0x3F);
        }
        if (code >= 0x10000)
        {
            if (count + 2 > capacity)
                return -1;
            code -= 0x10000;
            units[count++] = (uint16_t)(0xD800 + (code >> 10));
            units[count++] = (uint16_t)(0xDC00 + (code & 0x3FF));
        }
        else
        {
            if (count + 1 > capacity)
                return -1;
            units[count++] = (uint16_t)code;
        }
    }
    return (int)count;
}

#define FS_MAP_PAGES 128u /* 4 Mi bits */
static uint32_t map_pages[FS_MAP_PAGES];

void fs_map_release(void)
{
    for (unsigned i = 0; i < FS_MAP_PAGES; ++i)
        if (map_pages[i])
        {
            pmm_free(map_pages[i]);
            map_pages[i] = 0;
        }
}

bool fs_map_take(uint32_t count)
{
    fs_map_release();
    uint32_t pages = (count / 8 + PAGE_SIZE) / PAGE_SIZE;
    if (pages > FS_MAP_PAGES)
        return false;
    for (uint32_t i = 0; i < pages; ++i)
    {
        map_pages[i] = pmm_alloc();
        if (!map_pages[i])
        {
            fs_map_release();
            return false;
        }
        fs_zero(phys_to_virt(map_pages[i]), PAGE_SIZE);
    }
    return true;
}

bool fs_map_bit(uint32_t index, bool set)
{
    uint32_t page = index / 8 / PAGE_SIZE;
    if (page >= FS_MAP_PAGES || !map_pages[page])
        return false;
    uint8_t *byte = (uint8_t *)phys_to_virt(map_pages[page]) + index / 8 % PAGE_SIZE;
    bool was = (*byte >> (index % 8)) & 1;
    if (set)
        *byte = (uint8_t)(*byte | 1u << (index % 8));
    return was;
}

void fs_say(void (*report)(const char *line), const char *a, const char *b, uint32_t number, bool with_number)
{
    char line[160];
    unsigned at = 0;
    for (const char *p = a; p && *p && at < sizeof(line) - 16; ++p)
        line[at++] = *p;
    if (with_number)
    {
        char digits[12];
        unsigned count = 0;
        do
            digits[count++] = (char)('0' + number % 10);
        while (number /= 10);
        while (count)
            line[at++] = digits[--count];
    }
    for (const char *p = b; p && *p && at < sizeof(line) - 1; ++p)
        line[at++] = *p;
    line[at] = '\0';
    if (report)
        report(line);
}

static uint8_t stream_buffer[FS_STREAM_SIZE];
static bool stream_busy;

uint8_t *fs_stream_take(void)
{
    while (stream_busy)
    {
        fat32_unlock();
        scheduler_yield();
        fat32_lock();
    }
    stream_busy = true;
    return stream_buffer;
}

void fs_stream_give(void)
{
    stream_busy = false;
}

uint32_t fs_crc32c(uint32_t crc, const void *data, uint32_t size)
{
    static uint32_t table[256];
    static bool ready;
    if (!ready)
    {
        for (uint32_t i = 0; i < 256; ++i)
        {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k)
                c = c & 1 ? (c >> 1) ^ 0x82F63B78u : c >> 1;
            table[i] = c;
        }
        ready = true;
    }
    const uint8_t *bytes = data;
    for (uint32_t i = 0; i < size; ++i)
        crc = table[(crc ^ bytes[i]) & 0xFF] ^ (crc >> 8);
    return crc;
}

bool fs_read(unsigned disk, uint32_t lba, uint32_t count, void *buffer)
{
    return ata_read_sectors(disk, lba, count, buffer);
}

bool fs_write(unsigned disk, uint32_t lba, uint32_t count, const void *buffer)
{
    return ata_write_sectors(disk, lba, count, buffer);
}

bool fs_flush(unsigned disk)
{
    return ata_flush(disk);
}

/* ---- Mounted volumes ---- */

typedef struct
{
    bool used;
    char letter;
    bool read_only;
    uint8_t reason;
    const fs_driver_t *driver;
    unsigned disk;
    unsigned partition;
    uint32_t start;
    uint32_t count;
    uint8_t state[FS_STATE_SIZE] __attribute__((aligned(8)));
} mount_t;

static mount_t mounts[FS_VOLUMES]; /* 0: the root */
static const fs_driver_t *const drivers[] = {&fat_driver, &exfat_driver, &ext4_driver};

static bool area(unsigned disk, unsigned partition, uint32_t *start, uint32_t *count)
{
    const ata_device_t *device = ata_get_device(disk);
    if (!device || !device->present)
        return false;
    if (!partition)
    {
        *start = 0;
        *count = device->sectors;
        return true;
    }
    mbr_partition_t entry;
    if (!mbr_get_partition(disk, partition, &entry))
        return false;
    *start = entry.start_lba;
    *count = entry.sectors;
    return true;
}

static bool mounted_area(unsigned disk, uint32_t start)
{
    for (unsigned i = 0; i < FS_VOLUMES; ++i)
        if (mounts[i].used && mounts[i].disk == disk && mounts[i].start == start)
            return true;
    return false;
}

static bool attach(mount_t *mount, unsigned disk, unsigned partition, bool read_only)
{
    uint32_t start, count;
    if (!area(disk, partition, &start, &count) || mounted_area(disk, start))
        return false;
    for (unsigned d = 0; d < sizeof(drivers) / sizeof(drivers[0]); ++d)
    {
        fs_zero(mount->state, sizeof(mount->state));
        bool only = read_only;
        uint8_t reason = read_only ? FS_READ_ONLY_ASKED : 0;
        if (!drivers[d]->mount(mount->state, disk, start, count, &only, &reason))
            continue;
        mount->used = true;
        mount->read_only = only;
        mount->reason = only ? reason : 0;
        mount->driver = drivers[d];
        mount->disk = disk;
        mount->partition = partition;
        mount->start = start;
        mount->count = count;
        return true;
    }
    return false;
}

static void detach(mount_t *mount)
{
    if (!mount->used)
        return;
    if (!mount->read_only && mount->driver->sync)
        (void)mount->driver->sync(mount->state);
    mount->driver->unmount(mount->state);
    mount->used = false;
}

static bool free_letter(char letter)
{
    if (letter < 'D' || letter > 'Z')
        return false;
    for (unsigned i = 1; i < FS_VOLUMES; ++i)
        if (mounts[i].used && mounts[i].letter == letter)
            return false;
    /* A folder of the root with that name would be hidden. */
    if (mounts[0].used)
    {
        char path[3] = {'/', letter, 0};
        fs_entry_t entry;
        if (mounts[0].driver->stat(mounts[0].state, path, &entry) == FAT32_OK)
            return false;
    }
    return true;
}

static char mount_letter(unsigned disk, unsigned partition, char letter, bool read_only)
{
    if (!letter)
    {
        for (char c = 'D'; c <= 'Z' && !letter; ++c)
            if (free_letter(c))
                letter = c;
    }
    else
    {
        letter = upper(letter);
        if (!free_letter(letter))
            return 0;
    }
    if (!letter)
        return 0;
    for (unsigned i = 1; i < FS_VOLUMES; ++i)
    {
        if (mounts[i].used)
            continue;
        if (!attach(&mounts[i], disk, partition, read_only))
            return 0;
        mounts[i].letter = letter;
        return letter;
    }
    return 0;
}

char vfs_mount(unsigned disk, unsigned partition, char letter, bool read_only)
{
    fat32_lock();
    char result = mount_letter(disk, partition, letter, read_only);
    fat32_unlock();
    return result;
}

fat32_result_t vfs_unmount(char letter)
{
    fat32_lock();
    fat32_result_t result = FAT32_NOT_FOUND;
    for (unsigned i = 1; i < FS_VOLUMES; ++i)
        if (mounts[i].used && mounts[i].letter == upper(letter))
        {
            detach(&mounts[i]);
            result = FAT32_OK;
        }
    fat32_unlock();
    return result;
}

static bool partitions_of(unsigned disk, unsigned *last)
{
    const ata_device_t *device = ata_get_device(disk);
    if (!device || !device->present)
        return false;
    *last = mbr_partition_limit(disk);
    return true;
}

static bool has_system(mount_t *mount)
{
    fs_entry_t entry;
    return mount->driver->stat(mount->state, "/BOOT.CFG", &entry) == FAT32_OK ||
           mount->driver->stat(mount->state, "/SHELL.BIN", &entry) == FAT32_OK;
}

/* Tries the volumes in order; with need_system only one holding the system counts. */
static bool find_root(bool need_system)
{
    for (unsigned disk = 0; disk < ATA_MAX_DEVICES; ++disk)
    {
        unsigned last;
        if (!partitions_of(disk, &last))
            continue;
        for (unsigned part = 1; part <= last + 1; ++part)
        {
            unsigned number = part <= last ? part : 0; /* the whole disk last */
            if (!attach(&mounts[0], disk, number, false))
                continue;
            if (!need_system || has_system(&mounts[0]))
            {
                mounts[0].letter = '/';
                return true;
            }
            detach(&mounts[0]);
        }
    }
    return false;
}

/* Mounts the volumes of a disk not mounted yet; returns the first letter it gave. */
static char mount_disk(unsigned disk)
{
    unsigned last;
    if (!partitions_of(disk, &last))
        return 0;
    bool any = false;
    char first = 0;
    for (unsigned part = 1; part <= last; ++part)
    {
        uint32_t start, count;
        if (!area(disk, part, &start, &count))
            continue;
        any = true;
        if (!mounted_area(disk, start))
        {
            char letter = mount_letter(disk, part, 0, false);
            if (!first)
                first = letter;
        }
    }
    if (!any && !mounted_area(disk, 0))
        first = mount_letter(disk, 0, 0, false);
    return first;
}

static void mount_others(void)
{
    for (unsigned disk = 0; disk < ATA_MAX_DEVICES; ++disk)
        (void)mount_disk(disk);
}

char vfs_disk_added(unsigned disk)
{
    fat32_lock();
    char letter = mount_disk(disk);
    fat32_unlock();
    return letter;
}

void vfs_disk_removed(unsigned disk)
{
    fat32_lock();
    for (unsigned i = 1; i < FS_VOLUMES; ++i)
        if (mounts[i].used && mounts[i].disk == disk)
        {
            mounts[i].read_only = true; /* nothing more is written to a disk that is gone */
            detach(&mounts[i]);
        }
    fat32_unlock();
}

bool vfs_mount_boot(void)
{
    fat32_lock();
    for (unsigned i = 0; i < FS_VOLUMES; ++i)
        detach(&mounts[i]);
    bool found = false;
    int ram = ata_ram_disk();
    if (ram >= 0)
    {
        found = attach(&mounts[0], (unsigned)ram, 0, false);
        if (found)
            mounts[0].letter = '/';
    }
    if (!found)
        found = find_root(true) || find_root(false);
    if (found)
        mount_others();
    fat32_unlock();
    return found;
}

bool vfs_volume(unsigned index, fs_volume_t *volume)
{
    fat32_lock();
    unsigned seen = 0;
    bool found = false;
    for (unsigned i = 0; i < FS_VOLUMES && !found; ++i)
    {
        if (!mounts[i].used || seen++ != index)
            continue;
        fs_zero(volume, sizeof(*volume));
        volume->letter = mounts[i].letter;
        volume->disk = (uint8_t)mounts[i].disk;
        volume->partition = (uint8_t)mounts[i].partition;
        volume->read_only = mounts[i].read_only;
        volume->reason = mounts[i].reason;
        volume->start_lba = mounts[i].start;
        volume->sectors = mounts[i].count;
        mounts[i].driver->info(mounts[i].state, volume);
        found = true;
    }
    fat32_unlock();
    return found;
}

bool vfs_disk_in_use(unsigned disk, uint32_t first, uint32_t count)
{
    for (unsigned i = 0; i < FS_VOLUMES; ++i)
        if (mounts[i].used && mounts[i].disk == disk && first < mounts[i].start + mounts[i].count &&
            mounts[i].start < first + count)
            return true;
    return false;
}

bool vfs_disk_mounted(unsigned disk)
{
    for (unsigned i = 0; i < FS_VOLUMES; ++i)
        if (mounts[i].used && mounts[i].disk == disk)
            return true;
    return false;
}

void vfs_sync(void)
{
    fat32_lock();
    for (unsigned i = 0; i < FS_VOLUMES; ++i)
        if (mounts[i].used && !mounts[i].read_only && mounts[i].driver->sync)
            (void)mounts[i].driver->sync(mounts[i].state);
    fat32_unlock();
}

/* ---- Paths ---- */

/* A path made absolute and plain: no ".", "..", doubled or trailing slashes. */
static bool normalize(const char *path, char out[FS_PATH_CAPACITY])
{
    if (!path)
        return false;
    unsigned used = 1;
    out[0] = '/';
    char name[FS_NAME_CAPACITY];
    const char *p = path;
    while (fs_next_component(&p, name))
    {
        unsigned length = fs_length(name);
        if (length >= FS_NAME_CAPACITY - 1)
            return false;
        if (fs_same_bytes(name, "."))
            continue;
        if (fs_same_bytes(name, ".."))
        {
            while (used > 1 && out[used - 1] != '/')
                --used;
            if (used > 1)
                --used;
            continue;
        }
        if (used > 1)
            out[used++] = '/';
        if (used + length >= FS_PATH_CAPACITY)
            return false;
        fs_copy(out + used, name, length);
        used += length;
    }
    out[used] = '\0';
    return true;
}

/* The volume of a plain path and the path inside it. */
static mount_t *volume_of(const char *plain, char inside[FS_PATH_CAPACITY])
{
    if (plain[1] && (plain[2] == '/' || !plain[2]))
    {
        char letter = upper(plain[1]);
        for (unsigned i = 1; i < FS_VOLUMES; ++i)
            if (mounts[i].used && mounts[i].letter == letter)
            {
                fs_copy_text(inside, plain[2] ? plain + 2 : "/", FS_PATH_CAPACITY);
                return &mounts[i];
            }
    }
    if (!mounts[0].used)
        return 0;
    fs_copy_text(inside, plain, FS_PATH_CAPACITY);
    return &mounts[0];
}

typedef struct
{
    const char *wanted;
    char found[FS_NAME_CAPACITY];
    bool exact;
} alias_search_t;

static bool alias_visit(void *context, const fs_entry_t *entry)
{
    alias_search_t *search = context;
    if (fs_same_bytes(entry->name, search->wanted))
    {
        fs_copy_text(search->found, entry->name, FS_NAME_CAPACITY);
        search->exact = true;
        return false;
    }
    if (!search->found[0] && (fs_same_name(entry->name, search->wanted) ||
                              fs_same_name(entry->alias, search->wanted)))
        fs_copy_text(search->found, entry->name, FS_NAME_CAPACITY);
    return true;
}

/* On case-sensitive volumes a component may be written in another case or as its 8.3 alias;
   rewrites the path with the names the volume has. */
static bool resolve_aliases(mount_t *mount, char path[FS_PATH_CAPACITY])
{
    char resolved[FS_PATH_CAPACITY] = "/";
    unsigned used = 1;
    char name[FS_NAME_CAPACITY];
    const char *p = path;
    while (fs_next_component(&p, name))
    {
        alias_search_t search = {.wanted = name};
        if (mount->driver->list(mount->state, resolved, alias_visit, &search) != FAT32_OK)
            return false;
        const char *use = search.found[0] ? search.found : name;
        unsigned length = fs_length(use);
        if (used > 1)
            resolved[used++] = '/';
        if (used + length >= FS_PATH_CAPACITY)
            return false;
        fs_copy(resolved + used, use, length);
        used += length;
        resolved[used] = '\0';
        if (!search.found[0])
            break; /* the rest cannot exist; keep it for names to create */
    }
    if (*p)
    {
        unsigned rest = fs_length(p);
        if (used + rest >= FS_PATH_CAPACITY)
            return false;
        fs_copy(resolved + used, p, rest + 1);
    }
    fs_copy_text(path, resolved, FS_PATH_CAPACITY);
    return true;
}

/* Names of system files that changed more than their case (tools/long_names.py, LEGACY): an
   old path whose old part names nothing on the root volume opens the new one, so settings,
   shortcuts and pins of older systems keep working. */
static const char *const legacy_names[][2] = {
    {"/GUI/APPS/CALC.BIN", "/GUI/Apps/Calculator.bin"},
    {"/GUI/APPS/CHARMAP.BIN", "/GUI/Apps/CharacterMap.bin"},
    {"/GUI/APPS/SYSINFO.BIN", "/GUI/Apps/SystemInfo.bin"},
    {"/GUI/CORE/COMPOSIT.BIN", "/GUI/Core/Compositor.bin"},
    {"/GUI/CORE/WALLPAPR.BIN", "/GUI/Core/Wallpaper.bin"},
    {"/PICTURES/WALLPAPR", "/Pictures/Wallpapers"},
    {"/PICTURES/SCREENS", "/Pictures/Screenshots"},
    {"/SYSTEM/LANG", "/System/Languages"},
};

/* The length of the old part when path starts with it (in any case) at a whole name, else 0 */
static unsigned legacy_prefix(const char *path, const char *old)
{
    unsigned i = 0;
    while (old[i] && path[i] && upper(path[i]) == upper(old[i]))
        ++i;
    return !old[i] && (!path[i] || path[i] == '/') ? i : 0;
}

/* Rewrites an inside path of the root volume that starts with an old name which is not there. */
static void legacy_path(mount_t *mount, char path[FS_PATH_CAPACITY])
{
    for (unsigned i = 0; i < sizeof(legacy_names) / sizeof(legacy_names[0]); ++i)
    {
        unsigned length = legacy_prefix(path, legacy_names[i][0]);
        if (!length)
            continue;
        char old[FS_PATH_CAPACITY];
        fs_copy_text(old, path, length + 1);
        fs_entry_t entry;
        const char *now = legacy_names[i][1];
        unsigned now_length = fs_length(now), rest = fs_length(path + length);
        if (mount->driver->stat(mount->state, old, &entry) == FAT32_OK || now_length + rest >= FS_PATH_CAPACITY)
            return;
        char result[FS_PATH_CAPACITY];
        fs_copy(result, now, now_length);
        fs_copy(result + now_length, path + length, rest + 1);
        fs_copy_text(path, result, FS_PATH_CAPACITY);
        return;
    }
}

typedef struct
{
    mount_t *mount;
    char path[FS_PATH_CAPACITY];
} target_t;

/* The volume and inside path of a path; with alias set, written names are matched to the names
   on case-sensitive volumes. */
static fat32_result_t target(const char *path, target_t *out, bool alias)
{
    char plain[FS_PATH_CAPACITY];
    if (!normalize(path, plain))
        return FAT32_INVALID_NAME;
    out->mount = volume_of(plain, out->path);
    if (!out->mount)
        return FAT32_NOT_MOUNTED;
    if (out->mount == &mounts[0])
        legacy_path(out->mount, out->path);
    if (alias && out->mount->driver->case_sensitive && !resolve_aliases(out->mount, out->path))
        return FAT32_NOT_FOUND;
    return FAT32_OK;
}

static bool is_root(const target_t *t)
{
    return t->mount == &mounts[0] && fs_same_bytes(t->path, "/");
}

/* "/D" itself: the root of another volume */
static bool volume_root(const target_t *t)
{
    return t->mount != &mounts[0] && fs_same_bytes(t->path, "/");
}

static void volume_entry(const mount_t *mount, fs_entry_t *entry)
{
    fs_zero(entry, sizeof(*entry));
    entry->name[0] = mount->letter;
    entry->alias[0] = mount->letter;
    entry->flags = FS_ENTRY_DIRECTORY | FS_ENTRY_VOLUME | (mount->read_only ? FS_ENTRY_READ_ONLY : 0);
    entry->mode = 0755;
}

/* ---- Calls on paths ---- */

static fat32_result_t stat_locked(const char *path, fs_entry_t *entry)
{
    target_t t;
    fat32_result_t result = target(path, &t, true);
    if (result != FAT32_OK)
        return result;
    if (volume_root(&t))
    {
        volume_entry(t.mount, entry);
        return FAT32_OK;
    }
    return t.mount->driver->stat(t.mount->state, t.path, entry);
}

fat32_result_t vfs_stat(const char *path, fs_entry_t *entry)
{
    fat32_lock();
    fat32_result_t result = stat_locked(path, entry);
    fat32_unlock();
    return result;
}

typedef struct
{
    uint32_t skip;
    uint32_t limit;
    uint32_t seen;
    fs_entry_t *entries;
    void (*visit_old)(const fat32_entry_t *);
} list_context_t;

static void to_old(const fs_entry_t *entry, fat32_entry_t *old)
{
    fs_zero(old, sizeof(*old));
    fs_copy_text(old->name, entry->alias[0] ? entry->alias : entry->name, sizeof(old->name));
    old->cluster = entry->id;
    old->size = entry->size_high ? 0xFFFFFFFFu : entry->size;
    old->directory = (entry->flags & FS_ENTRY_DIRECTORY) != 0;
}

static bool list_visit(void *context, const fs_entry_t *entry)
{
    list_context_t *list = context;
    if (list->visit_old)
    {
        fat32_entry_t old;
        to_old(entry, &old);
        list->visit_old(&old);
        return true;
    }
    if (list->seen >= list->skip && list->seen - list->skip < list->limit)
        list->entries[list->seen - list->skip] = *entry;
    ++list->seen;
    return list->seen < list->skip + list->limit;
}

static fat32_result_t list_locked(const char *path, list_context_t *list)
{
    target_t t;
    fat32_result_t result = target(path, &t, true);
    if (result != FAT32_OK)
        return result;
    result = t.mount->driver->list(t.mount->state, t.path, list_visit, list);
    if (result == FAT32_OK && is_root(&t))
        for (unsigned i = 1; i < FS_VOLUMES; ++i)
            if (mounts[i].used)
            {
                fs_entry_t entry;
                volume_entry(&mounts[i], &entry);
                if (!list_visit(list, &entry))
                    break;
            }
    return result;
}

fat32_result_t vfs_list(const char *path, uint32_t skip, fs_entry_t *entries, uint32_t limit,
                        uint32_t *count)
{
    list_context_t list = {.skip = skip, .limit = limit, .entries = entries};
    fat32_lock();
    fat32_result_t result = list_locked(path, &list);
    fat32_unlock();
    *count = list.seen > skip ? list.seen - skip : 0;
    if (*count > limit)
        *count = limit;
    return result;
}

fat32_result_t fat32_list(const char *path, void (*visit)(const fat32_entry_t *))
{
    list_context_t list = {.visit_old = visit};
    fat32_lock();
    fat32_result_t result = list_locked(path, &list);
    fat32_unlock();
    return result;
}

fat32_result_t fat32_stat(const char *path, fat32_entry_t *entry)
{
    if (!entry)
        return FAT32_BAD_VOLUME;
    fs_entry_t full;
    fat32_result_t result = vfs_stat(path, &full);
    if (result == FAT32_OK)
        to_old(&full, entry);
    return result;
}

fat32_result_t fat32_read_range(const char *path, uint32_t offset, uint8_t *buffer,
                                uint32_t capacity, uint32_t *count)
{
    *count = 0;
    fat32_lock();
    target_t t;
    fat32_result_t result = target(path, &t, true);
    if (result == FAT32_OK)
        result = volume_root(&t) ? FAT32_IS_DIRECTORY
                                 : t.mount->driver->read(t.mount->state, t.path, offset, buffer,
                                                         capacity, count);
    fat32_unlock();
    return result;
}

fat32_result_t fat32_read_file(const char *path, uint8_t *buffer, uint32_t capacity, uint32_t *size)
{
    fat32_lock();
    fs_entry_t entry;
    fat32_result_t result = stat_locked(path, &entry);
    if (result == FAT32_OK && (entry.flags & FS_ENTRY_DIRECTORY))
        result = FAT32_IS_DIRECTORY;
    if (result == FAT32_OK && (entry.size_high || entry.size > capacity))
        result = FAT32_TOO_LARGE;
    if (result == FAT32_OK && entry.size && !buffer)
        result = FAT32_BAD_VOLUME;
    uint32_t count = 0;
    if (result == FAT32_OK && entry.size)
        result = fat32_read_range(path, 0, buffer, entry.size, &count);
    if (result == FAT32_OK && count != entry.size)
        result = FAT32_IO_ERROR;
    if (result == FAT32_OK && size)
        *size = entry.size;
    fat32_unlock();
    return result;
}

fat32_result_t fat32_cat(const char *path, void (*emit)(char))
{
    static uint8_t part[512];
    fat32_lock();
    uint32_t offset = 0;
    fat32_result_t result;
    for (;;)
    {
        uint32_t count = 0;
        result = fat32_read_range(path, offset, part, sizeof(part), &count);
        if (result != FAT32_OK)
            break;
        for (uint32_t i = 0; i < count; ++i)
            emit((char)part[i]);
        if (count < sizeof(part))
            break;
        offset += count;
    }
    fat32_unlock();
    return result;
}

/* A target for a change: on a writable volume, not the root of a volume. */
static fat32_result_t writable(const char *path, target_t *t)
{
    fat32_result_t result = target(path, t, true);
    if (result != FAT32_OK)
        return result;
    if (is_root(t) || volume_root(t))
        return FAT32_INVALID_NAME;
    return t->mount->read_only ? FAT32_READ_ONLY : FAT32_OK;
}

static fat32_result_t changed(fat32_result_t result)
{
    fat32_unlock();
    return result;
}

fat32_result_t fat32_create_file(const char *path)
{
    fat32_lock();
    target_t t;
    fat32_result_t result = writable(path, &t);
    return changed(result == FAT32_OK ? t.mount->driver->create(t.mount->state, t.path) : result);
}

fat32_result_t fat32_write_file(const char *path, const uint8_t *data, uint32_t size)
{
    fat32_lock();
    target_t t;
    fat32_result_t result = writable(path, &t);
    return changed(result == FAT32_OK ? t.mount->driver->write(t.mount->state, t.path, data, size)
                                      : result);
}

fat32_result_t fat32_make_directory(const char *path)
{
    fat32_lock();
    target_t t;
    fat32_result_t result = writable(path, &t);
    return changed(result == FAT32_OK ? t.mount->driver->make_directory(t.mount->state, t.path)
                                      : result);
}

fat32_result_t fat32_remove(const char *path, bool directory)
{
    fat32_lock();
    target_t t;
    fat32_result_t result = writable(path, &t);
    return changed(result == FAT32_OK ? t.mount->driver->remove(t.mount->state, t.path, directory)
                                      : result);
}

fat32_result_t vfs_set_mode(const char *path, uint16_t mode)
{
    fat32_lock();
    target_t t;
    fat32_result_t result = writable(path, &t);
    if (result == FAT32_OK)
        result = t.mount->driver->set_mode ? t.mount->driver->set_mode(t.mount->state, t.path, mode)
                                           : FAT32_UNSUPPORTED;
    return changed(result);
}

fat32_result_t fat32_copy_in(const char *destination, uint32_t size,
                             fat32_result_t (*read)(void *context, uint32_t offset, uint8_t *buffer,
                                                    uint32_t count),
                             void *context)
{
    fat32_lock();
    target_t t;
    fat32_result_t result = writable(destination, &t);
    if (result == FAT32_OK)
        result = t.mount->driver->write_stream(t.mount->state, t.path, size, read, context);
    return changed(result);
}

typedef struct
{
    char path[FS_PATH_CAPACITY];
} source_t;

static fat32_result_t read_source(void *context, uint32_t offset, uint8_t *buffer, uint32_t count)
{
    source_t *source = context;
    uint32_t got = 0;
    fat32_result_t result = fat32_read_range(source->path, offset, buffer, count, &got);
    return result != FAT32_OK ? result : got == count ? FAT32_OK : FAT32_IO_ERROR;
}

/* Copies between volumes pass the data through the volume lock in parts. */
static fat32_result_t copy_across(const char *source, const char *destination, uint32_t size)
{
    static source_t from;
    static bool busy;
    while (busy)
    {
        fat32_unlock();
        scheduler_yield();
        fat32_lock();
    }
    busy = true;
    fs_copy_text(from.path, source, sizeof(from.path));
    fat32_result_t result = fat32_copy_in(destination, size, read_source, &from);
    busy = false;
    return result;
}

static fat32_result_t copy_locked(const char *source, const char *destination)
{
    target_t from, to;
    fat32_result_t result = target(source, &from, true);
    if (result != FAT32_OK)
        return result;
    result = writable(destination, &to);
    if (result != FAT32_OK)
        return result;
    fs_entry_t entry;
    result = volume_root(&from) ? FAT32_IS_DIRECTORY : from.mount->driver->stat(from.mount->state, from.path, &entry);
    if (result != FAT32_OK)
        return result;
    if (entry.flags & FS_ENTRY_DIRECTORY)
        return FAT32_IS_DIRECTORY;
    if (entry.size_high)
        return FAT32_TOO_LARGE;
    if (from.mount == to.mount && from.mount->driver->copy)
        return from.mount->driver->copy(from.mount->state, from.path, to.path);
    return copy_across(source, destination, entry.size);
}

fat32_result_t fat32_copy(const char *source, const char *destination)
{
    fat32_lock();
    return changed(copy_locked(source, destination));
}

/* The destination of a move: on case-sensitive volumes the folders are matched like other
   paths, but the new name stays as written, so a file can get a new spelling. */
static fat32_result_t move_destination(const char *path, target_t *t)
{
    fat32_result_t result = target(path, t, false);
    if (result != FAT32_OK)
        return result;
    char parent[FS_PATH_CAPACITY], name[FS_NAME_CAPACITY];
    if (t->mount->driver->case_sensitive && fs_split(t->path, parent, name) == FAT32_OK)
    {
        if (!resolve_aliases(t->mount, parent))
            return FAT32_NOT_FOUND;
        unsigned used = fs_length(parent), length = fs_length(name);
        if (used > 1)
            parent[used++] = '/';
        if (used + length >= FS_PATH_CAPACITY)
            return FAT32_INVALID_NAME;
        fs_copy(parent + used, name, length + 1);
        fs_copy_text(t->path, parent, FS_PATH_CAPACITY);
    }
    if (is_root(t) || volume_root(t))
        return FAT32_INVALID_NAME;
    return t->mount->read_only ? FAT32_READ_ONLY : FAT32_OK;
}

fat32_result_t fat32_move(const char *source, const char *destination)
{
    fat32_lock();
    target_t from, to;
    fat32_result_t result = writable(source, &from);
    if (result == FAT32_OK)
        result = move_destination(destination, &to);
    if (result == FAT32_OK && from.mount == to.mount)
        return changed(from.mount->driver->move(from.mount->state, from.path, to.path));
    /* Files move between volumes as a copy and a removal; folders do not. */
    if (result == FAT32_OK)
        result = copy_locked(source, destination);
    if (result == FAT32_OK)
        result = from.mount->driver->remove(from.mount->state, from.path, false);
    return changed(result);
}

/* ---- The calls of the first volume API ---- */

bool fat32_mount(unsigned disk, unsigned partition)
{
    fat32_lock();
    bool had = mounts[0].used;
    unsigned old_disk = mounts[0].disk, old_partition = mounts[0].partition;
    detach(&mounts[0]);
    bool mounted = attach(&mounts[0], disk, partition, false);
    if (!mounted && had)
        (void)attach(&mounts[0], old_disk, old_partition, false);
    mounts[0].letter = '/';
    fat32_unlock();
    return mounted;
}

bool fat32_mount_first(void)
{
    if (mounts[0].used)
        return true;
    return vfs_mount_boot();
}

bool fat32_is_mounted(void)
{
    return mounts[0].used;
}

bool fat32_volume_info(fat32_volume_info_t *info)
{
    if (!mounts[0].used || !info)
        return false;
    fs_volume_t volume;
    fat32_lock();
    fs_zero(&volume, sizeof(volume));
    mounts[0].driver->info(mounts[0].state, &volume);
    fat32_unlock();
    uint32_t sectors_per_cluster = volume.cluster_size / ATA_SECTOR_SIZE;
    *info = (fat32_volume_info_t){.disk = mounts[0].disk,
                                  .partition = mounts[0].partition,
                                  .start_lba = mounts[0].start,
                                  .total_sectors = mounts[0].count,
                                  .cluster_count = volume.cluster_size >= 1024 ? volume.total_kib / (volume.cluster_size / 1024u) : volume.total_kib * 2u,
                                  .sectors_per_cluster = (uint8_t)(sectors_per_cluster > 255 ? 255 : sectors_per_cluster)};
    return true;
}

fat32_result_t vfs_check(unsigned disk, unsigned partition, bool repair,
                         void (*report)(const char *line), uint32_t *problems)
{
    uint32_t start, count;
    *problems = 0;
    if (!area(disk, partition, &start, &count))
        return FAT32_NOT_FOUND;
    fat32_lock();
    fat32_result_t result = FAT32_UNSUPPORTED;
    if (vfs_disk_in_use(disk, start, count))
        result = FAT32_PERMISSION;
    for (unsigned d = 0; d < sizeof(drivers) / sizeof(drivers[0]) && result == FAT32_UNSUPPORTED; ++d)
        if (drivers[d]->check)
            result = drivers[d]->check(disk, start, count, repair, report, problems);
    fat32_unlock();
    return result;
}
