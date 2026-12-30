#ifndef SYTEM_MKFS_H
#define SYTEM_MKFS_H
#include <stdbool.h>
#include <stdint.h>

/* Creating file systems on a range of sectors. The library only writes through the callback,
   so the same code formats a partition in the system (Disks, format, the installer) and an
   image file on the computer that builds the system. */

typedef bool (*mkfs_write_t)(void *context, uint32_t lba, uint32_t count, const void *data);

enum
{
    MKFS_FAT12 = 12,
    MKFS_FAT16 = 16,
    MKFS_FAT32 = 32,
    MKFS_FAT_AUTO = 1,
    MKFS_EXFAT = 64,
    MKFS_EXT4 = 65
};

typedef struct
{
    uint32_t sectors;      /* size of the volume */
    uint32_t hidden;       /* where the volume starts on the disk (partition LBA) */
    uint32_t cluster_size; /* bytes; 0 chooses by size */
    uint32_t serial;       /* volume serial / UUID seed */
    uint32_t now;          /* seconds since 1970, local time, for dates */
    const char *label;     /* up to 11 characters (FAT) or 15 (exFAT, ext4); may be 0 */
    mkfs_write_t write;
    void *context;
} mkfs_options_t;

typedef enum
{
    MKFS_OK,
    MKFS_TOO_SMALL,
    MKFS_TOO_LARGE,
    MKFS_WRITE_ERROR,
    MKFS_BAD_OPTION
} mkfs_result_t;

/* kind: MKFS_FAT12, MKFS_FAT16, MKFS_FAT32, MKFS_FAT_AUTO (by size), MKFS_EXFAT or MKFS_EXT4 */
mkfs_result_t mkfs_format(int kind, const mkfs_options_t *options);
const char *mkfs_error_text(mkfs_result_t result);
#endif
