#ifndef SYTEM_ELF_H
#define SYTEM_ELF_H
#include <stdbool.h>
#include <stdint.h>

/* ELF64 programs as SYtem runs them: static x86-64 executables (ET_EXEC) in Ring 3. The loader,
   the elfinfo command and the desktop, which reads the name and icon from the .app_info
   section, share these checks. 32-bit (i386) programs no longer run. */

#define ELF_HEADER_SIZE 64u
#define ELF_SEGMENT_SIZE 56u
#define ELF_SECTION_SIZE 64u
#define ELF_SEGMENT_LIMIT 16u

typedef struct
{
    uint8_t ident[16];
    uint16_t type;
    uint16_t machine;
    uint32_t version;
    uint64_t entry;
    uint64_t segments;  /* e_phoff */
    uint64_t sections;  /* e_shoff */
    uint32_t flags;
    uint16_t header_size;
    uint16_t segment_size;
    uint16_t segment_count;
    uint16_t section_size;
    uint16_t section_count;
    uint16_t names;     /* index of the section with the section names */
} elf_header_t;

typedef struct
{
    uint32_t type;
    uint32_t flags;
    uint64_t offset;
    uint64_t address;
    uint64_t physical;
    uint64_t file_size;
    uint64_t memory_size;
    uint64_t align;
} elf_segment_t;

typedef struct
{
    uint32_t name; /* offset in the names section */
    uint32_t type;
    uint64_t flags;
    uint64_t address;
    uint64_t offset;
    uint64_t size;
    uint32_t link;
    uint32_t info;
    uint64_t align;
    uint64_t entry_size;
} elf_section_t;

#define ELF_CLASS_32 1u
#define ELF_CLASS_64 2u
#define ELF_LITTLE_ENDIAN 1u
#define ELF_TYPE_EXEC 2u
#define ELF_TYPE_DYN 3u
#define ELF_I386 3u
#define ELF_X86_64 62u
#define ELF_LOAD 1u
#define ELF_DYNAMIC 2u
#define ELF_INTERP 3u
#define ELF_TLS 7u
#define ELF_X 1u
#define ELF_W 2u
#define ELF_R 4u

/* Memory of an ELF program: its segments from ELF_LOWEST on, then the heap, which grows with
   brk up to ELF_HEAP_LIMIT bytes, and at the top the stack with unmapped guard pages below
   it. Pages of the heap and the stack come when first touched. */
#define ELF_LOWEST 0x00400000u
#define ELF_STACK_TOP 0x30000000u
#define ELF_STACK_SIZE 0x00100000u
#define ELF_STACK_GUARD 0x00008000u
#define ELF_HIGHEST (ELF_STACK_TOP - ELF_STACK_SIZE - ELF_STACK_GUARD)
#define ELF_HEAP_LIMIT 0x24000000u /* 576 MiB: a browser with a big page needs more than 384 */

enum
{
    ELF_FINE,
    ELF_NOT_ELF,
    ELF_32BIT,          /* an i386 program of the 32-bit SYtem */
    ELF_FOREIGN,        /* big-endian or for another processor */
    ELF_DAMAGED,        /* headers outside the file */
    ELF_SHARED,         /* needs an interpreter and shared libraries */
    ELF_THREAD_STORAGE, /* thread-local storage */
    ELF_NOT_EXECUTABLE, /* ET_DYN (position-independent), object file or core dump */
    ELF_OUT_OF_PLACE    /* a segment outside program memory, or the entry point outside code */
};

static inline bool elf_magic(const uint8_t *bytes)
{
    return bytes[0] == 0x7F && bytes[1] == 'E' && bytes[2] == 'L' && bytes[3] == 'F';
}

/* Checks the first count bytes of a file of file_size bytes up to its program headers. */
static inline int elf_check_header(const elf_header_t *header, uint32_t count, uint32_t file_size)
{
    if (count < 16 || !elf_magic(header->ident))
        return ELF_NOT_ELF;
    if (header->ident[4] == ELF_CLASS_32)
        return ELF_32BIT;
    if (header->ident[4] != ELF_CLASS_64 || count < ELF_HEADER_SIZE)
        return ELF_DAMAGED;
    if (header->ident[5] != ELF_LITTLE_ENDIAN || header->machine != ELF_X86_64)
        return ELF_FOREIGN;
    if (header->segment_size != ELF_SEGMENT_SIZE || !header->segment_count ||
        header->segment_count > ELF_SEGMENT_LIMIT || header->segments > file_size ||
        header->segment_count * ELF_SEGMENT_SIZE > file_size - header->segments)
        return ELF_DAMAGED;
    return ELF_FINE;
}

/* Checks the program headers; *end gets the end of the highest loaded byte. */
static inline int elf_check_segments(const elf_header_t *header, const elf_segment_t *segments,
                                     uint32_t file_size, uint32_t *end)
{
    for (unsigned i = 0; i < header->segment_count; ++i)
    {
        if (segments[i].type == ELF_INTERP || segments[i].type == ELF_DYNAMIC)
            return ELF_SHARED;
        if (segments[i].type == ELF_TLS)
            return ELF_THREAD_STORAGE;
    }
    if (header->type != ELF_TYPE_EXEC)
        return ELF_NOT_EXECUTABLE;
    bool entry_in_code = false;
    uint32_t top = 0;
    for (unsigned i = 0; i < header->segment_count; ++i)
    {
        const elf_segment_t *segment = &segments[i];
        if (segment->type != ELF_LOAD || !segment->memory_size)
            continue;
        if (segment->file_size > segment->memory_size || segment->offset > file_size ||
            segment->file_size > file_size - segment->offset)
            return ELF_DAMAGED;
        if (segment->address < ELF_LOWEST || segment->address > ELF_HIGHEST ||
            segment->memory_size > ELF_HIGHEST - segment->address)
            return ELF_OUT_OF_PLACE;
        if ((segment->flags & ELF_X) && header->entry >= segment->address &&
            header->entry - segment->address < segment->memory_size)
            entry_in_code = true;
        if (segment->address + segment->memory_size > top)
            top = segment->address + segment->memory_size;
    }
    if (!entry_in_code)
        return ELF_OUT_OF_PLACE;
    *end = top;
    return ELF_FINE;
}

static inline const char *elf_problem_text(int problem)
{
    switch (problem)
    {
    case ELF_FINE:
        return "Static x86-64 executable; runs at app level (Ring 3).";
    case ELF_NOT_ELF:
        return "Not an ELF file.";
    case ELF_32BIT:
        return "32-bit ELF program; SYtem is 64-bit and runs only x86-64 programs (build with -m64).";
    case ELF_FOREIGN:
        return "ELF program for another processor; SYtem runs only x86-64 programs.";
    case ELF_DAMAGED:
        return "Damaged ELF file: its headers point outside the file.";
    case ELF_SHARED:
        return "Dynamically linked ELF program; SYtem has no shared libraries (link with -static).";
    case ELF_THREAD_STORAGE:
        return "ELF program uses thread-local storage (TLS), which SYtem does not support.";
    case ELF_NOT_EXECUTABLE:
        return "Not an ELF executable (ET_EXEC); link with -static -no-pie.";
    default:
        return "ELF segments must lie between 0x00400000 and 0x2FEF8000, with the entry point in code.";
    }
}

#endif
