#ifndef SYBOOT_CORE_H
#define SYBOOT_CORE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* What SYboot works out without the firmware (README: SYboot), so tools/tests/test_syboot.c can test
   it on the build computer: its configuration, where the kernel's ELF goes, the Multiboot 1
   memory map from UEFI's and the Multiboot information the kernel gets. */

#define SYBOOT_PATH 96

typedef struct
{
    char kernel[SYBOOT_PATH];  /* \boot\kernel.elf */
    char module[SYBOOT_PATH];  /* the RAM disk; empty: none */
    char options[SYBOOT_PATH]; /* words for the kernel after its path */
    bool module_set;           /* MODULE= given (else the default, only when it is there) */
} syboot_config_t;

void syboot_config_defaults(syboot_config_t *config);
/* KERNEL=, MODULE= (empty: none) and OPTIONS= lines, # comments, blank lines; 0, or the number
   of the first line it does not take */
unsigned syboot_config_parse(syboot_config_t *config, const char *text, size_t length);

#define SYBOOT_SEGMENTS 8

typedef struct
{
    uint64_t offset, file_size, address, memory_size;
} syboot_segment_t;

typedef struct
{
    syboot_segment_t segments[SYBOOT_SEGMENTS];
    unsigned count;
    uint64_t low, high; /* the pages the segments take: [low, high) */
    uint64_t entry;
} syboot_kernel_t;

/* The loadable segments of an ELF64 x86-64 kernel at their physical addresses, below 4 GiB and
   inside the file; 0, or why not */
const char *syboot_elf_plan(const uint8_t *file, uint64_t size, syboot_kernel_t *kernel);

/* Multiboot 1 */
#define MULTIBOOT_LOADER_MAGIC 0x2BADB002u
#define MB_MEMORY 0x1u
#define MB_CMDLINE 0x4u
#define MB_MODULES 0x8u
#define MB_MEMORY_MAP 0x40u
#define MB_LOADER_NAME 0x200u
#define MB_FRAMEBUFFER 0x1000u

typedef struct
{
    uint32_t flags, mem_lower, mem_upper, boot_device, cmdline, mods_count, mods_addr;
    uint32_t syms[4];
    uint32_t mmap_length, mmap_addr, drives_length, drives_addr, config_table, boot_loader_name, apm_table;
    uint32_t vbe[4];
    uint64_t framebuffer_addr;
    uint32_t framebuffer_pitch, framebuffer_width, framebuffer_height;
    uint8_t framebuffer_bpp, framebuffer_type;
    uint8_t red_position, red_size, green_position, green_size, blue_position, blue_size;
} __attribute__((packed)) multiboot_info_t;

typedef struct
{
    uint32_t size;
    uint64_t address, length;
    uint32_t type; /* 1 RAM, 2 reserved, 3 ACPI tables, 4 ACPI NVS, 5 bad */
} __attribute__((packed)) multiboot_region_t;

typedef struct
{
    uint32_t start, end, string, reserved;
} multiboot_module_t;

/* UEFI's memory map (count descriptors of descriptor_size bytes; the layout of
   efi_memory_descriptor_t) as Multiboot regions sorted by address, neighbours of one type
   joined; the number of regions, at most capacity (the highest are left out) */
uint32_t syboot_memory_map(const uint8_t *map, uint64_t count, uint64_t descriptor_size, multiboot_region_t *out,
                           uint32_t capacity);
/* KiB of RAM from 1 MiB on without a hole (mem_upper) */
uint32_t syboot_memory_upper(const multiboot_region_t *regions, uint32_t count);

/* A framebuffer's colours from UEFI's pixel format (0 RGB, 1 BGR, 2 masks) */
bool syboot_framebuffer_colors(uint32_t format, const uint32_t masks[3], multiboot_info_t *info);

/* "path options": the kernel's command line */
void syboot_command_line(char *out, size_t capacity, const char *kernel, const char *options);

#endif
