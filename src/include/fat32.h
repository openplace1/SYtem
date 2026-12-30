#ifndef SYTEM_FAT32_H
#define SYTEM_FAT32_H
#include <stdbool.h>
#include <stdint.h>
typedef enum
{
    FAT32_OK,
    FAT32_NOT_MOUNTED,
    FAT32_NOT_FOUND,
    FAT32_NOT_DIRECTORY,
    FAT32_IS_DIRECTORY,
    FAT32_IO_ERROR,
    FAT32_BAD_VOLUME,
    FAT32_EXISTS,
    FAT32_NO_SPACE,
    FAT32_INVALID_NAME,
    FAT32_NOT_EMPTY,
    FAT32_TOO_LARGE,
    FAT32_UNSUPPORTED,
    FAT32_PERMISSION,
    FAT32_READ_ONLY /* the volume is mounted read-only */
} fat32_result_t;
typedef struct
{
    char name[13];
    uint32_t cluster;
    uint32_t size;
    bool directory;
} fat32_entry_t;
typedef struct
{
    unsigned disk;
    unsigned partition;
    uint32_t start_lba;
    uint32_t total_sectors;
    uint32_t cluster_count;
    uint8_t sectors_per_cluster;
} fat32_volume_info_t;
bool fat32_mount(unsigned disk, unsigned partition);
bool fat32_mount_first(void);
bool fat32_is_mounted(void);
bool fat32_volume_info(fat32_volume_info_t *info);
fat32_result_t fat32_list(const char *path, void (*visit)(const fat32_entry_t *));
fat32_result_t fat32_cat(const char *path, void (*emit)(char));
fat32_result_t fat32_read_range(const char *path, uint32_t offset, uint8_t *buffer,
                                uint32_t capacity, uint32_t *count);
fat32_result_t fat32_stat(const char *path, fat32_entry_t *entry);
fat32_result_t fat32_read_file(const char *path, uint8_t *buffer, uint32_t capacity,
                               uint32_t *size);
fat32_result_t fat32_create_file(const char *path);
fat32_result_t fat32_write_file(const char *path, const uint8_t *data, uint32_t size);
fat32_result_t fat32_make_directory(const char *path);
fat32_result_t fat32_remove(const char *path, bool directory);
fat32_result_t fat32_copy(const char *source, const char *destination);
/* Kernel only: a new file of size bytes that read supplies a part at a time (at most 64 KiB).
   read runs while the volume is free, so it may wait for other processes. */
fat32_result_t fat32_copy_in(const char *destination, uint32_t size,
                             fat32_result_t (*read)(void *context, uint32_t offset, uint8_t *buffer,
                                                    uint32_t count),
                             void *context);
fat32_result_t fat32_move(const char *source, const char *destination);

/* Kernel only. One process works on the volume at a time and the public functions above take
   the volume themselves; the lock nests, so a caller can hold it across several of them. Long
   operations pause every few milliseconds so other programs keep running meanwhile. */
struct process;
void fat32_lock(void);
void fat32_unlock(void);
void fat32_pause(void);
/* The caller holds the volume in a system call of a Ring 3 program, so it may wait for a disk
   interrupt and let others run meanwhile (the places fat32_pause yields are such places too). */
bool fat32_may_sleep(void);
/* True while a process holds the volume, perhaps paused in a long operation. */
bool fat32_busy(void);
/* A process that ends while it holds the volume gives it back. */
void fat32_release(const struct process *process);
#endif
