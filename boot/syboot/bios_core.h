#ifndef SYBOOT_BIOS_CORE_H
#define SYBOOT_BIOS_CORE_H
#include <stdbool.h>
#include <stdint.h>
#include "syboot_core.h"
#include "gpu.h" /* apps/drivers: the native mode of GPU.DRV */

/* What SYboot for BIOS works out without the BIOS (README: SYboot), so tools/tests/test_syboot_bios.c
   tests it on the build computer: the memory map from E820, the partitions of a disk (MBR or
   GPT), files of a FAT32 volume and the VBE mode for the screen. */

/* Reads count 512-byte sectors from lba into buffer; false when it cannot */
typedef bool (*syboot_read_t)(void *context, uint64_t lba, uint32_t count, void *buffer);

typedef struct
{
    uint64_t base, length;
    uint32_t type;
} __attribute__((packed)) syboot_e820_t;

/* E820's entries (unsorted, maybe overlapping) as Multiboot regions sorted by address: where
   entries overlap the stricter type wins (anything but RAM over RAM), neighbours of one type
   join, types other than 1, 3, 4 and 5 become 2; the number of regions, at most capacity */
uint32_t syboot_e820_map(const syboot_e820_t *entries, uint32_t count, multiboot_region_t *out, uint32_t capacity);

#define SYBOOT_PARTITIONS 16

typedef struct
{
    uint64_t start, sectors;
} syboot_partition_t;

/* The partitions of the disk that may hold FAT: of a GPT (behind a protective MBR) the EFI
   system and basic data partitions, of an MBR the FAT32, FAT16 and EFI types; in table order */
uint32_t syboot_partitions(syboot_read_t read, void *context, syboot_partition_t *out, uint32_t capacity);

typedef struct
{
    syboot_read_t read;
    void *context;
    uint64_t start;          /* the volume's first sector */
    uint32_t cluster_sectors;
    uint64_t fat;            /* first sector of the first FAT */
    uint64_t data;           /* sector of cluster 2 */
    uint32_t root;           /* the root folder's cluster */
    uint32_t clusters;       /* data clusters + 2: the first cluster number that is not one */
    uint64_t fat_cached;     /* the FAT sector in fat_sector, ~0 none */
    uint8_t fat_sector[512];
    uint8_t sector[512];
} syboot_fat_t;

typedef struct
{
    uint32_t cluster, size;
    bool directory;
} syboot_file_t;

/* A FAT32 volume at sector start; false when it is none */
bool syboot_fat_open(syboot_fat_t *fat, syboot_read_t read, void *context, uint64_t start);
/* A path such as \boot\kernel.elf or /BOOT/KERNEL.ELF (8.3 names in any case) */
bool syboot_fat_find(syboot_fat_t *fat, const char *path, syboot_file_t *file);
/* size bytes from offset of a file into out; false when the volume cannot be read or the file
   is shorter */
bool syboot_fat_read(syboot_fat_t *fat, const syboot_file_t *file, uint32_t offset, uint32_t size, void *out);

typedef struct
{
    uint16_t number;
    uint16_t attributes;   /* VBE mode attributes */
    uint16_t width, height, pitch;
    uint8_t bpp, memory_model;
    uint32_t framebuffer;
    uint8_t red_position, red_size, green_position, green_size, blue_position, blue_size;
} syboot_vbe_mode_t;

/* The mode for the screen: 32-bit direct colour with a linear framebuffer below 4 GiB, of the
   size of the panel (want, from EDID) when there is one, else 1024 x 768, else 800 x 600; -1 none */
int syboot_vbe_pick(const syboot_vbe_mode_t *modes, uint32_t count, uint32_t want_width, uint32_t want_height);
/* The preferred size of an EDID block (its first detailed timing); false when it is not one */
bool syboot_edid_size(const uint8_t edid[128], uint32_t *width, uint32_t *height);
/* The size of the laptop's panel from the Video BIOS Table of an Intel video BIOS (rom, size
   bytes from 0xC0000): "$VBT", its BIOS_DATA_BLOCK, the panel type of block 40 and that panel's
   timing in blocks 41 and 42 (the detailed timing, else fp_timing's x_res and y_res); false
   when there is none */
bool syboot_vbt_panel(const uint8_t *rom, uint32_t size, uint32_t *width, uint32_t *height);
/* The native mode for a pipe of an Intel GPU (Ironlake) that scales the VBE mode onto its
   panel: the pipe shows the VBE framebuffer (its surface is the framebuffer's offset in the
   aperture), its panel fitter scales a smaller source (GPU.DRV's gpu_native_plan), and every
   page of the native size with its 64-byte aligned lines is graphics memory the GTT (gtt,
   entries dwords) maps in one run from the framebuffer's, none of it RAM in the memory map,
   as the kernel checks for page flipping (flip_gtt_linear). Null when it can, else why not. */
const char *syboot_native_plan(const gpu_pipe_t *pipe, uint32_t framebuffer, uint32_t aperture, const uint32_t *gtt,
                               uint32_t entries, const multiboot_region_t *regions, uint32_t region_count,
                               gpu_plan_t *plan);

#endif
