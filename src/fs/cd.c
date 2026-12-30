#include "cd.h"
#include "driver.h"
#include "ipc.h"
#include "levels.h"
#include "process.h"
#include "scheduler.h"
#include "timer.h"

#define ANSWER_MS 10000u /* a request the driver leaves longer fails */

/* The one request on its way; others wait for it to finish. */
static struct
{
    bool busy;
    bool done;
    uint32_t request;
    uint32_t result;
    uint32_t count;
    uint8_t data[DRIVER_CD_DATA_LIMIT]; /* the answer's data */
} slot;

static char upper(char c)
{
    return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
}

/* The path inside the disc of a path in /CD, made plain (no ".", ".." or doubled slashes)
   and keeping the spelling of its names, which the driver finds in any case. */
bool cd_path(const char *path, char inside[FS_PATH_CAPACITY])
{
    char plain[FS_PATH_CAPACITY];
    unsigned used = 0;
    const char *p = path;
    for (;;)
    {
        while (*p == '/')
            ++p;
        if (!*p)
            break;
        const char *name = p;
        while (*p && *p != '/')
            ++p;
        unsigned length = (unsigned)(p - name);
        if (length == 1 && name[0] == '.')
            continue;
        if (length == 2 && name[0] == '.' && name[1] == '.')
        {
            while (used && plain[used - 1] != '/')
                --used;
            if (used)
                --used;
            continue;
        }
        if (used + 1 + length >= sizeof(plain))
            return false;
        plain[used++] = '/';
        for (unsigned i = 0; i < length; ++i)
            plain[used + i] = name[i];
        used += length;
    }
    plain[used] = '\0';
    if (upper(plain[1]) != 'C' || upper(plain[2]) != 'D' || (plain[3] && plain[3] != '/'))
        return false;
    const char *rest = plain[3] ? plain + 3 : "/";
    unsigned i = 0;
    do
        inside[i] = rest[i];
    while (rest[i++]);
    return true;
}

bool cd_available(void)
{
    return driver_role_running(DRIVER_ROLE_CD);
}

/* Sends a request and waits for its answer; the answer's data stay in slot.data until
   finish. */
static fat32_result_t ask(uint32_t request, const char *inside, uint32_t offset, uint32_t capacity)
{
    while (slot.busy)
        scheduler_block(&slot, 0);
    process_t *driver = driver_role_process(DRIVER_ROLE_CD);
    if (!driver)
        return FAT32_NOT_FOUND;
    kernel_cd_t message = {
        .type = KERNEL_MSG_CD, .request = request, .offset = offset, .capacity = capacity};
    unsigned i = 0;
    while (inside[i] && i + 1 < sizeof(message.path))
    {
        message.path[i] = inside[i];
        ++i;
    }
    if (inside[i])
        return FAT32_NOT_FOUND;
    slot.busy = true;
    slot.done = false;
    slot.request = request;
    slot.result = FAT32_IO_ERROR;
    slot.count = 0;
    if (!ipc_post(driver, &message, sizeof(message)))
    {
        slot.busy = false;
        scheduler_wake(&slot);
        return FAT32_IO_ERROR;
    }
    uint32_t start = timer_milliseconds();
    while (!slot.done)
    {
        uint32_t waited = timer_milliseconds() - start;
        if (waited >= ANSWER_MS)
            break;
        scheduler_block(&slot.done, (ANSWER_MS - waited) / TIMER_MILLISECONDS_PER_TICK + 1);
    }
    if (!slot.done)
        slot.result = FAT32_IO_ERROR;
    slot.done = true; /* a late answer finds nobody waiting */
    return (fat32_result_t)slot.result;
}

static void finish(void)
{
    slot.busy = false;
    scheduler_wake(&slot);
}

static void copy(uint8_t *target, const uint8_t *source, uint32_t count)
{
    for (uint32_t i = 0; i < count; ++i)
        target[i] = source[i];
}

fat32_result_t cd_stat(const char *inside, fat32_entry_t *entry)
{
    fat32_result_t result = ask(DRIVER_CD_STAT, inside, 0, 1);
    if (result == FAT32_OK && slot.count != 1)
        result = FAT32_IO_ERROR;
    if (result == FAT32_OK)
        copy((uint8_t *)entry, slot.data, sizeof(*entry));
    finish();
    return result;
}

fat32_result_t cd_stat_long(const char *inside, fs_entry_t *entry)
{
    fat32_result_t result = ask(DRIVER_CD_STAT_LONG, inside, 0, 1);
    if (result == FAT32_OK && slot.count != 1)
        result = FAT32_IO_ERROR;
    if (result == FAT32_OK)
    {
        copy((uint8_t *)entry, slot.data, sizeof(*entry));
        entry->name[FS_NAME_CAPACITY - 1] = entry->alias[sizeof(entry->alias) - 1] = '\0';
    }
    finish();
    return result;
}

fat32_result_t cd_list_long(const char *inside, uint32_t skip, fs_entry_t *entries, uint32_t limit,
                            uint32_t *count)
{
    *count = 0;
    uint32_t most = DRIVER_CD_DATA_LIMIT / sizeof(fs_entry_t);
    fat32_result_t result = ask(DRIVER_CD_LIST_LONG, inside, skip, limit < most ? limit : most);
    if (result == FAT32_OK && slot.count <= limit)
    {
        copy((uint8_t *)entries, slot.data, slot.count * sizeof(fs_entry_t));
        for (uint32_t i = 0; i < slot.count; ++i)
            entries[i].name[FS_NAME_CAPACITY - 1] = entries[i].alias[sizeof(entries[i].alias) - 1] = '\0';
        *count = slot.count;
    }
    finish();
    return result;
}

fat32_result_t cd_list(const char *inside, uint32_t skip, fat32_entry_t *entries, uint32_t limit,
                       uint32_t *count)
{
    *count = 0;
    uint32_t most = DRIVER_CD_DATA_LIMIT / sizeof(fat32_entry_t);
    fat32_result_t result = ask(DRIVER_CD_LIST, inside, skip, limit < most ? limit : most);
    if (result == FAT32_OK && slot.count <= limit)
    {
        copy((uint8_t *)entries, slot.data, slot.count * sizeof(fat32_entry_t));
        *count = slot.count;
    }
    finish();
    return result;
}

fat32_result_t cd_read(const char *inside, uint32_t offset, uint8_t *buffer, uint32_t capacity,
                       uint32_t *count)
{
    *count = 0;
    while (*count < capacity)
    {
        uint32_t part =
            capacity - *count < DRIVER_CD_DATA_LIMIT ? capacity - *count : DRIVER_CD_DATA_LIMIT;
        fat32_result_t result = ask(DRIVER_CD_READ, inside, offset + *count, part);
        uint32_t got = slot.count <= part ? slot.count : 0;
        if (result == FAT32_OK)
            copy(buffer + *count, slot.data, got);
        finish();
        if (result != FAT32_OK)
            return result;
        *count += got;
        if (got < part)
            break;
    }
    return FAT32_OK;
}

fat32_result_t cd_read_file(const char *inside, uint8_t *buffer, uint32_t capacity, uint32_t *size)
{
    fat32_entry_t entry;
    fat32_result_t result = cd_stat(inside, &entry);
    if (result != FAT32_OK)
        return result;
    if (entry.directory)
        return FAT32_IS_DIRECTORY;
    if (entry.size > capacity)
        return FAT32_TOO_LARGE;
    uint32_t count;
    result = cd_read(inside, 0, buffer, entry.size, &count);
    if (result == FAT32_OK && count != entry.size)
        result = FAT32_IO_ERROR;
    if (result == FAT32_OK && size)
        *size = entry.size;
    return result;
}

static fat32_result_t copy_part(void *context, uint32_t offset, uint8_t *buffer, uint32_t count)
{
    uint32_t got;
    fat32_result_t result = cd_read(context, offset, buffer, count, &got);
    return result != FAT32_OK ? result : got == count ? FAT32_OK : FAT32_IO_ERROR;
}

fat32_result_t cd_copy(const char *inside, const char *destination)
{
    fat32_entry_t entry;
    fat32_result_t result = cd_stat(inside, &entry);
    if (result != FAT32_OK)
        return result;
    if (entry.directory)
        return FAT32_IS_DIRECTORY;
    char path[FS_PATH_CAPACITY];
    unsigned i = 0;
    do
        path[i] = inside[i];
    while (inside[i++] && i < sizeof(path));
    path[sizeof(path) - 1] = '\0';
    return fat32_copy_in(destination, entry.size, copy_part, path);
}

bool cd_answer(const void *data, uint32_t size)
{
    const driver_cd_answer_t *answer = data;
    if (!slot.busy || slot.done || size < sizeof(*answer) ||
        size - sizeof(*answer) > DRIVER_CD_DATA_LIMIT)
        return false;
    uint32_t bytes = size - sizeof(*answer);
    uint32_t each = slot.request == DRIVER_CD_READ ? 1
                    : slot.request == DRIVER_CD_STAT_LONG || slot.request == DRIVER_CD_LIST_LONG
                        ? sizeof(fs_entry_t)
                        : sizeof(fat32_entry_t);
    if (answer->result == FAT32_OK && bytes != answer->count * each)
        return false;
    copy(slot.data, (const uint8_t *)(answer + 1), bytes);
    slot.result = answer->result;
    slot.count = answer->count;
    slot.done = true;
    scheduler_wake(&slot.done);
    return true;
}

void cd_driver_gone(void)
{
    if (slot.busy && !slot.done)
    {
        slot.result = FAT32_IO_ERROR;
        slot.done = true;
        scheduler_wake(&slot.done);
    }
}
