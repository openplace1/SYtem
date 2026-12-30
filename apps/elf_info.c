#include "elf_info.h"
#include "runtime.h"

#define SECTION_LIMIT 64u
#define NAMES_LIMIT 1024u

static bool read_exact(const char *path, uint32_t offset, void *buffer, uint32_t size)
{
    uint32_t count = 0;
    return app_api->read_at(path, offset, buffer, size, &count) == FAT32_OK && count == size;
}

int elf_file_problem(const char *path)
{
    fat32_entry_t entry;
    elf_header_t header = {0};
    uint32_t count = 0;
    if (app_api->stat(path, &entry) != FAT32_OK || entry.directory ||
        app_api->read_at(path, 0, (uint8_t *)&header, sizeof(header), &count) != FAT32_OK)
        return ELF_DAMAGED;
    int problem = elf_check_header(&header, count, entry.size);
    if (problem != ELF_FINE)
        return problem;
    elf_segment_t segments[ELF_SEGMENT_LIMIT];
    uint32_t end = 0;
    if (!read_exact(path, header.segments, segments, header.segment_count * ELF_SEGMENT_SIZE))
        return ELF_DAMAGED;
    return elf_check_segments(&header, segments, entry.size, &end);
}

static bool named(const char *names, uint32_t size, uint32_t at, const char *wanted)
{
    for (; at < size && *wanted; ++at, ++wanted)
        if (names[at] != *wanted)
            return false;
    return !*wanted && at < size && names[at] == '\0';
}

bool elf_read_app_info(const char *path, app_info_t *info)
{
    fat32_entry_t entry;
    elf_header_t header = {0};
    uint32_t count = 0;
    if (app_api->stat(path, &entry) != FAT32_OK ||
        app_api->read_at(path, 0, (uint8_t *)&header, sizeof(header), &count) != FAT32_OK ||
        elf_check_header(&header, count, entry.size) != ELF_FINE)
        return false;
    uint32_t total = header.section_count * ELF_SECTION_SIZE;
    if (header.section_size != ELF_SECTION_SIZE || !header.section_count ||
        header.section_count > SECTION_LIMIT || header.names >= header.section_count ||
        header.sections > entry.size || total > entry.size - header.sections)
        return false;
    static elf_section_t sections[SECTION_LIMIT];
    static char names[NAMES_LIMIT];
    if (!read_exact(path, header.sections, sections, total))
        return false;
    const elf_section_t *table = &sections[header.names];
    uint32_t size = table->size < NAMES_LIMIT ? table->size : NAMES_LIMIT;
    if (table->offset > entry.size || size > entry.size - table->offset ||
        !read_exact(path, table->offset, names, size))
        return false;
    for (unsigned i = 0; i < header.section_count; ++i)
        if (named(names, size, sections[i].name, ".app_info") && sections[i].size >= sizeof(app_info_t) &&
            entry.size >= sizeof(app_info_t) && sections[i].offset <= entry.size - sizeof(app_info_t))
            return read_exact(path, sections[i].offset, info, sizeof(app_info_t)) &&
                   info->magic == APP_INFO_MAGIC;
    return false;
}
