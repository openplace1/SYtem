/* FAT12/16/32, exFAT and ext4 (src/fs/fat.c, exfat.c, ext4.c with the helpers of vfs.c). The
   input is the start of a 64 MiB disk whose other sectors are zero, or sectors of it in the
   sparse form of load() (make_seeds.py writes the seeds so). Each driver checks the
   volume (fsck, then with repair), mounts it, walks every folder, reads every file, and on a
   volume it may write to makes, writes, moves and removes files and folders, then mounts it
   again. Faults of a driver count; refusing a damaged volume is right. */
#include "fs_driver.h"
#include "fs_host.h"
#include <string.h>

#define DISK_SECTORS 131072u
#define ENTRY_LIMIT 400u

static uint8_t state[FS_STATE_SIZE] __attribute__((aligned(16)));
static uint8_t file_buffer[64 * 1024];
static unsigned entries;

typedef struct
{
    const fs_driver_t *driver;
    char path[FS_PATH_CAPACITY];
    unsigned depth;
} walk_t;

static void report(const char *line)
{
    (void)line;
}

static void walk(const fs_driver_t *driver, const char *path, unsigned depth);

static bool visit(void *context, const fs_entry_t *entry)
{
    walk_t *walk_state = context;
    if (++entries > ENTRY_LIMIT)
        return false;
    char path[FS_PATH_CAPACITY];
    unsigned length = fs_length(walk_state->path);
    unsigned name = fs_length(entry->name);
    if (length + 1 + name >= sizeof(path))
        return true;
    memcpy(path, walk_state->path, length);
    if (length > 1)
        path[length++] = '/';
    memcpy(path + length, entry->name, name + 1);
    if (!fs_valid_name(entry->name))
        return true;
    fs_entry_t again;
    (void)walk_state->driver->stat(state, path, &again);
    if (entry->flags & FS_ENTRY_DIRECTORY)
    {
        if (walk_state->depth < 6)
            walk(walk_state->driver, path, walk_state->depth + 1);
    }
    else
    {
        uint32_t count = 0;
        (void)walk_state->driver->read(state, path, 0, file_buffer, sizeof(file_buffer), &count);
        if (entry->size > 70000)
            (void)walk_state->driver->read(state, path, entry->size - 5000, file_buffer, 8000, &count);
    }
    return true;
}

static void walk(const fs_driver_t *driver, const char *path, unsigned depth)
{
    walk_t context = {.driver = driver, .depth = depth};
    fs_copy_text(context.path, path, sizeof(context.path));
    (void)driver->list(state, path, visit, &context);
}

static void change(const fs_driver_t *driver)
{
    static uint8_t data[20000];
    for (unsigned i = 0; i < sizeof(data); ++i)
        data[i] = (uint8_t)(i * 7);
    (void)driver->create(state, "/NEW.TXT");
    (void)driver->write(state, "/NEW.TXT", data, sizeof(data));
    (void)driver->make_directory(state, "/Folder with a long name");
    (void)driver->write(state, "/Folder with a long name/inside.bin", data, 3000);
    (void)driver->move(state, "/NEW.TXT", "/Folder with a long name/moved.txt");
    if (driver->copy)
        (void)driver->copy(state, "/Folder with a long name/moved.txt", "/COPY.TXT");
    (void)driver->write(state, "/COPY.TXT", data, 10);
    if (driver->set_mode)
        (void)driver->set_mode(state, "/COPY.TXT", 0600);
    (void)driver->remove(state, "/Folder with a long name/inside.bin", false);
    (void)driver->remove(state, "/Folder with a long name", true);
    (void)driver->sync(state);
}

/* A sparse input: "SPRS", then records of a sector number (4 bytes), a count of sectors
   (2 bytes, little endian) and their bytes; sectors not given are zero. Volumes keep their
   metadata far apart (ext4 at 24 MiB), and this keeps such seeds small. */
static bool load(const uint8_t *data, size_t size)
{
    if (size < 4 || memcmp(data, "SPRS", 4) != 0)
        return fs_host_load(data, size, DISK_SECTORS);
    if (!fs_host_load(0, 0, DISK_SECTORS))
        return false;
    for (size_t at = 4; at + 6 <= size;)
    {
        uint32_t sector = (uint32_t)data[at] | (uint32_t)data[at + 1] << 8 | (uint32_t)data[at + 2] << 16 |
                          (uint32_t)data[at + 3] << 24;
        uint32_t count = (uint32_t)data[at + 4] | (uint32_t)data[at + 5] << 8;
        at += 6;
        if ((size - at) / 512u < count)
            count = (uint32_t)((size - at) / 512u);
        if (count && !fs_host_put(sector, count, data + at))
            break;
        at += (size_t)count * 512u;
        if (!count)
            break;
    }
    fs_host_reads = 0;
    return true;
}

static void try_driver(const fs_driver_t *driver, const uint8_t *data, size_t size)
{
    if (!load(data, size))
        return;
    uint32_t problems = 0;
    if (driver->check)
    {
        (void)driver->check(0, 0, DISK_SECTORS, false, report, &problems);
        fs_host_reads = 0;
        (void)driver->check(0, 0, DISK_SECTORS, true, report, &problems);
        if (!load(data, size)) /* the volume as it came, not as repaired */
            return;
    }
    for (int round = 0; round < 2; ++round)
    {
        fs_host_reads = 0;
        bool read_only = false;
        uint8_t reason = 0;
        memset(state, 0, sizeof(state));
        if (!driver->mount(state, 0, 0, DISK_SECTORS, &read_only, &reason))
            return;
        fs_volume_t volume;
        driver->info(state, &volume);
        entries = 0;
        walk(driver, "/", 0);
        if (!read_only && round == 0)
            change(driver);
        driver->unmount(state);
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size > (size_t)DISK_SECTORS * 512u)
        return 0;
    try_driver(&fat_driver, data, size);
    try_driver(&exfat_driver, data, size);
    try_driver(&ext4_driver, data, size);
    return 0;
}
