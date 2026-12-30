#ifndef SYTEM_DISK_TOOLS_H
#define SYTEM_DISK_TOOLS_H
#include "runtime.h"
#include "vfs.h"
#include "lib/mkfs.h"

/* Shared code of fdisk, format, fsck, Disks and the installer: partition tables read and
   written through raw sectors (sys_disk_io), file system names and volume letters. */

#define DISK_MAX_PARTITIONS 128u
#define DISK_ALIGN 2048u /* partitions start on whole MiB */

enum
{
    PART_FAT32 = 1, /* MBR 0x0C, GPT basic data */
    PART_EXFAT,     /* MBR 0x07, GPT basic data */
    PART_LINUX,     /* MBR 0x83, GPT Linux file system */
    PART_EFI,       /* MBR 0xEF, GPT EFI system */
    PART_BIOS_BOOT, /* GPT BIOS boot (GRUB) */
    PART_FAT16,     /* MBR 0x0E */
    PART_DATA,      /* GPT basic data: FAT, exFAT or NTFS */
    PART_OTHER
};

typedef struct
{
    unsigned number; /* 1-4 primary, 5+ logical; GPT entry number */
    uint8_t type;    /* MBR type byte; on GPT disks the nearest one */
    uint8_t kind;    /* PART_* */
    bool active;
    uint32_t start;
    uint32_t sectors;
    uint8_t guid_type[16];
    uint8_t guid[16];
} disk_part_t;

typedef struct
{
    unsigned disk;
    bool gpt;
    bool table; /* there is a partition table */
    uint32_t sectors;
    uint32_t signature;
    unsigned count;
    disk_part_t parts[DISK_MAX_PARTITIONS];
    uint8_t disk_guid[16];
} disk_table_t;

void out(const char *text);
void out_number(uint32_t value);
void out_size(uint32_t sectors); /* "12 MiB", "3.5 GiB" */
bool parse_number(const char *text, uint32_t *value);
bool same_word(const char *a, const char *b);
/* The words of the command line; returns how many (words[0] is the command) */
unsigned split_words(char *line, unsigned capacity, char **words, unsigned limit);

bool disk_read(unsigned disk, uint32_t lba, uint32_t count, void *buffer);
bool disk_write(unsigned disk, uint32_t lba, uint32_t count, const void *buffer);
bool disk_read_table(unsigned disk, disk_table_t *table);
/* Writes the table: MBR (primary partitions only) or GPT with its copy at the end of the disk. */
bool disk_write_table(disk_table_t *table);
/* A new empty table; gpt or MBR */
void disk_new_table(disk_table_t *table, unsigned disk, uint32_t sectors, bool gpt);
/* Adds a partition of sectors (0: the largest free space) and fills *added; false when there
   is no room or no free number. */
bool disk_add_partition(disk_table_t *table, uint32_t sectors, uint8_t kind, disk_part_t *added);
bool disk_remove_partition(disk_table_t *table, unsigned number);
const char *disk_kind_name(uint8_t kind);
bool disk_kind_parse(const char *text, uint8_t *kind);

/* The volume letter ('/' for the root, 0 when not mounted) of a partition */
char disk_volume_letter(unsigned disk, unsigned partition, fs_volume_t *volume);
/* A letter written by the user (D, /D, d:) to its disk and partition; false when unknown */
bool disk_letter_place(const char *text, unsigned *disk, unsigned *partition, char *letter);
/* Kinds of mkfs by name: fat12, fat16, fat32, fat, exfat, ext4 */
bool disk_mkfs_kind(const char *text, int *kind);
/* Formats a partition (0: the whole disk); mkfs_result_t */
mkfs_result_t disk_format(unsigned disk, uint32_t start, uint32_t sectors, int kind, const char *label);
const char *fs_type_name(uint8_t type);
#endif
