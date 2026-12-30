#include "syboot_core.h"

static void copy_text(char *out, size_t capacity, const char *from, size_t length)
{
    size_t i = 0;
    for (; i + 1 < capacity && i < length; ++i)
        out[i] = from[i];
    out[i] = '\0';
}

static bool starts(const char *line, size_t length, const char *key)
{
    size_t i = 0;
    for (; key[i]; ++i)
        if (i >= length || line[i] != key[i])
            return false;
    return true;
}

void syboot_config_defaults(syboot_config_t *config)
{
    copy_text(config->kernel, sizeof(config->kernel), "\\boot\\kernel.elf", 16);
    copy_text(config->module, sizeof(config->module), "\\boot\\system.img", 16);
    config->options[0] = '\0';
    config->module_set = false;
}

unsigned syboot_config_parse(syboot_config_t *config, const char *text, size_t length)
{
    size_t at = 0;
    unsigned line_number = 0;
    while (at < length)
    {
        size_t start = at;
        while (at < length && text[at] != '\n' && text[at] != '\r')
            ++at;
        size_t end = at;
        if (at < length && text[at] == '\r')
            ++at;
        if (at < length && text[at] == '\n')
            ++at;
        ++line_number;
        while (end > start && (text[end - 1] == ' ' || text[end - 1] == '\t'))
            --end;
        if (end == start || text[start] == '#')
            continue;
        const char *line = text + start;
        size_t size = end - start;
        /* no table of the keys: SYboot has no relocations (tools/make_efi.py) */
        char *fields[] = {config->kernel, config->module, config->options};
        unsigned key = starts(line, size, "KERNEL=") ? 0 : starts(line, size, "MODULE=") ? 1 : starts(line, size, "OPTIONS=") ? 2 : 3;
        if (key == 3)
            return line_number;
        size_t skip = key == 2 ? 8 : 7;
        if (size - skip >= SYBOOT_PATH || (key == 0 && size == skip))
            return line_number;
        for (size_t i = skip; i < size; ++i)
            if ((unsigned char)line[i] < 32 || (unsigned char)line[i] > 126)
                return line_number;
        copy_text(fields[key], SYBOOT_PATH, line + skip, size - skip);
        if (key == 1)
            config->module_set = true;
        if (key < 2) /* paths take \ as UEFI does; / is turned round */
            for (char *c = fields[key]; *c; ++c)
                if (*c == '/')
                    *c = '\\';
    }
    return 0;
}

static uint16_t get16(const uint8_t *p)
{
    return (uint16_t)(p[0] | p[1] << 8);
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)get16(p) | (uint32_t)get16(p + 2) << 16;
}

static uint64_t get64(const uint8_t *p)
{
    return (uint64_t)get32(p) | (uint64_t)get32(p + 4) << 32;
}

const char *syboot_elf_plan(const uint8_t *file, uint64_t size, syboot_kernel_t *kernel)
{
    if (size < 64 || file[0] != 0x7F || file[1] != 'E' || file[2] != 'L' || file[3] != 'F')
        return "not an ELF file";
    if (file[4] != 2 || file[5] != 1 || get16(file + 18) != 62)
        return "not a 64-bit x86 ELF file";
    uint64_t table = get64(file + 32);
    uint16_t entry_size = get16(file + 54), count = get16(file + 56);
    if (entry_size < 56 || table > size || (uint64_t)count * entry_size > size - table)
        return "its program headers are outside it";
    kernel->count = 0;
    kernel->low = ~0ull;
    kernel->high = 0;
    kernel->entry = get64(file + 24);
    for (unsigned i = 0; i < count; ++i)
    {
        const uint8_t *header = file + table + (uint64_t)i * entry_size;
        if (get32(header) != 1) /* PT_LOAD */
            continue;
        syboot_segment_t s = {get64(header + 8), get64(header + 32), get64(header + 24), get64(header + 40)};
        if (!s.memory_size)
            continue;
        if (kernel->count == SYBOOT_SEGMENTS)
            return "it has too many segments";
        if (s.file_size > s.memory_size || s.offset > size || s.file_size > size - s.offset)
            return "a segment is outside the file";
        if (s.address < 0x100000u || s.address >= 0x100000000ull || s.memory_size > 0x100000000ull - s.address)
            return "a segment is not between 1 MiB and 4 GiB";
        kernel->segments[kernel->count++] = s;
        uint64_t low = s.address & ~0xFFFull, high = (s.address + s.memory_size + 0xFFFu) & ~0xFFFull;
        kernel->low = low < kernel->low ? low : kernel->low;
        kernel->high = high > kernel->high ? high : kernel->high;
    }
    if (!kernel->count)
        return "it has nothing to load";
    if (kernel->entry < kernel->low || kernel->entry >= kernel->high)
        return "its entry is outside it";
    return 0;
}

static uint32_t region_type(uint32_t efi_type)
{
    switch (efi_type)
    {
    case 1: /* loader code and data, boot services code and data, conventional memory */
    case 2:
    case 3:
    case 4:
    case 7:
        return 1;
    case 9: /* ACPI tables */
        return 3;
    case 10: /* ACPI NVS */
        return 4;
    case 8: /* unusable */
        return 5;
    default:
        return 2;
    }
}

uint32_t syboot_memory_map(const uint8_t *map, uint64_t count, uint64_t descriptor_size, multiboot_region_t *out,
                           uint32_t capacity)
{
    uint32_t used = 0;
    for (uint64_t i = 0; i < count && descriptor_size >= 40; ++i)
    {
        const uint8_t *d = map + i * descriptor_size;
        uint64_t start = get64(d + 8), length = get64(d + 24) << 12;
        if (!length)
            continue;
        multiboot_region_t region = {20, start, length, region_type(get32(d))};
        /* into place by address */
        uint32_t at = used;
        while (at > 0 && out[at - 1].address > start)
            --at;
        if (used == capacity)
        {
            if (at == used)
                continue; /* the highest: left out */
            --used;
        }
        for (uint32_t k = used; k > at; --k)
            out[k] = out[k - 1];
        out[at] = region;
        ++used;
    }
    uint32_t joined = 0;
    for (uint32_t i = 0; i < used; ++i)
    {
        if (joined && out[joined - 1].type == out[i].type &&
            out[joined - 1].address + out[joined - 1].length == out[i].address)
        {
            out[joined - 1].length += out[i].length;
            continue;
        }
        out[joined++] = out[i];
    }
    return joined;
}

uint32_t syboot_memory_upper(const multiboot_region_t *regions, uint32_t count)
{
    uint64_t end = 0x100000u;
    for (bool grew = true; grew;)
    {
        grew = false;
        for (uint32_t i = 0; i < count; ++i)
            if (regions[i].type == 1 && regions[i].address <= end && regions[i].address + regions[i].length > end)
            {
                end = regions[i].address + regions[i].length;
                grew = true;
            }
    }
    uint64_t kib = (end - 0x100000u) / 1024u;
    return kib > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)kib;
}

static bool mask_field(uint32_t mask, uint8_t *position, uint8_t *size)
{
    if (!mask)
        return false;
    uint8_t p = 0;
    while (!(mask >> p & 1u))
        ++p;
    uint8_t s = 0;
    while (p + s < 32 && mask >> (p + s) & 1u)
        ++s;
    *position = p;
    *size = s;
    return true;
}

bool syboot_framebuffer_colors(uint32_t format, const uint32_t masks[3], multiboot_info_t *info)
{
    info->framebuffer_type = 1; /* direct colour */
    info->framebuffer_bpp = 32;
    info->red_size = info->green_size = info->blue_size = 8;
    info->green_position = 8;
    if (format == 0)
    {
        info->red_position = 0;
        info->blue_position = 16;
        return true;
    }
    if (format == 1)
    {
        info->red_position = 16;
        info->blue_position = 0;
        return true;
    }
    if (format != 2)
        return false;
    return mask_field(masks[0], &info->red_position, &info->red_size) &&
           mask_field(masks[1], &info->green_position, &info->green_size) &&
           mask_field(masks[2], &info->blue_position, &info->blue_size);
}

void syboot_command_line(char *out, size_t capacity, const char *kernel, const char *options)
{
    size_t at = 0;
    for (const char *c = kernel; *c && at + 1 < capacity; ++c)
        out[at++] = *c == '\\' ? '/' : *c;
    if (*options && at + 1 < capacity)
        out[at++] = ' ';
    for (const char *c = options; *c && at + 1 < capacity; ++c)
        out[at++] = *c;
    out[at] = '\0';
}
