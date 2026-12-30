/* mkfs_image IMAGE KIND START SECTORS [LABEL] [CLUSTER]: formats sectors START.. of an image file
   with the system's own mkfs library. KIND: fat12, fat16, fat32, fat, exfat, ext4. */
#define _FILE_OFFSET_BITS 64
#include "../apps/lib/mkfs.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int fd;
static unsigned long long base;

static bool write_sectors(void *context, uint32_t lba, uint32_t count, const void *data)
{
    (void)context;
    return pwrite(fd, data, (size_t)count * 512, (off_t)((base + lba) * 512)) == (ssize_t)count * 512;
}

int main(int argc, char **argv)
{
    if (argc < 5)
    {
        fprintf(stderr, "usage: %s IMAGE KIND START SECTORS [LABEL] [CLUSTER]\n", argv[0]);
        return 2;
    }
    int kind = !strcmp(argv[2], "fat12") ? MKFS_FAT12 : !strcmp(argv[2], "fat16") ? MKFS_FAT16
             : !strcmp(argv[2], "fat32") ? MKFS_FAT32 : !strcmp(argv[2], "fat") ? MKFS_FAT_AUTO
             : !strcmp(argv[2], "exfat") ? MKFS_EXFAT : !strcmp(argv[2], "ext4") ? MKFS_EXT4 : 0;
    fd = open(argv[1], O_RDWR);
    if (fd < 0 || !kind)
    {
        fprintf(stderr, "cannot open %s or unknown kind\n", argv[1]);
        return 2;
    }
    base = strtoull(argv[3], 0, 0);
    mkfs_options_t options = {.sectors = (uint32_t)strtoul(argv[4], 0, 0), .hidden = (uint32_t)base,
                              .label = argc > 5 ? argv[5] : 0, .cluster_size = argc > 6 ? (uint32_t)strtoul(argv[6], 0, 0) : 0,
                              .serial = 0x5E7E0000u ^ (uint32_t)time(0), .now = (uint32_t)time(0),
                              .write = write_sectors};
    mkfs_result_t result = mkfs_format(kind, &options);
    printf("%s\n", mkfs_error_text(result));
    return result == MKFS_OK ? 0 : 1;
}
