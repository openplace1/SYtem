#include "accounts.h"
#include "app.h"
#include "arch.h"
#include "bootscreen.h"
#include "console.h"
#include "cd.h"
#include "driver.h"
#include "elf.h"
#include "environment.h"
#include "fat32.h"
#include "heap.h"
#include "input.h"
#include "kernel_app.h"
#include "levels.h"
#include "pmm.h"
#include "process.h"
#include "pty.h"
#include "random.h"
#include "rtc.h"
#include "scheduler.h"
#include "session.h"
#include "timer.h"
#include "video.h"
#include "vmm.h"

#include <stdint.h>

#define APP_MAX_MEMORY (2048u * 1024u)
#define WINDOW_PAGES (APP_WINDOW_SIZE / PAGE_SIZE)

extern void system_reboot(void);
extern void system_halt(void);

static uint32_t memory_above_1mb_kib;
static uint32_t lower_memory_kib;
static bool has_memory_info;

static char upper(char c)
{
    return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
}

/* Commands that get a ticket when typed at the system shell prompt */
static const struct
{
    const char *path;
    const char *word;
    uint8_t ticket;
} privileged[] = {
    {"/BIN/LEVEL.BIN", "LEVEL", TICKET_LEVEL},   {"/BIN/MOUNT.BIN", "MOUNT", TICKET_MOUNT},
    {"/BIN/KILL.BIN", "KILL", TICKET_KILL},      {"/BIN/REBOOT.BIN", "REBOOT", TICKET_REBOOT},
    {"/BIN/HALT.BIN", "HALT", TICKET_HALT},      {"/BIN/DRIVER.BIN", "DRIVER", TICKET_DRIVER},
    {"/BIN/NET.BIN", "NET", TICKET_NET},         {"/BIN/FORMAT.BIN", "FORMAT", TICKET_DISKS},
    {"/BIN/FDISK.BIN", "FDISK", TICKET_DISKS},   {"/BIN/FSCK.BIN", "FSCK", TICKET_DISKS},
    {"/BIN/INSTALL.BIN", "INSTALL", TICKET_DISKS}, {"/BIN/USER.BIN", "USER", TICKET_ACCOUNTS},
    {"/BIN/POWER.BIN", "POWER", TICKET_HALT}, /* power suspend */
};

static uint8_t privileged_command(const char *path)
{
    for (unsigned id = 0; id < sizeof(privileged) / sizeof(privileged[0]); ++id)
    {
        const char *expected = privileged[id].path;
        unsigned i = 0;
        while (path[i] && expected[i] && upper(path[i]) == expected[i])
            ++i;
        if (!path[i] && !expected[i])
            return privileged[id].ticket;
    }
    return TICKET_NONE;
}

/* kill works without its ticket for the caller's own programs, driver lists drivers and net
   shows the network without it; the others need it. */
static bool ticket_required(uint8_t ticket)
{
    return ticket != TICKET_NONE && ticket != TICKET_KILL && ticket != TICKET_DRIVER && ticket != TICKET_NET &&
           ticket != TICKET_ACCOUNTS;
}

/* Programs come from the volume or from the disc in /CD. */
static fat32_result_t file_read_range(const char *path, uint32_t offset, uint8_t *buffer,
                                      uint32_t capacity, uint32_t *count)
{
    char inside[FS_PATH_CAPACITY];
    return cd_path(path, inside) ? cd_read(inside, offset, buffer, capacity, count)
                                 : fat32_read_range(path, offset, buffer, capacity, count);
}

static fat32_result_t file_stat(const char *path, fat32_entry_t *entry)
{
    char inside[FS_PATH_CAPACITY];
    return cd_path(path, inside) ? cd_stat(inside, entry) : fat32_stat(path, entry);
}

static uint32_t u32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) | ((uint32_t)bytes[2] << 16) |
           ((uint32_t)bytes[3] << 24);
}

static bool copy_text(char *target, unsigned capacity, const char *source)
{
    unsigned i = 0;
    while (source[i])
    {
        if (i + 1 >= capacity)
            return false;
        target[i] = source[i];
        ++i;
    }
    target[i] = '\0';
    return true;
}

static void print_status(int code)
{
    console_print("Program returned ");
    if (code < 0)
    {
        console_putc('-');
        console_print_u32((uint32_t)(-(int64_t)code));
    }
    else
        console_print_u32((uint32_t)code);
    console_putc('\n');
}

void loader_report(int32_t error)
{
    switch (error)
    {
    case PROCESS_NOT_FOUND:
        console_print("Program not found.\n");
        break;
    case PROCESS_TOO_LARGE:
        console_print("SYB program exceeds 2 MiB.\n");
        break;
    case PROCESS_READ_ERROR:
        console_print("Cannot read program.\n");
        break;
    case PROCESS_INVALID:
        console_print("Not a valid SYB or ELF program.\n");
        break;
    case PROCESS_ELF_32BIT:
        console_print(elf_problem_text(ELF_32BIT));
        console_putc('\n');
        break;
    case PROCESS_ELF_DYNAMIC:
        console_print(elf_problem_text(ELF_SHARED));
        console_putc('\n');
        break;
    case PROCESS_ELF_TLS:
        console_print(elf_problem_text(ELF_THREAD_STORAGE));
        console_putc('\n');
        break;
    case PROCESS_ELF_UNSUPPORTED:
        console_print("Not a static x86-64 ELF executable that fits SYtem; elfinfo FILE says why.\n");
        break;
    case PROCESS_ELF_KL:
        console_print("ELF programs run only at app level (Ring 3); type level FILE app.\n");
        break;
    case PROCESS_SYB_32BIT:
        console_print("32-bit SYB program (SYB1-SYB3); SYtem is 64-bit and runs only SYB4 and x86-64 ELF.\n");
        break;
    case PROCESS_NO_MEMORY:
        console_print("Not enough RAM to load a program.\n");
        break;
    case PROCESS_DENIED:
        console_print("Privileged command must be typed at the system shell prompt.\n");
        break;
    case PROCESS_NEEDS_TEXT:
        console_print("kl programs run only in text mode, not on the desktop.\n");
        break;
    case PROCESS_NO_DESKTOP:
        console_print("The desktop is not running.\n");
        break;
    case PROCESS_DRIVER_FILE:
        console_print("Drivers start with the system; type driver to list them.\n");
        break;
    default:
        break;
    }
}

/* The first switch to a process returns into arch_user_start or arch_kernel_start. */
static void prepare_stack(process_t *process, uint32_t entry, bool kernel_level, uint32_t program_stack,
                          bool elf_entry)
{
    uint64_t *top = (uint64_t *)(uintptr_t)(process->kernel_stack + PROCESS_STACK_PAGES * PAGE_SIZE);
    if (kernel_level)
    {
        *--top = program_stack; /* arch_kernel_start finds the stack 16-byte aligned */
        *--top = entry;
        *--top = (uint64_t)(uintptr_t)arch_kernel_start;
    }
    else
    {
        trap_frame_t *frame = (trap_frame_t *)top - 1;
        *frame = (trap_frame_t){.rip = entry,
                                .cs = USER_CODE_SELECTOR,
                                .rflags = 0x202u,
                                /* as if called: rsp is 8 past a 16-byte boundary (System V) */
                                .user_rsp = elf_entry ? program_stack : program_stack - 8,
                                .user_ss = USER_DATA_SELECTOR};
        top = (uint64_t *)frame;
        *--top = (uint64_t)(uintptr_t)arch_user_start;
    }
    *--top = 0x2u; /* RFLAGS for arch_switch: interrupts off, program pages closed */
    for (unsigned i = 0; i < 6; ++i) /* rbp, rbx, r12-r15 for arch_switch */
        *--top = 0;
    process->saved_rsp = (uintptr_t)top;
}

/* A cleared page of the window; the program file is read into it later. A SYB program is
   one flat image of code and data, so its pages that hold the file stay executable; the rest
   of the window (zeroed data and the stack) is not. */
static bool map_page(process_t *process, uint32_t page, bool code)
{
    uint32_t frame = pmm_alloc_user(process_memory_floor(process->flags));
    if (!frame)
        return false;
    uint32_t *words = phys_to_virt(frame);
    for (uint32_t i = 0; i < PAGE_SIZE / 4; ++i)
        words[i] = 0;
    if (!vmm_map(process->directory, process->window_base + page * PAGE_SIZE, frame,
                 PAGE_WRITE | process_page_user(process) | (code ? 0 : PAGE_NOEXEC)))
    {
        pmm_free(frame);
        return false;
    }
    ++process->user_pages;
    return true;
}

/* kl programs get their whole window up front: Ring 0 code cannot take a page fault on its
   own stack. Ring 3 programs get their image and the top stack page, so they can always
   start; other pages come when first touched. */
static uint32_t window_pages(bool kernel_level, uint32_t memory_size)
{
    return kernel_level ? WINDOW_PAGES : (memory_size + PAGE_SIZE - 1) / PAGE_SIZE + 1;
}

static bool map_window(process_t *process, uint32_t pages, uint32_t file_size)
{
    uint32_t code_pages = (file_size + PAGE_SIZE - 1) / PAGE_SIZE;
    for (uint32_t page = 0; page + 1 < pages; ++page)
        if (!map_page(process, page, page < code_pages))
            return false;
    return map_page(process, WINDOW_PAGES - 1, false);
}

/* The file goes straight into the program's pages, which the kernel sees among all RAM. */
static bool read_image(process_t *process, const char *path, uint32_t size)
{
    for (uint32_t offset = 0; offset < size; offset += PAGE_SIZE)
    {
        uint32_t entry = vmm_lookup(process->directory, process->window_base + offset);
        uint32_t part = size - offset < PAGE_SIZE ? size - offset : PAGE_SIZE;
        uint32_t count = 0;
        if (!(entry & PAGE_PRESENT) ||
            file_read_range(path, offset, phys_to_virt(entry & ~0xFFFu), part, &count) != FAT32_OK ||
            count != part)
            return false;
    }
    return true;
}

static uint32_t page_up(uint32_t address)
{
    return (address + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
}

/* Desktop programs belong to the session; /GUI/Desktop.bin and /GUI/Core programs are part of
   it. */
static uint32_t session_flags(const process_t *parent, const char *path, uint32_t flags)
{
    int gui_program = level_gui_program(path);
    if ((parent && (parent->flags & PROCESS_GUI)) || gui_program == LEVEL_GUI_DESKTOP)
        flags |= PROCESS_GUI;
    if (gui_program && (flags & PROCESS_GUI))
        flags |= PROCESS_GUI_CORE | PROCESS_SYSTEM;
    return flags;
}

/* A process with its own address space and kernel stack, which does not run yet. */
static process_t *new_process(process_t *parent, const char *path, const char *args, uint32_t flags,
                              uint8_t authorization)
{
    process_t *process = process_create(parent);
    if (!process)
        return 0;
    (void)copy_text(process->path, sizeof(process->path), path);
    (void)copy_text(process->args, sizeof(process->args), args);
    process->flags = flags;
    /* an app of SYStore without the network permission, and whatever it starts, gets none */
    if ((parent && (parent->flags & PROCESS_NO_NETWORK)) || level_store_no_network(path))
        process->flags |= PROCESS_NO_NETWORK;
    /* The files of Setup and of the driver manager cannot change and they take input only from
       the compositor, so they may save the network settings or control the drivers whoever
       starts them. */
    /* With user accounts only administrators give these programs their tickets. */
    bool admin = account_admin(parent);
    /* SYStore is the one exception: its ticket lets every user install, but only from /Store. */
    process->authorization = authorization != TICKET_NONE   ? authorization
                             : level_store_program(path)    ? TICKET_STORE
                             : !admin                       ? TICKET_NONE
                             : level_setup_program(path)    ? TICKET_SETUP
                             : level_driver_manager(path)   ? TICKET_DRIVERS
                             : level_disk_program(path)     ? TICKET_DISKS
                             : level_accounts_program(path) ? TICKET_ACCOUNTS
                                                            : TICKET_NONE;
    process->directory = vmm_create();
    uint32_t stack = pmm_alloc_run(PROCESS_STACK_PAGES);
    if (stack)
    {
        /* Cleared: nothing of an earlier owner stays on it. Whole pages are written, which
           also drops code QEMU (TCG) once translated from these frames; leaving that made
           every write to the stack slow there (PBKDF2 took 2.4 times as long). */
        process->kernel_stack = PHYSMAP_BASE + stack;
        uint64_t *words = (uint64_t *)(uintptr_t)process->kernel_stack;
        for (uint32_t i = 0; i < PROCESS_STACK_PAGES * PAGE_SIZE / 8u; ++i)
            words[i] = 0;
    }
    if (process->directory && stack)
        return process;
    process_destroy(process);
    return 0;
}

static int32_t start_process(process_t *process, process_t *parent, uint32_t entry, uint32_t stack, bool elf)
{
    pty_attach(process, parent ? parent->pty : 0);
    prepare_stack(process, entry, (process->flags & PROCESS_KERNEL_LEVEL) != 0, stack, elf);
    process_insert(process);
    scheduler_make_ready(process);
    return (int32_t)process->pid;
}

process_t *loader_fork_process(process_t *parent)
{
    /* a child like one spawn starts: in the background, with no ticket of its own */
    uint32_t flags = PROCESS_BACKGROUND | (parent->flags & (PROCESS_GUI | PROCESS_SYSTEM));
    process_t *child = new_process(parent, parent->path, parent->args, flags, TICKET_NONE);
    if (child)
        child->authorization = TICKET_NONE;
    return child;
}

int32_t loader_start_fork(process_t *child, process_t *parent, const trap_frame_t *frame)
{
    pty_attach(child, parent->pty);
    uint64_t *top = (uint64_t *)(uintptr_t)(child->kernel_stack + PROCESS_STACK_PAGES * PAGE_SIZE);
    trap_frame_t *copy = (trap_frame_t *)top - 1;
    *copy = *frame;
    copy->rax = 0; /* the child's result of process_fork */
    top = (uint64_t *)copy;
    *--top = (uint64_t)(uintptr_t)arch_user_start;
    *--top = 0x2u; /* RFLAGS for arch_switch */
    for (unsigned i = 0; i < 6; ++i)
        *--top = 0;
    child->saved_rsp = (uintptr_t)top;
    process_insert(child);
    scheduler_make_ready(child);
    return (int32_t)child->pid;
}

static int32_t elf_error(int problem)
{
    switch (problem)
    {
    case ELF_32BIT:
        return PROCESS_ELF_32BIT;
    case ELF_SHARED:
        return PROCESS_ELF_DYNAMIC;
    case ELF_THREAD_STORAGE:
        return PROCESS_ELF_TLS;
    default:
        return PROCESS_ELF_UNSUPPORTED;
    }
}

/* Maps the pages of a loaded segment, writable only if the segment is and executable only if
   the segment is (a page two segments share gets the rights of both), and reads the segment's
   part of the file into them; the rest stays zero. */
static int32_t load_segment(process_t *process, const char *path, const elf_segment_t *segment)
{
    uint32_t end = segment->address + segment->memory_size;
    for (uint32_t page = segment->address & ~0xFFFu; page < end; page += PAGE_SIZE)
    {
        uint32_t entry = vmm_lookup(process->directory, page);
        uint32_t frame = entry & ~0xFFFu;
        bool fresh = !(entry & PAGE_PRESENT);
        if (fresh)
        {
            frame = pmm_alloc_user(process_memory_floor(process->flags));
            if (!frame)
                return PROCESS_NO_MEMORY;
            uint32_t *words = phys_to_virt(frame);
            for (uint32_t i = 0; i < PAGE_SIZE / 4; ++i)
                words[i] = 0;
        }
        uint32_t access = PAGE_USER | ((segment->flags & ELF_W) || (entry & PAGE_WRITE) ? PAGE_WRITE : 0);
        if (!(segment->flags & ELF_X) && (fresh || (entry & PAGE_NOEXEC)))
            access |= PAGE_NOEXEC;
        if (!vmm_map(process->directory, page, frame, access))
        {
            if (fresh)
                pmm_free(frame);
            return PROCESS_NO_MEMORY;
        }
        if (fresh)
            ++process->user_pages;
    }
    for (uint32_t done = 0; done < segment->file_size;)
    {
        uint32_t address = segment->address + done;
        uint32_t part = PAGE_SIZE - (address & 0xFFFu);
        if (part > segment->file_size - done)
            part = segment->file_size - done;
        uint8_t *bytes =
            (uint8_t *)phys_to_virt(vmm_lookup(process->directory, address) & ~0xFFFu) + (address & 0xFFFu);
        uint32_t count = 0;
        if (file_read_range(path, segment->offset + done, bytes, part, &count) != FAT32_OK || count != part)
            return PROCESS_READ_ERROR;
        done += part;
    }
    return 0;
}

#define ELF_ARGUMENT_LIMIT 64u

/* The stack an ELF program starts with, as System V lays it out: argc, the argv pointers and a
   null, an empty environment (programs ask the kernel for their own copy) and an auxiliary
   vector with the page size. The words of the command line are the arguments; double quotes
   keep spaces inside one. Returns the stack pointer, 0 without memory. */
static uint32_t elf_stack(process_t *process)
{
    uint32_t page = process->stack_top - PAGE_SIZE;
    uint32_t frame = pmm_alloc_user(process_memory_floor(process->flags));
    if (!frame)
        return 0;
    uint8_t *bytes = phys_to_virt(frame);
    for (uint32_t i = 0; i < PAGE_SIZE; ++i)
        bytes[i] = 0;
    if (!vmm_map(process->directory, page, frame, PAGE_USER | PAGE_WRITE | PAGE_NOEXEC))
    {
        pmm_free(frame);
        return 0;
    }
    ++process->user_pages;
    char *strings = (char *)bytes + PAGE_SIZE - 1024;
    uint32_t offsets[ELF_ARGUMENT_LIMIT];
    unsigned count = 0;
    unsigned length = 0;
    for (const char *c = process->args; count < ELF_ARGUMENT_LIMIT;)
    {
        while (*c == ' ' || *c == '\t')
            ++c;
        if (!*c)
            break;
        offsets[count++] = length;
        for (bool quoted = false; *c && (quoted || (*c != ' ' && *c != '\t')); ++c)
            if (*c == '"')
                quoted = !quoted;
            else
                strings[length++] = *c;
        strings[length++] = '\0';
    }
    if (!count)
    {
        offsets[count++] = 0;
        (void)copy_text(strings, 512, process->path);
    }
    uint32_t start = (PAGE_SIZE - 1024 - (count + 7) * 8) & ~15u;
    uint64_t *words = (uint64_t *)(bytes + start);
    uint32_t base = page + PAGE_SIZE - 1024;
    unsigned w = 0;
    words[w++] = count;
    for (unsigned i = 0; i < count; ++i)
        words[w++] = base + offsets[i];
    words[w++] = 0;
    words[w++] = 0;
    words[w++] = 6; /* AT_PAGESZ */
    words[w++] = PAGE_SIZE;
    words[w++] = 0; /* AT_NULL */
    words[w++] = 0;
    return page + start;
}

/* ASLR: /System/SECURITY.CFG with the line ASLR=0 turns it off (for debugging). The file is
   read at every start of an ELF program, so the setting counts from the next one. */
static bool aslr_enabled(void)
{
    char text[256];
    uint32_t size = 0;
    if (fat32_read_file("/SYSTEM/SECURITY.CFG", (uint8_t *)text, sizeof(text) - 1, &size) != FAT32_OK)
        return true;
    text[size] = '\0';
    static const char key[] = "ASLR=";
    for (uint32_t i = 0; i + sizeof(key) <= size; ++i)
    {
        if (i && text[i - 1] != '\n')
            continue;
        unsigned k = 0;
        while (key[k] && text[i + k] == key[k])
            ++k;
        if (!key[k])
            return text[i + k] != '0';
    }
    return true;
}

/* A random number of pages below limit */
static uint32_t random_pages(uint32_t limit)
{
    uint32_t value = 0;
    random_fill(&value, sizeof(value));
    return limit ? value % limit : 0;
}

#define ASLR_STACK_PAGES 16384u /* the stack top moves down by up to 64 MiB */
#define ASLR_HEAP_PAGES 4096u   /* the heap starts up to 16 MiB after the program */

/* Where the stack and the heap of an ELF program lie: the stack ends at ELF_STACK_TOP and the
   heap starts right after the last segment, or, with ASLR, both moved by a random number of
   pages, never so far that the heap could not grow by ELF_HEAP_LIMIT before the stack guard. */
static void place_elf(process_t *process, uint32_t image_end)
{
    uint32_t heap_gap = 0, stack_shift = 0;
    process->aslr = aslr_enabled();
    if (process->aslr)
    {
        heap_gap = random_pages(ASLR_HEAP_PAGES) * PAGE_SIZE;
        uint32_t lowest_stack = image_end + heap_gap + ELF_HEAP_LIMIT + ELF_STACK_GUARD + ELF_STACK_SIZE;
        uint32_t room = ELF_STACK_TOP > lowest_stack ? (ELF_STACK_TOP - lowest_stack) / PAGE_SIZE : 0;
        stack_shift = random_pages(room < ASLR_STACK_PAGES ? room : ASLR_STACK_PAGES) * PAGE_SIZE;
        if (!room)
            heap_gap = 0; /* a program that fills its memory keeps the fixed layout */
    }
    process->stack_top = ELF_STACK_TOP - stack_shift;
    process->stack_low = process->stack_top - ELF_STACK_SIZE;
    process->heap_start = image_end + heap_gap;
    process->heap_end = process->heap_start;
    uint32_t heap_highest = process->stack_low - ELF_STACK_GUARD;
    if (heap_highest > ELF_HIGHEST)
        heap_highest = ELF_HIGHEST;
    process->heap_limit = heap_highest - process->heap_start > ELF_HEAP_LIMIT ? process->heap_start + ELF_HEAP_LIMIT
                                                                              : heap_highest;
}

/* Static x86-64 executables run in Ring 3, in the text shell and on the desktop alike. */
static int32_t load_elf(process_t *parent, const char *path, const char *args, uint32_t flags,
                        uint8_t authorization, uint32_t size)
{
    elf_header_t header;
    elf_segment_t segments[ELF_SEGMENT_LIMIT];
    uint32_t count = 0;
    uint32_t end = 0;
    if (file_read_range(path, 0, (uint8_t *)&header, sizeof(header), &count) != FAT32_OK)
        return PROCESS_READ_ERROR;
    int problem = elf_check_header(&header, count, size);
    if (problem == ELF_FINE)
    {
        uint32_t bytes = header.segment_count * ELF_SEGMENT_SIZE;
        if (file_read_range(path, header.segments, (uint8_t *)segments, bytes, &count) != FAT32_OK ||
            count != bytes)
            return PROCESS_READ_ERROR;
        problem = elf_check_segments(&header, segments, size, &end);
    }
    if (problem != ELF_FINE)
        return elf_error(problem);
    if (level_is_kernel(path))
        return PROCESS_ELF_KL;
    uint32_t pages = 1;
    for (unsigned i = 0; i < header.segment_count; ++i)
        if (segments[i].type == ELF_LOAD && segments[i].memory_size)
            pages += (page_up(segments[i].address + segments[i].memory_size) -
                      (segments[i].address & ~0xFFFu)) / PAGE_SIZE;
    flags = session_flags(parent, path, flags);
    if (!pmm_user_available(pages + PROCESS_STACK_PAGES + 8, process_memory_floor(flags)))
        return PROCESS_NO_MEMORY;
    process_t *process = new_process(parent, path, args, flags, authorization);
    if (!process)
        return PROCESS_NO_MEMORY;
    place_elf(process, page_up(end));
    int32_t result = 0;
    for (unsigned i = 0; !result && i < header.segment_count; ++i)
        if (segments[i].type == ELF_LOAD && segments[i].memory_size)
            result = load_segment(process, path, &segments[i]);
    uint32_t stack = result ? 0 : elf_stack(process);
    if (!result && !stack)
        result = PROCESS_NO_MEMORY;
    /* A program stopped while it waited for the disk starts nothing. */
    if (!result && parent && parent->killed)
        result = PROCESS_READ_ERROR;
    if (result)
    {
        process_destroy(process);
        return result;
    }
    return start_process(process, parent, (uint32_t)header.entry, stack, true);
}

/* Each process has its own address space, so a SYB program loads at the address in its
   header. ELF programs are told apart by their
   content, not by the name of the file. */
static int32_t load_file(process_t *parent, const char *path, const char *args, uint32_t flags,
                         uint8_t authorization)
{
    bootscreen_program();
    char local_path[PROCESS_PATH_CAPACITY];
    char local_args[PROCESS_ARGS_CAPACITY];
    if (!copy_text(local_path, sizeof(local_path), path) ||
        !copy_text(local_args, sizeof(local_args), args))
        return PROCESS_INVALID;
    if (!(flags & PROCESS_DRIVER) && driver_file(local_path))
        return PROCESS_DRIVER_FILE;
    fat32_entry_t file;
    fat32_result_t result = file_stat(local_path, &file);
    if (result == FAT32_NOT_FOUND)
        return PROCESS_NOT_FOUND;
    if (result != FAT32_OK || file.directory)
        return PROCESS_READ_ERROR;
    uint32_t size = file.size;
    uint8_t image[24] = {0};
    uint32_t count = 0;
    if (file_read_range(local_path, 0, image, sizeof(image), &count) != FAT32_OK)
        return PROCESS_READ_ERROR;
    if (count >= 4 && elf_magic(image))
        return load_elf(parent, local_path, local_args, flags, authorization, size);
    if (flags & PROCESS_DRIVER)
        return PROCESS_INVALID;
    /* SYB4: the header of 64-bit programs; SYB1, SYB2 and SYB3 were 32-bit (i386) programs */
    if (size < 24 || image[0] != 'S' || image[1] != 'Y' || image[2] != 'B' ||
        image[3] < '1' || image[3] > '4' || u32(image + 4) != (uint32_t)(image[3] - '0') ||
        u32(image + 12) != size)
        return PROCESS_INVALID;
    if (image[3] != '4')
        return PROCESS_SYB_32BIT;
    if (size > APP_MAX_MEMORY)
        return PROCESS_TOO_LARGE;
    uint32_t header_size = 24;
    uint32_t memory_size = u32(image + 16);
    uint32_t entry_offset = u32(image + 8);
    uint32_t address = u32(image + 20);
    if (entry_offset < header_size || entry_offset >= size || memory_size < size ||
        memory_size > APP_MAX_MEMORY || address % PAGE_SIZE || address < USER_BASE ||
        address > PROCESS_WINDOW_LIMIT - APP_WINDOW_SIZE)
        return PROCESS_INVALID;
    bool kernel_level = level_is_kernel(local_path);
    flags = session_flags(parent, local_path, flags);
    if ((flags & PROCESS_GUI) && kernel_level)
        return PROCESS_NEEDS_TEXT;
    uint32_t pages = window_pages(kernel_level, memory_size);
    if (!pmm_user_available(pages + PROCESS_STACK_PAGES + 4, process_memory_floor(flags)))
        return PROCESS_NO_MEMORY;
    process_t *process = new_process(parent, local_path, local_args,
                                     flags | (kernel_level ? PROCESS_KERNEL_LEVEL : 0),
                                     authorization);
    if (!process)
        return PROCESS_NO_MEMORY;
    process->window_base = address;
    /* Ring 3 stacks grow down towards the guard above the program's data. */
    if (!kernel_level)
        process->image_end = page_up(address + memory_size);
    if (!map_window(process, pages, size))
    {
        process_destroy(process);
        return PROCESS_NO_MEMORY;
    }
    /* A program stopped while it waited for the disk starts nothing. */
    if (!read_image(process, local_path, size) || (parent && parent->killed))
    {
        process_destroy(process);
        return PROCESS_READ_ERROR;
    }
    return start_process(process, parent, address + entry_offset, address + APP_WINDOW_SIZE - 16, false);
}

/* The file system stays locked while the program is read, so its file cannot change halfway. */
static int32_t load(process_t *parent, const char *path, const char *args, uint32_t flags,
                    uint8_t authorization)
{
    fat32_lock();
    int32_t result = load_file(parent, path, args, flags, authorization);
    fat32_unlock();
    return result;
}

/* Drivers have no parent and run in the foreground's memory floor, like the shell. */
int32_t loader_start_driver(const char *path, const char *args)
{
    return load(0, path, args ? args : "", PROCESS_DRIVER | PROCESS_SYSTEM, TICKET_NONE);
}

bool loader_start_shell(const char *path)
{
    int32_t pid = load(0, path, "", PROCESS_SHELL | PROCESS_SYSTEM, TICKET_NONE);
    process_t *shell = pid > 0 ? process_find((uint32_t)pid) : 0;
    /* While the boot screen shows, the system shell starts the desktop, which asks for the
       login; in text mode the shell asks for it itself. */
    if (shell)
        (void)environment_set(&shell->environment, "LOADER", boot_loader());
    if (shell && bootscreen_showing())
        (void)environment_set(&shell->environment, "BOOT", "desktop");
    else if (shell && accounts_exist())
        shell->login_pending = true;
    if (pid < 0)
        loader_report(pid);
    return pid > 0;
}

/* Runs a command and waits for it, like the shell does; its exit status can be printed. */
bool loader_run(const char *path, const char *args, bool report_status)
{
    process_t *self = process_current;
    if (!self || !path)
        return false;
    if (!args)
        args = "";
    uint8_t required = privileged_command(path);
    bool shell = (self->flags & PROCESS_SHELL) != 0;
    uint8_t authorization =
        shell && required && self->command_ticket == required ? required : TICKET_NONE;
    if (shell)
        self->command_ticket = TICKET_NONE;
    if (ticket_required(required) && !authorization)
    {
        loader_report(PROCESS_DENIED);
        return false;
    }
    int32_t pid = load(self, path, args, self->flags & PROCESS_BACKGROUND, authorization);
    if (pid < 0)
    {
        loader_report(pid);
        return false;
    }
    self->foreground_child = (uint32_t)pid;
    int32_t code = 0;
    (void)process_wait(pid, &code);
    self->foreground_child = 0;
    if (report_status)
        print_status(code);
    return true;
}

/* Starts a program next to the caller; level, mount, reboot and halt need the shell prompt
   and are refused. */
int32_t loader_spawn(const char *path, const char *args, uint32_t flags)
{
    if (!process_current || !path)
        return PROCESS_INVALID;
    uint8_t required = privileged_command(path);
    if (ticket_required(required))
        return PROCESS_DENIED;
    return load(process_current, path, args ? args : "",
                PROCESS_BACKGROUND | (flags & SPAWN_DETACHED ? PROCESS_DETACHED : 0) |
                    (flags & SPAWN_NOTIFY && !(flags & SPAWN_DETACHED) ? PROCESS_NOTIFY : 0),
                TICKET_NONE);
}

int32_t app_kill(int32_t pid)
{
    return pid > 0 ? process_kill((uint32_t)pid) : PROCESS_NO_SUCH;
}

void app_memory_info(memory_info_t *info)
{
    info->total_kib = pmm_total_frames() * 4u;
    info->free_kib = pmm_available_frames() * 4u; /* the disk cache counts as free */
    info->processes = process_count();
}

void app_note_interactive_line(const char *line)
{
    process_t *self = process_current;
    if (!self || !(self->flags & PROCESS_SHELL))
        return;
    self->command_ticket = TICKET_NONE;
    if (!line)
        return;
    while (*line == ' ' || *line == '\t')
        ++line;
    for (unsigned id = 0; id < sizeof(privileged) / sizeof(privileged[0]); ++id)
    {
        const char *word = privileged[id].word;
        unsigned i = 0;
        while (word[i] && line[i] && upper(line[i]) == word[i])
            ++i;
        if (!word[i] && (!line[i] || line[i] == ' ' || line[i] == '\t'))
        {
            uint8_t ticket = privileged[id].ticket;
            /* user accounts get only the tickets to end their own programs and to stop */
            if (account_admin(self) || ticket == TICKET_KILL || ticket == TICKET_REBOOT ||
                ticket == TICKET_HALT)
                self->command_ticket = ticket;
            return;
        }
    }
}

bool app_level_change_authorized(void)
{
    return process_current && process_current->authorization == TICKET_LEVEL;
}

bool app_power_authorized(uint8_t ticket)
{
    return process_current && process_current->authorization == ticket;
}

bool app_mount_authorized(void)
{
    return process_current && process_current->authorization == TICKET_MOUNT;
}

bool app_disks_authorized(void)
{
    return process_current && (process_current->authorization == TICKET_DISKS ||
                                process_current->authorization == TICKET_MOUNT);
}

const char *app_current_cwd(void)
{
    return process_current ? process_current->cwd : "/";
}

bool app_set_cwd(const char *path)
{
    return process_current && path && path[0] == '/' &&
           copy_text(process_current->cwd, sizeof(process_current->cwd), path);
}

void app_context(app_context_t *context)
{
    context->memory_above_1mb_kib = memory_above_1mb_kib;
    context->lower_memory_kib = lower_memory_kib;
    context->has_memory_info = has_memory_info;
    (void)copy_text(context->command_line, sizeof(context->command_line),
                    process_current ? process_current->args : "");
}

void app_initialize(uint32_t memory_above, uint32_t lower_memory, bool memory_known)
{
    memory_above_1mb_kib = memory_above;
    lower_memory_kib = lower_memory;
    has_memory_info = memory_known;
}
