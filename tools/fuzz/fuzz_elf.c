/* ELF programs: the checks the kernel's loader makes before it maps anything (elf.h, as in
   src/proc/loader.c), the pages it would count and the file parts it would copy, and the
   name and icon that apps/elf_info.c reads from the section headers. The input is the file. */
#include "elf_info.h"
#include "runtime.h"
#include <stddef.h>
#include <string.h>

static const uint8_t *file;
static volatile uint32_t sink; /* the bytes the loader would copy are read into it */
static uint32_t file_size;

static fat32_result_t fake_stat(const char *path, fat32_entry_t *entry)
{
    (void)path;
    memset(entry, 0, sizeof(*entry));
    entry->size = file_size;
    return FAT32_OK;
}

static fat32_result_t fake_read_at(const char *path, uint32_t offset, uint8_t *buffer, uint32_t capacity,
                                   uint32_t *count)
{
    (void)path;
    *count = 0;
    if (offset > file_size)
        return FAT32_OK;
    uint32_t part = file_size - offset < capacity ? file_size - offset : capacity;
    memcpy(buffer, file + offset, part);
    *count = part;
    return FAT32_OK;
}

static const app_api_t fake_api = {.stat = fake_stat, .read_at = fake_read_at};
const app_api_t *app_api = &fake_api;

/* What load_elf of the kernel does with a file elf_check_* let through */
static void load(void)
{
    elf_header_t header = {0};
    uint32_t count = file_size < sizeof(header) ? file_size : (uint32_t)sizeof(header);
    memcpy(&header, file, count);
    if (elf_check_header(&header, count, file_size) != ELF_FINE)
        return;
    elf_segment_t segments[ELF_SEGMENT_LIMIT];
    uint32_t bytes = header.segment_count * ELF_SEGMENT_SIZE;
    if (header.segments > file_size || bytes > file_size - header.segments)
        __builtin_trap(); /* elf_check_header promised the headers are in the file */
    memcpy(segments, file + header.segments, bytes);
    uint32_t end = 0;
    if (elf_check_segments(&header, segments, file_size, &end) != ELF_FINE)
        return;
    for (unsigned i = 0; i < header.segment_count; ++i)
    {
        const elf_segment_t *segment = &segments[i];
        if (segment->type != ELF_LOAD || !segment->memory_size)
            continue;
        if (segment->address + segment->memory_size > end || segment->offset > file_size ||
            segment->file_size > file_size - segment->offset)
            __builtin_trap();
        /* the kernel copies file_size bytes from offset: every one must be in the file */
        for (uint64_t at = 0; at < segment->file_size; at += 512)
            sink += file[segment->offset + at];
        if (segment->file_size)
            sink += file[segment->offset + segment->file_size - 1];
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size > 0xFFFFFFFFu)
        return 0;
    file = data;
    file_size = (uint32_t)size;
    (void)elf_file_problem("/FUZZ.ELF");
    app_info_t info;
    (void)elf_read_app_info("/FUZZ.ELF", &info);
    load();
    return 0;
}
