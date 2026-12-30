#include "ata.h"
#include "diskcache.h"
#include "acpi.h"
#include "arch.h"
#include "bootscreen.h"
#include "console.h"
#include "driver.h"
#include "fat32.h"
#include "igd.h"
#include "session.h"
#include "klog.h"
#include "vfs.h"
#include "kernel_app.h"
#include "pci.h"
#include "pmm.h"
#include "power.h"
#include "random.h"
#include "rtc.h"
#include "scheduler.h"
#include "smp.h"
#include "serial.h"
#include "timer.h"
#include "video.h"
#include "vmm.h"
#include <stdbool.h>
#include <stdint.h>

#define MULTIBOOT_MAGIC 0x2BADB002u
#define BOOT_PATH_CAPACITY 128u

typedef struct
{
    uint32_t flags;
    uint32_t mem_lower;
    uint32_t mem_upper;
    uint32_t boot_device;
    uint32_t cmdline;
    uint32_t mods_count;
    uint32_t mods_addr;
    uint32_t syms[4];
    uint32_t mmap_length;
    uint32_t mmap_addr;
    uint32_t drives_length;
    uint32_t drives_addr;
    uint32_t config_table;
    uint32_t boot_loader_name;
    uint32_t apm_table;
    uint32_t vbe[4];
    uint64_t framebuffer_addr;
    uint32_t framebuffer_pitch;
    uint32_t framebuffer_width;
    uint32_t framebuffer_height;
    uint8_t framebuffer_bpp;
    uint8_t framebuffer_type;
} __attribute__((packed)) multiboot_info_t;

typedef struct
{
    uint32_t size;
    uint64_t address;
    uint64_t length;
    uint32_t type;
} __attribute__((packed)) multiboot_region_t;

#define MULTIBOOT_MEMORY_MAP 0x40u
#define MULTIBOOT_FRAMEBUFFER 0x1000u

typedef struct
{
    uint32_t start;
    uint32_t end;
    uint32_t string;
    uint32_t reserved;
} multiboot_module_t;

/* The first module the boot loader loaded is a disk image: the RAM disk of a system started
   from a USB stick or a CD. Frames up to its end stay out of the free memory. */
static uint32_t ram_disk_start;
static uint32_t ram_disk_end;

static void find_ram_disk(const multiboot_info_t *boot)
{
    if (!boot || !(boot->flags & 8) || !boot->mods_count)
        return;
    const multiboot_module_t *module = (const multiboot_module_t *)(uintptr_t)boot->mods_addr;
    if (module->end <= module->start || module->end - module->start < 64u * 1024u)
        return;
    ram_disk_start = module->start;
    ram_disk_end = module->end;
}

extern uint8_t __kernel_end[];

static uint8_t boot_config[512];
static char shell_path[BOOT_PATH_CAPACITY] = "/SHELL.BIN";

const char *kernel_shell_path(void)
{
    return shell_path;
}

/* SMP=0 in BOOT.CFG keeps the other processors stopped */
static bool smp_wanted = true;
/* AML=0 turns the ACPI methods off, S3=1 allows sleep, POWERBUTTON= says what the button does */
static bool aml_wanted = true, s3_wanted;
static uint8_t power_button = POWER_BUTTON_OFF;
/* 16 KiB of free conventional memory for the start code of the other processors */
static uint32_t smp_low;

static bool config_line(const uint8_t *line, unsigned length, const char *text)
{
    unsigned i = 0;
    for (; text[i]; ++i)
        if (i >= length || line[i] != (uint8_t)text[i])
            return false;
    return i == length;
}

static bool read_boot_config(void)
{
    uint32_t size = 0;
    fat32_result_t result = fat32_read_file("/BOOT.CFG", boot_config, sizeof(boot_config), &size);
    if (result == FAT32_NOT_FOUND)
        return true;
    if (result != FAT32_OK)
    {
        console_print("Cannot read BOOT.CFG.\n");
        return false;
    }
    unsigned position = 0;
    bool found = false;
    while (position < size)
    {
        unsigned start = position;
        while (position < size && boot_config[position] != '\n' && boot_config[position] != '\r')
            ++position;
        unsigned end = position;
        while (position < size && (boot_config[position] == '\n' || boot_config[position] == '\r'))
            ++position;
        if (end == start || boot_config[start] == '#')
            continue;
        if (config_line(boot_config + start, end - start, "SMP=0") ||
            config_line(boot_config + start, end - start, "SMP=1"))
        {
            smp_wanted = boot_config[start + 4] == '1';
            continue;
        }
        if (config_line(boot_config + start, end - start, "AML=0") ||
            config_line(boot_config + start, end - start, "AML=1"))
        {
            aml_wanted = boot_config[start + 4] == '1';
            continue;
        }
        if (config_line(boot_config + start, end - start, "S3=0") ||
            config_line(boot_config + start, end - start, "S3=1"))
        {
            s3_wanted = boot_config[start + 3] == '1';
            continue;
        }
        static const char *const simulated[] = {"GPUSIM=OFF", "GPUSIM=ON", "GPUSIM=ALL"};
        bool simulation = false;
        for (unsigned i = 0; i < 3 && !simulation; ++i)
            if (config_line(boot_config + start, end - start, simulated[i]))
            {
                igd_gpu_simulate(i);
                simulation = true;
            }
        if (simulation)
            continue;
        if (end - start > 10 && config_line(boot_config + start, 10, "SCREENSIM="))
        {
            /* SCREENSIM=WIDTHxHEIGHT[,LEFT]: a simulated second screen (session.c) */
            uint32_t size[2] = {0, 0};
            unsigned part = 0;
            bool good = true, left = false;
            for (unsigned i = start + 10; i < end && good; ++i)
            {
                char c = (char)boot_config[i];
                if (c == ',' && part == 1 && end - i == 5 && config_line(boot_config + i + 1, 4, "LEFT"))
                {
                    left = true;
                    break;
                }
                if (c >= '0' && c <= '9' && size[part] < 10000u)
                    size[part] = size[part] * 10u + (uint32_t)(c - '0');
                else if ((c == 'x' || c == 'X') && part == 0)
                    part = 1;
                else
                    good = false;
            }
            if (good && part == 1 && size[0] >= 320 && size[1] >= 200 && size[0] <= 2048 && size[1] <= 2048)
            {
                session_simulate_screen(size[0], size[1], left);
                continue;
            }
        }
        static const char *const buttons[] = {"POWERBUTTON=OFF", "POWERBUTTON=SUSPEND", "POWERBUTTON=IGNORE"};
        bool button = false;
        for (unsigned i = 0; i < 3 && !button; ++i)
            if (config_line(boot_config + start, end - start, buttons[i]))
            {
                power_button = (uint8_t)i;
                button = true;
            }
        if (button)
            continue;
        if (end - start < 7 || boot_config[start] != 'S' || boot_config[start + 1] != 'H' ||
            boot_config[start + 2] != 'E' || boot_config[start + 3] != 'L' ||
            boot_config[start + 4] != 'L' || boot_config[start + 5] != '=' ||
            boot_config[start + 6] != '/' || found || end - start - 6 >= BOOT_PATH_CAPACITY)
        {
            console_print("Invalid BOOT.CFG. Use SHELL=/PATH/FILE.BIN, SMP=0 or 1, AML=0 or 1, S3=0 or 1,\n"
                          "POWERBUTTON=OFF, SUSPEND or IGNORE, GPUSIM=OFF, ON or ALL\n"
                          "and SCREENSIM=WIDTHxHEIGHT[,LEFT].\n");
            return false;
        }
        unsigned length = end - start - 6;
        for (unsigned i = 0; i < length; ++i)
        {
            char c = (char)boot_config[start + 6 + i];
            if (c < 33 || c > 126 || c == '*' || c == '?')
            {
                console_print("Invalid shell path in BOOT.CFG.\n");
                return false;
            }
            shell_path[i] = c;
        }
        shell_path[length] = '\0';
        found = true;
    }
    if (!found)
    {
        console_print("BOOT.CFG has no SHELL= line.\n");
        return false;
    }
    return true;
}

/* The end of usable memory below PHYSMAP_LIMIT: from the memory map when the boot loader gives
   one (UEFI firmware keeps holes low in memory), else 1 MiB + mem_upper. */
static uint64_t memory_top(const multiboot_info_t *boot)
{
    uint64_t top = 0x100000ull + (uint64_t)boot->mem_upper * 1024u;
    if (boot->flags & MULTIBOOT_MEMORY_MAP)
    {
        uint32_t at = boot->mmap_addr, end = boot->mmap_addr + boot->mmap_length;
        while (at + sizeof(multiboot_region_t) <= end)
        {
            const multiboot_region_t *region = (const multiboot_region_t *)(uintptr_t)at;
            if (region->type == 1 && region->address + region->length > top &&
                region->address < PHYSMAP_LIMIT)
                top = region->address + region->length;
            at += region->size + 4;
        }
    }
    return top > PHYSMAP_LIMIT ? PHYSMAP_LIMIT : top;
}

/* Frames above the kernel image hold page tables, kernel objects and program memory: those of
   available regions of the memory map, or everything up to 1 MiB + mem_upper; the RAM disk
   keeps its frames. */
static bool memory_initialize(const multiboot_info_t *boot)
{
    uint64_t top = memory_top(boot);
    if (!vmm_init((uint32_t)top))
    {
        console_print("The processor has no 4 MiB pages. Boot stopped.\n");
        return false;
    }
    uint32_t first = (uint32_t)(uintptr_t)__kernel_end;
    if (ram_disk_end <= first || ram_disk_end > top)
        ram_disk_end = ram_disk_start = 0; /* out of reach: no RAM disk */
    pmm_init(first, (uint32_t)top);
    if (boot->flags & MULTIBOOT_MEMORY_MAP)
    {
        pmm_mark(0, (uint32_t)top, false);
        uint32_t at = boot->mmap_addr, end = boot->mmap_addr + boot->mmap_length;
        while (at + sizeof(multiboot_region_t) <= end)
        {
            const multiboot_region_t *region = (const multiboot_region_t *)(uintptr_t)at;
            if (region->type == 1)
                pmm_note_ram(region->address, region->address + region->length);
            if (region->type == 1 && region->address < top)
            {
                uint64_t stop = region->address + region->length;
                uint32_t from = region->address < first ? first : (uint32_t)region->address;
                if (from < stop)
                    pmm_mark(from, stop > top ? (uint32_t)top : (uint32_t)stop, true);
            }
            at += region->size + 4;
        }
    }
    else
        pmm_note_ram(0, top);
    if (ram_disk_end)
        pmm_mark(ram_disk_start, ram_disk_end, false);
    if (pmm_free_frames() <= PMM_RESERVE_FRAMES * 2)
    {
        console_print("Not enough RAM. Boot stopped.\n");
        return false;
    }
    return true;
}

/* A free 16 KiB of conventional memory (below the EBDA) where the memory map says RAM:
   0x7000 when it is free, as on every PC with a BIOS; else the lowest such place. */
static uint32_t find_smp_low(const multiboot_info_t *boot)
{
    if (!(boot->flags & MULTIBOOT_MEMORY_MAP))
        return 0x7000u;
    uint32_t best = 0;
    for (uint32_t at = boot->mmap_addr; at + sizeof(multiboot_region_t) <= boot->mmap_addr + boot->mmap_length;)
    {
        const multiboot_region_t *region = (const multiboot_region_t *)(uintptr_t)at;
        if (region->type == 1)
        {
            uint64_t from = (region->address + 0xFFFu) & ~0xFFFull, to = region->address + region->length;
            if (from < 0x1000u)
                from = 0x1000u;
            if (to > 0x9F000u)
                to = 0x9F000u;
            if (from <= 0x7000u && to >= 0xB000u)
                return 0x7000u;
            if (!best && from + 0x4000u <= to)
                best = (uint32_t)from;
        }
        at += region->size + 4;
    }
    return best;
}

/* The ACPI regions of the memory map, where a UEFI firmware keeps the RSDP */
/* The first word of the boot loader's name (Multiboot flag 9): "GRUB" or "SYboot" */
static const char *loader_name(const multiboot_info_t *boot)
{
    static char name[17];
    const char *from = boot && (boot->flags & 0x200u) && boot->boot_loader_name
                           ? (const char *)(uintptr_t)boot->boot_loader_name
                           : "GRUB";
    unsigned i = 0;
    for (; i < sizeof(name) - 1 && from[i] > ' ' && from[i] < 127; ++i)
        name[i] = from[i];
    name[i] = '\0';
    return i ? name : "GRUB";
}

/* loader_name's answer, kept for the system shell's LOADER variable */
static const char *started_by = "GRUB";
/* The whole name, which SYboot for BIOS follows with what it found for the screen; copied
   before the memory below 1 MiB is reused, written to the log once the volume is mounted */
static char loader_line[200];

static void keep_loader_line(const multiboot_info_t *boot)
{
    const char *from = boot && (boot->flags & 0x200u) && boot->boot_loader_name
                           ? (const char *)(uintptr_t)boot->boot_loader_name
                           : "";
    unsigned i = 0;
    for (; i < sizeof(loader_line) - 1 && from[i]; ++i)
        loader_line[i] = from[i] >= ' ' && from[i] < 127 ? from[i] : ' ';
    loader_line[i] = '\0';
}

const char *boot_loader(void)
{
    return started_by;
}

static void acpi_start(const multiboot_info_t *boot)
{
    uint64_t regions[2 * 16];
    unsigned count = 0;
    if (boot->flags & MULTIBOOT_MEMORY_MAP)
    {
        uint32_t at = boot->mmap_addr, end = boot->mmap_addr + boot->mmap_length;
        while (at + sizeof(multiboot_region_t) <= end && count < 16)
        {
            const multiboot_region_t *region = (const multiboot_region_t *)(uintptr_t)at;
            if (region->type == 3 || region->type == 4)
            {
                regions[2 * count] = region->address;
                regions[2 * count + 1] = region->length;
                ++count;
            }
            at += region->size + 4;
        }
    }
    acpi_init(regions, count);
}

void kernel_main(uint32_t magic, const void *info)
{
    serial_init();
    const multiboot_info_t *boot = magic == MULTIBOOT_MAGIC ? info : 0;
    /* A UEFI start leaves a framebuffer (type 1: direct colour) instead of text mode */
    if (boot && (boot->flags & MULTIBOOT_FRAMEBUFFER) && boot->framebuffer_type == 1 &&
        boot->framebuffer_addr < 0xFFFFF000ull)
        console_framebuffer((uint32_t)boot->framebuffer_addr, boot->framebuffer_pitch, boot->framebuffer_width,
                            boot->framebuffer_height, boot->framebuffer_bpp);
    console_init();
    video_init();
    arch_initialize();
    smp_boot_cpu();
    bool has_memory = boot && (boot->flags & 1);
    app_initialize(has_memory ? (uint32_t)((memory_top(boot) - 0x100000u) / 1024u) : 0,
                   has_memory ? boot->mem_lower : 0, has_memory);
    console_print("SYtem kernel | x86-64 | ");
    started_by = loader_name(boot);
    keep_loader_line(boot);
    console_print(started_by);
    console_print("\n");
    if (!has_memory)
    {
        console_print("Memory size unknown. Boot stopped.\n");
        return;
    }
    boot_options(boot->flags & 4u ? (const char *)(uintptr_t)boot->cmdline : 0);
    find_ram_disk(boot);
    smp_low = find_smp_low(boot);
    power_sleep_low(smp_low);
    if (!memory_initialize(boot))
        return;
    /* What the processor guards; an older one runs without the missing parts */
    console_print("Memory protection:");
    console_print(vmm_nx() ? " NX" : " no NX");
    console_print(vmm_smep() ? ", SMEP" : ", no SMEP");
    console_print(vmm_smap ? ", SMAP\n" : ", no SMAP\n");
    console_framebuffer_start();
    if (ram_disk_end)
        ata_set_ram_disk(phys_to_virt(ram_disk_start), ram_disk_end - ram_disk_start);
    acpi_start(boot);
    timer_init();
    if (timer_source()[0] != 'P')
    {
        console_print("Timer: ");
        console_print(timer_source());
        console_print(".\n");
    }
    rtc_initialize();
    random_initialize();
    scheduler_initialize();
    process_memory_init();
    pci_scan();
    diskcache_init();
    ata_init();
    if (!vfs_mount_boot())
    {
        console_print("No volume mounted. Boot stopped.\n");
        return;
    }
    if (!read_boot_config())
        return;
    if (loader_line[0])
        klog_add("Boot loader", loader_line);
    power_init(aml_wanted && !boot_option("noaml"), power_button, s3_wanted);
    bootscreen_begin();
    console_print("Starting ");
    console_print(shell_path);
    console_putc('\n');
    if (!loader_start_shell(shell_path))
    {
        console_print("Boot stopped.\n");
        return;
    }
    bootscreen_step(20);
    drivers_boot();
    bool nosmp = boot_option("nosmp");
    smp_start(smp_low, smp_wanted && !nosmp, nosmp ? " (boot option nosmp)" : " (SMP=0 in BOOT.CFG)");
    bootscreen_step(35);
    scheduler_run();
}
