#ifndef SYTEM_MBR_H
#define SYTEM_MBR_H
#include <stdbool.h>
#include <stdint.h>
typedef struct
{
    uint8_t type;
    uint32_t start_lba;
    uint32_t sectors;
} mbr_partition_t;
/* Partition number (1-4 primary, 5+ logical; on GPT disks the entry number); false when there
   is no such partition. */
bool mbr_get_partition(unsigned disk, unsigned number, mbr_partition_t *partition);
/* The highest partition number worth asking for (0: no partition table). */
unsigned mbr_partition_limit(unsigned disk);
bool mbr_is_gpt(unsigned disk);
#endif
