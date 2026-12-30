#ifndef SYTEM_VFS_H
#define SYTEM_VFS_H
#include "fat32.h"
#include <stdbool.h>
#include <stdint.h>

/* Volumes of every supported kind (FAT12, FAT16, FAT32, exFAT, ext2/3/4) behind one set of
   calls. The root volume is "/", the others appear as folders of the root named by a letter
   (/D, /E, ...); the disc in the CD drive stays /CD (cd.h). The fat32_* calls of fat32.h work
   on every volume and give 8.3 names; names longer than 8.3 come from vfs_list and vfs_stat. */

#define FS_NAME_CAPACITY 256u
#define FS_PATH_CAPACITY 1024u /* paths up to 1023 bytes */
#define FS_VOLUMES 8u

enum
{
    FS_ENTRY_DIRECTORY = 1,
    FS_ENTRY_READ_ONLY = 2,
    FS_ENTRY_HIDDEN = 4,
    FS_ENTRY_SYSTEM = 8,
    FS_ENTRY_LINK = 16,  /* a symbolic link (ext4), shown but not followed */
    FS_ENTRY_VOLUME = 32 /* a folder of the root that is another volume (/D) or the CD */
};

typedef struct
{
    char name[FS_NAME_CAPACITY]; /* UTF-8 */
    char alias[13];              /* the 8.3 name the fat32_* calls give */
    uint8_t flags;               /* FS_ENTRY_* */
    uint16_t mode;               /* permission bits rwxrwxrwx of ext volumes; 0 elsewhere */
    uint32_t size;               /* bytes; a file of 4 GiB or more has size_high */
    uint32_t size_high;
    uint32_t modified;           /* seconds since 1970-01-01 in local time; 0: unknown */
    uint32_t id;                 /* first cluster or inode number */
    uint16_t owner;              /* account number on ext volumes, 0 elsewhere */
    uint16_t group;
} fs_entry_t;

enum
{
    FS_TYPE_NONE,
    FS_TYPE_FAT12,
    FS_TYPE_FAT16,
    FS_TYPE_FAT32,
    FS_TYPE_EXFAT,
    FS_TYPE_EXT2,
    FS_TYPE_EXT3,
    FS_TYPE_EXT4
};

typedef struct
{
    char letter;      /* '/' for the root volume */
    uint8_t type;     /* FS_TYPE_* */
    uint8_t disk;
    uint8_t partition;
    uint8_t read_only;
    uint8_t reason;   /* why a volume is read-only: FS_READ_ONLY_* */
    uint16_t reserved;
    char label[32];
    uint32_t start_lba;
    uint32_t sectors;
    uint32_t total_kib;
    uint32_t free_kib;
    uint32_t cluster_size;
} fs_volume_t;

enum
{
    FS_READ_ONLY_ASKED = 1,    /* mounted read-only on request */
    FS_READ_ONLY_JOURNAL = 2,  /* an ext volume whose journal waits for recovery */
    FS_READ_ONLY_FEATURES = 3, /* features the driver cannot write */
    FS_READ_ONLY_DIRTY = 4     /* not cleanly unmounted: check it first */
};

/* SYS_DISK_IO: count sectors from lba of disk into or out of buffer. Writes are refused where
   a mounted volume lies; after writing a partition table the kernel reads it again. */
typedef struct
{
    uint32_t disk;
    uint32_t lba;
    uint32_t count; /* at most 128 */
    uint32_t write;
    void *buffer;
} disk_io_t;

/* SYS_FS_CHECK of an unmounted partition: the report lines, separated by '\n' */
typedef struct
{
    uint32_t disk;
    uint32_t partition;
    uint32_t repair;
    uint32_t problems;
    char report[2048];
} fs_check_t;

enum
{
    DISK_KIND_IDE = 1,
    DISK_KIND_SATA = 2,
    DISK_KIND_RAM = 3,
    DISK_KIND_NVME = 4,
    DISK_KIND_USB = 5
};

typedef struct
{
    char model[41];
    uint8_t kind;      /* DISK_KIND_* */
    uint8_t present;
    uint8_t gpt;       /* the partition table is a GPT */
    uint32_t sectors;
    uint32_t partitions; /* the highest partition number worth asking about */
    uint32_t boot;       /* 1 when the root volume lies on this disk */
} disk_info_t;

/* Mounts a partition (0: the whole disk) as the next free letter from D, or as letter when it
   is not 0; read_only mounts it so. Returns the letter, or 0 when nothing could be mounted. */
char vfs_mount(unsigned disk, unsigned partition, char letter, bool read_only);
/* Writes everything back and forgets the volume; the root volume cannot go. */
fat32_result_t vfs_unmount(char letter);
/* Mounts the root volume: a RAM disk given by the boot loader, else the first volume with
   /BOOT.CFG or /SHELL.BIN, else the first volume at all. Then every other volume of every disk
   gets a letter. */
bool vfs_mount_boot(void);
/* A disk that came (mounts its volumes, returns the letter of the first or 0) or went (its
   volumes are forgotten without writing to it) while the system runs: USB disks. */
char vfs_disk_added(unsigned disk);
void vfs_disk_removed(unsigned disk);
/* The mounted volume number index (0: root); false past the last. */
bool vfs_volume(unsigned index, fs_volume_t *volume);
/* True when sectors first..first+count-1 of disk overlap a mounted volume. */
bool vfs_disk_in_use(unsigned disk, uint32_t first, uint32_t count);
/* True when some volume of the disk is mounted. */
bool vfs_disk_mounted(unsigned disk);

/* Up to limit entries of the folder after the first skip ones (long names). */
fat32_result_t vfs_list(const char *path, uint32_t skip, fs_entry_t *entries, uint32_t limit,
                        uint32_t *count);
fat32_result_t vfs_stat(const char *path, fs_entry_t *entry);
/* Changes the permission bits (ext volumes) or the read-only attribute (FAT, exFAT: the owner
   write bit 0200). */
fat32_result_t vfs_set_mode(const char *path, uint16_t mode);
/* Writes back what waits in memory on every volume. */
void vfs_sync(void);
/* A file system check of an unmounted partition: repairs when repair is set. Messages go to
   report, problems found to *problems. */
fat32_result_t vfs_check(unsigned disk, unsigned partition, bool repair,
                         void (*report)(const char *line), uint32_t *problems);
/* Programs (runtime.c): raw sectors, checks and disk descriptions through the system calls */
bool sys_disk_io(disk_io_t *io);
fat32_result_t sys_fs_check(fs_check_t *check);
bool sys_disk_info(unsigned index, disk_info_t *info);
#endif
