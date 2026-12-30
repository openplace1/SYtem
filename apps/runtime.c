#include "runtime.h"
#include "console.h"
#include "shell_internal.h"

const app_api_t *app_api;
char *shell_cwd;
uint32_t shell_memory_kib;
uint32_t shell_lower_kib;
bool shell_has_memory_info;

void app_bind(const app_api_t *api)
{
    app_api = api;
    shell_cwd = api->cwd;
    shell_memory_kib = api->memory_above_1mb_kib;
    shell_lower_kib = api->lower_memory_kib;
    shell_has_memory_info = api->has_memory_info;
}

void console_print(const char *text)
{
    app_api->print(text);
}
void console_putc(char c)
{
    app_api->putc(c);
}
void console_clear(void)
{
    app_api->clear();
}
void console_backspace(void)
{
    app_api->backspace();
}

void console_print_u32(uint32_t value)
{
    char digits[10];
    unsigned count = 0;
    do
    {
        digits[count++] = (char)('0' + value % 10);
        value /= 10;
    } while (value);
    while (count)
        console_putc(digits[--count]);
}

void shell_read_line(const char *prompt, char *line, size_t capacity)
{
    app_api->read_line(prompt, line, (uint32_t)capacity);
}

void shell_export_state(void)
{
    if (app_api->version >= 6)
        app_api->export_state();
}

bool app_run(const char *path, uint32_t memory_above_1mb_kib)
{
    (void)memory_above_1mb_kib;
    return app_api->run_program(path, "", true);
}

bool fat32_mount_first(void)
{
    return app_api->mount_first();
}
bool fat32_mount(unsigned disk, unsigned partition)
{
    return app_api->mount(disk, partition);
}
bool fat32_is_mounted(void)
{
    fat32_volume_info_t info;
    return app_api->volume_info(&info);
}
bool fat32_volume_info(fat32_volume_info_t *info)
{
    return app_api->volume_info(info);
}
fat32_result_t fat32_list(const char *path, void (*visit)(const fat32_entry_t *))
{
    return app_api->list(path, visit);
}
fat32_result_t fat32_cat(const char *path, void (*emit)(char))
{
    return app_api->cat(path, emit);
}
fat32_result_t fat32_stat(const char *path, fat32_entry_t *entry)
{
    return app_api->stat(path, entry);
}
fat32_result_t fat32_read_file(const char *path, uint8_t *buffer, uint32_t capacity, uint32_t *size)
{
    return app_api->read_file(path, buffer, capacity, size);
}
fat32_result_t fat32_create_file(const char *path)
{
    return app_api->create_file(path);
}
fat32_result_t fat32_write_file(const char *path, const uint8_t *data, uint32_t size)
{
    return app_api->write_file(path, data, size);
}
fat32_result_t fat32_make_directory(const char *path)
{
    return app_api->make_directory(path);
}
fat32_result_t fat32_remove(const char *path, bool directory)
{
    return app_api->remove(path, directory);
}
fat32_result_t fat32_copy(const char *source, const char *destination)
{
    return app_api->copy(source, destination);
}
fat32_result_t fat32_move(const char *source, const char *destination)
{
    return app_api->move(source, destination);
}
const ata_device_t *ata_get_device(unsigned index)
{
    return app_api->get_device(index);
}
bool mbr_get_partition(unsigned disk, unsigned number, mbr_partition_t *partition)
{
    return app_api->get_partition(disk, number, partition);
}

/* Version 13: volumes of every kind (vfs.h) */
static bool has_volumes(void)
{
    return app_api->version >= 13;
}
fat32_result_t vfs_list(const char *path, uint32_t skip, fs_entry_t *entries, uint32_t limit, uint32_t *count)
{
    *count = 0;
    return has_volumes() ? app_api->list_long(path, skip, entries, limit, count) : FAT32_UNSUPPORTED;
}
fat32_result_t vfs_stat(const char *path, fs_entry_t *entry)
{
    return has_volumes() ? app_api->stat_long(path, entry) : FAT32_UNSUPPORTED;
}
bool vfs_volume(unsigned index, fs_volume_t *volume)
{
    return has_volumes() && app_api->volume(index, volume);
}
char vfs_mount(unsigned disk, unsigned partition, char letter, bool read_only)
{
    return has_volumes() ? app_api->mount_volume(disk, partition, letter, read_only) : 0;
}
fat32_result_t vfs_unmount(char letter)
{
    return has_volumes() ? app_api->unmount(letter) : FAT32_UNSUPPORTED;
}
fat32_result_t vfs_set_mode(const char *path, uint16_t mode)
{
    return has_volumes() ? app_api->set_mode(path, mode) : FAT32_UNSUPPORTED;
}
void vfs_sync(void)
{
    if (has_volumes())
        app_api->sync();
}
bool sys_disk_io(disk_io_t *io)
{
    return has_volumes() && app_api->disk_io(io);
}
fat32_result_t sys_fs_check(fs_check_t *check)
{
    return has_volumes() ? app_api->fs_check(check) : FAT32_UNSUPPORTED;
}
bool sys_disk_info(unsigned index, disk_info_t *info)
{
    return has_volumes() && app_api->disk_info(index, info);
}
