#include "efi.h"
#include "syboot_core.h"

/* SYboot (README: SYboot): SYtem's own boot loader for 64-bit UEFI. It reads \boot\syboot.cfg
   from the partition it was started from (or takes \boot\kernel.elf and, when it is there,
   \boot\system.img as the RAM disk with the option live), loads the kernel's ELF at its
   addresses, the RAM disk right after it, keeps the screen's mode and gives the kernel what
   GRUB's multiboot command gives it: Multiboot 1 information with the memory map, the
   command line, the module and the framebuffer. Then it leaves the firmware and starts the
   kernel in 32-bit protected mode (trampoline.asm). Everything is position independent and the
   image has no relocations (tools/make_efi.py checks). */

static efi_system_table_t *system_table;
static efi_boot_services_t *boot;

void *memcpy(void *to, const void *from, size_t count)
{
    uint8_t *t = to;
    const uint8_t *f = from;
    while (count--)
        *t++ = *f++;
    return to;
}

void *memset(void *to, int value, size_t count)
{
    uint8_t *t = to;
    while (count--)
        *t++ = (uint8_t)value;
    return to;
}

static void say(const char *text)
{
    uint16_t buffer[128];
    while (*text)
    {
        unsigned n = 0;
        for (; *text && n + 2 < 128; ++text)
        {
            if (*text == '\n')
                buffer[n++] = '\r';
            buffer[n++] = (uint8_t)*text;
        }
        buffer[n] = 0;
        system_table->con_out->output_string(system_table->con_out, buffer);
    }
}

static void say_hex(uint64_t value)
{
    char text[19] = "0x";
    for (int i = 0; i < 16; ++i)
    {
        unsigned digit = (unsigned)(value >> (60 - 4 * i)) & 15u;
        text[2 + i] = (char)(digit < 10 ? '0' + digit : 'A' + digit - 10);
    }
    text[18] = '\0';
    say(text);
}

/* An error: the message, a key, and back to the firmware's boot menu */
static efi_status_t fail(const char *what, efi_status_t status)
{
    say("SYboot: ");
    say(what);
    if (status)
    {
        say(" (UEFI status ");
        say_hex(status);
        say(")");
    }
    say("\nPress a key.\n");
    efi_text_input_t *in = system_table->con_in;
    efi_input_key_t key;
    uint64_t index;
    if (in && in->wait_for_key)
    {
        boot->wait_for_event(1, &in->wait_for_key, &index);
        in->read_key_stroke(in, &key);
    }
    return status ? status : EFI_LOAD_ERROR;
}

static void to_wide(uint16_t *out, const char *text, size_t capacity)
{
    size_t i = 0;
    for (; text[i] && i + 1 < capacity; ++i)
        out[i] = (uint8_t)text[i];
    out[i] = 0;
}

static efi_file_t *root;

/* A file's size, or 0 when it cannot be opened */
static efi_file_t *open_file(const char *path, uint64_t *size)
{
    uint16_t name[SYBOOT_PATH];
    to_wide(name, path, SYBOOT_PATH);
    efi_file_t *file = 0;
    if (EFI_ERROR(root->open(root, &file, name, EFI_FILE_MODE_READ, 0)))
        return 0;
    static const efi_guid_t info_guid = EFI_FILE_INFO_GUID;
    union
    {
        efi_file_info_t info;
        uint8_t bytes[512];
    } info;
    uint64_t info_size = sizeof(info);
    if (EFI_ERROR(file->get_info(file, &info_guid, &info_size, &info)))
    {
        file->close(file);
        return 0;
    }
    *size = info.info.file_size;
    return file;
}

static efi_status_t read_all(efi_file_t *file, void *buffer, uint64_t size)
{
    uint8_t *at = buffer;
    while (size)
    {
        uint64_t part = size > (16u << 20) ? (16u << 20) : size; /* some firmware reads less at once */
        uint64_t got = part;
        efi_status_t status = file->read(file, &got, at);
        if (EFI_ERROR(status))
            return status;
        if (!got)
            return EFI_LOAD_ERROR;
        at += got;
        size -= got;
    }
    return EFI_SUCCESS;
}

/* pages below 1 MiB, out of 0x7000..0xAFFF where the kernel starts the other processors */
static uint64_t low_pages(uint64_t pages, uint32_t type)
{
    for (int tries = 0; tries < 8; ++tries)
    {
        uint64_t address = 0x9FFFF;
        if (EFI_ERROR(boot->allocate_pages(EFI_ALLOCATE_MAX_ADDRESS, type, pages, &address)))
            return 0;
        if (address + pages * 4096u <= 0x7000u || address >= 0xB000u)
            return address;
        /* kept, so the next try lands elsewhere */
    }
    return 0;
}

#define INFO_PAGES 4u
#define MAP_OFFSET 1024u
#define MAP_CAPACITY ((INFO_PAGES * 4096u - MAP_OFFSET) / sizeof(multiboot_region_t))

extern const uint8_t syboot_trampoline_start[], syboot_trampoline_end[];

efi_status_t EFIAPI efi_main(efi_handle_t image, efi_system_table_t *table)
{
    system_table = table;
    boot = table->boot_services;
    boot->set_watchdog_timer(0, 0, 0, 0);
    say("SYboot\n");

    static const efi_guid_t loaded_guid = EFI_LOADED_IMAGE_GUID, fs_guid = EFI_SIMPLE_FILE_SYSTEM_GUID,
                            gop_guid = EFI_GOP_GUID;
    efi_loaded_image_t *loaded = 0;
    efi_simple_file_system_t *fs = 0;
    efi_status_t status = boot->handle_protocol(image, &loaded_guid, (void **)&loaded);
    if (!EFI_ERROR(status))
        status = boot->handle_protocol(loaded->device, &fs_guid, (void **)&fs);
    if (!EFI_ERROR(status))
        status = fs->open_volume(fs, &root);
    if (EFI_ERROR(status))
        return fail("cannot read the partition it was started from", status);

    syboot_config_t config;
    syboot_config_defaults(&config);
    uint64_t size = 0;
    efi_file_t *file = open_file("\\boot\\syboot.cfg", &size);
    if (file)
    {
        char text[2048];
        if (size >= sizeof(text) || EFI_ERROR(read_all(file, text, size)))
            return fail("\\boot\\syboot.cfg is too large or cannot be read", 0);
        file->close(file);
        if (syboot_config_parse(&config, text, size))
            return fail("\\boot\\syboot.cfg has a line other than KERNEL=, MODULE=, OPTIONS= or #", 0);
    }

    /* the kernel */
    file = open_file(config.kernel, &size);
    if (!file)
        return fail("the kernel is missing", 0);
    say("kernel ");
    say(config.kernel);
    say("\n");
    uint8_t *elf = 0;
    status = boot->allocate_pool(EFI_LOADER_DATA, size, (void **)&elf);
    if (!EFI_ERROR(status))
        status = read_all(file, elf, size);
    file->close(file);
    if (EFI_ERROR(status))
        return fail("cannot read the kernel", status);
    syboot_kernel_t kernel;
    const char *problem = syboot_elf_plan(elf, size, &kernel);
    if (problem)
        return fail(problem, 0);
    uint64_t address = kernel.low;
    status = boot->allocate_pages(EFI_ALLOCATE_ADDRESS, EFI_LOADER_DATA, (kernel.high - kernel.low) / 4096u, &address);
    if (EFI_ERROR(status))
        return fail("the kernel's memory is taken by the firmware", status);
    for (unsigned i = 0; i < kernel.count; ++i)
    {
        const syboot_segment_t *s = &kernel.segments[i];
        memcpy((void *)(uintptr_t)s->address, elf + s->offset, s->file_size);
        memset((void *)(uintptr_t)(s->address + s->file_size), 0, s->memory_size - s->file_size);
    }
    boot->free_pool(elf);

    /* the information, below 1 MiB where the kernel never gives frames away */
    uint64_t info_address = low_pages(INFO_PAGES, EFI_LOADER_DATA);
    uint64_t jump = low_pages(1, EFI_LOADER_CODE);
    if (!info_address || !jump)
        return fail("no memory below 1 MiB", 0);
    uint8_t *page = (uint8_t *)(uintptr_t)info_address;
    memset(page, 0, INFO_PAGES * 4096u);
    multiboot_info_t *info = (multiboot_info_t *)page;
    char *line = (char *)page + 256;
    char *loader_name = (char *)page + 512;
    multiboot_module_t *module = (multiboot_module_t *)(page + 576);
    char *module_line = (char *)page + 600;
    multiboot_region_t *regions = (multiboot_region_t *)(page + MAP_OFFSET);
    memcpy(loader_name, "SYboot", 7);
    info->boot_loader_name = (uint32_t)(uintptr_t)loader_name;
    info->flags = MB_LOADER_NAME;

    /* the RAM disk: as low as it goes after the kernel, which keeps every frame below its end */
    if (config.module[0])
    {
        file = open_file(config.module, &size);
        if (!file && config.module_set)
            return fail("the module is missing", 0);
        if (file)
        {
            say("module ");
            say(config.module);
            say("\n");
            uint64_t pages = (size + 4095u) / 4096u;
            uint64_t at = (kernel.high + 0xFFFFFu) & ~0xFFFFFull;
            for (; at + pages * 4096u <= 0x100000000ull; at += 0x100000u)
            {
                uint64_t want = at;
                if (!EFI_ERROR(boot->allocate_pages(EFI_ALLOCATE_ADDRESS, EFI_LOADER_DATA, pages, &want)))
                    break;
            }
            if (at + pages * 4096u > 0x100000000ull)
                return fail("no room for the module below 4 GiB", 0);
            status = read_all(file, (void *)(uintptr_t)at, size);
            file->close(file);
            if (EFI_ERROR(status))
                return fail("cannot read the module", status);
            syboot_command_line(module_line, 64, config.module, "");
            *module = (multiboot_module_t){(uint32_t)at, (uint32_t)(at + size), (uint32_t)(uintptr_t)module_line, 0};
            info->mods_count = 1;
            info->mods_addr = (uint32_t)(uintptr_t)module;
            info->flags |= MB_MODULES;
            if (!config.options[0] && !config.module_set)
                memcpy(config.options, "live", 5);
        }
    }
    syboot_command_line(line, 256, config.kernel, config.options);
    info->cmdline = (uint32_t)(uintptr_t)line;
    info->flags |= MB_CMDLINE;

    /* the screen in the mode it is in */
    efi_gop_t *gop = 0;
    if (!EFI_ERROR(boot->locate_protocol(&gop_guid, 0, (void **)&gop)) && gop && gop->mode && gop->mode->info &&
        gop->mode->frame_buffer_base < 0x100000000ull)
    {
        const efi_gop_mode_info_t *mode = gop->mode->info;
        uint32_t masks[3] = {mode->red_mask, mode->green_mask, mode->blue_mask};
        if (syboot_framebuffer_colors(mode->pixel_format, masks, info))
        {
            info->framebuffer_addr = gop->mode->frame_buffer_base;
            info->framebuffer_pitch = mode->pixels_per_scan_line * 4u;
            info->framebuffer_width = mode->width;
            info->framebuffer_height = mode->height;
            info->flags |= MB_FRAMEBUFFER;
        }
    }

    memcpy((void *)(uintptr_t)jump, syboot_trampoline_start, (size_t)(syboot_trampoline_end - syboot_trampoline_start));
    say("starting the kernel\n");

    /* the memory map, then out of the firmware: a changed map means another try */
    uint64_t map_size = 0, key = 0, descriptor_size = 0;
    uint32_t version = 0;
    boot->get_memory_map(&map_size, 0, &key, &descriptor_size, &version);
    map_size += 16u * (descriptor_size ? descriptor_size : 48u);
    uint8_t *map = 0;
    if (EFI_ERROR(boot->allocate_pool(EFI_LOADER_DATA, map_size, (void **)&map)))
        return fail("no memory for the memory map", 0);
    for (int tries = 0;; ++tries)
    {
        uint64_t got = map_size;
        status = boot->get_memory_map(&got, (efi_memory_descriptor_t *)map, &key, &descriptor_size, &version);
        if (EFI_ERROR(status))
            return fail("cannot read the memory map", status);
        uint32_t count = syboot_memory_map(map, got / descriptor_size, descriptor_size, regions, (uint32_t)MAP_CAPACITY);
        info->mmap_addr = (uint32_t)(uintptr_t)regions;
        info->mmap_length = count * (uint32_t)sizeof(multiboot_region_t);
        info->mem_lower = 640;
        info->mem_upper = syboot_memory_upper(regions, count);
        info->flags |= MB_MEMORY_MAP | MB_MEMORY;
        status = boot->exit_boot_services(image, key);
        if (!EFI_ERROR(status))
            break;
        if (tries == 3) /* only GetMemoryMap and ExitBootServices may be called now */
            for (;;)
                __asm__ volatile("hlt");
    }
    void (*start)(uint64_t, uint64_t, uint64_t) = (void (*)(uint64_t, uint64_t, uint64_t))(uintptr_t)jump;
    start(kernel.entry, info_address, jump + 4096u);
    for (;;)
        __asm__ volatile("hlt");
}
