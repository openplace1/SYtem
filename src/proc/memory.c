#include "arch.h"
#include "console.h"
#include "fat32.h"
#include "gui_api.h"
#include "ipc.h"
#include "pmm.h"
#include "process.h"
#include "random.h"
#include "scheduler.h"
#include "kernel_app.h"
#include "session.h"
#include "timer.h"
#include "vmm.h"

/* Memory maps, process_fork with copy-on-write pages, and what happens when memory runs low.

   A process has up to PROCESS_MAPS maps in PROCESS_MAP_BASE .. PROCESS_MAP_LIMIT, each followed
   by an unmapped guard page. Pages of an anonymous map come zeroed on first touch, like the
   heap. A file map is a private copy: its pages are read when the map is made, so a page
   fault never waits for a disk, and writes stay in memory (no write-back to the file).

   process_fork gives the child the parent's address space with every frame shared: pages
   that were writable become read-only with PAGE_COW in both, and pmm counts the owners of
   each frame. The first write to such a page, by the program or by the kernel for a system
   call buffer (process_user_range), copies it, or takes it back writable when no one else
   owns the frame any more. Freeing (exit, brk, munmap) drops one owner. */

#define LOW_MEMORY_EVERY_MS 10000u

extern uint32_t page_faults_total;

static uint32_t page_up(uint32_t address)
{
    return (address + PAGE_SIZE - 1u) & ~(PAGE_SIZE - 1u);
}

static void zero_frame(uint32_t frame)
{
    uint64_t *words = phys_to_virt(frame);
    for (unsigned i = 0; i < PAGE_SIZE / 8u; ++i)
        words[i] = 0;
}

static void copy_frame(uint32_t to, uint32_t from)
{
    const uint64_t *source = phys_to_virt(from);
    uint64_t *target = phys_to_virt(to);
    for (unsigned i = 0; i < PAGE_SIZE / 8u; ++i)
        target[i] = source[i];
}

/* ---- Low memory ---- */

static uint32_t told_at;

/* pmm calls this when a program could not get memory even after the disk cache gave back
   what it held. Only a real shortage is told (less than 1/16 of RAM or 4 MiB free), at most
   every 10 s: to the console, and to the compositor, which shows a notice. */
static void low_memory(uint32_t free_frames)
{
    uint32_t total = pmm_total_frames();
    if (free_frames > total / 16u && free_frames > 1024u)
        return;
    uint32_t now = timer_milliseconds();
    if (told_at && now - told_at < LOW_MEMORY_EVERY_MS)
        return;
    told_at = now ? now : 1u;
    console_print("Memory is low: ");
    console_print_u32(free_frames * 4u);
    console_print(" KiB free.\n");
    process_t *compositor = session_compositor();
    if (compositor)
    {
        kernel_memory_t message = {.type = KERNEL_MSG_MEMORY, .free_kib = free_frames * 4u, .total_kib = total * 4u};
        (void)ipc_post(compositor, &message, sizeof(message));
    }
}

void process_memory_init(void)
{
    pmm_set_low_memory(low_memory);
}

/* ---- Maps ---- */

static process_map_t *map_of(process_t *process, uint32_t address)
{
    for (unsigned i = 0; i < PROCESS_MAPS; ++i)
    {
        process_map_t *map = &process->maps[i];
        if (map->start && address >= map->start && address - map->start < map->pages * PAGE_SIZE)
            return map;
    }
    return 0;
}

bool process_map_covers(const process_t *process, uint32_t address, uint32_t size)
{
    if (!size)
        return false;
    for (uint32_t page = address & ~0xFFFu; page - (address & ~0xFFFu) < size + (address & 0xFFFu);
         page += PAGE_SIZE)
        if (!map_of((process_t *)process, page))
            return false;
    return true;
}

static uint32_t map_rights(const process_t *process, uint32_t flags)
{
    return PAGE_NOEXEC | process_page_user(process) | (flags & MMAP_WRITE ? PAGE_WRITE : 0u);
}

bool process_map_page(process_t *process, uint32_t page, bool write)
{
    process_map_t *map = map_of(process, page);
    if (!map || (write && !(map->flags & MMAP_WRITE)))
        return false;
    uint32_t frame = pmm_alloc_user(process_memory_floor(process->flags));
    if (!frame)
        return false;
    zero_frame(frame);
    if (!vmm_map(process->directory, page, frame, map_rights(process, map->flags)))
    {
        pmm_free(frame);
        return false;
    }
    ++process->user_pages;
    ++process->page_faults;
    ++page_faults_total;
    return true;
}

bool process_copy_on_write(process_t *process, uint32_t page)
{
    uint32_t entry = vmm_lookup(process->directory, page);
    if (!(entry & PAGE_PRESENT) || !(entry & PAGE_COW))
        return false;
    uint32_t frame = entry & ~0xFFFu;
    uint32_t rights = (entry & 0xFFFu & ~(PAGE_COW | PAGE_PRESENT)) | PAGE_WRITE;
    if (pmm_sharers(frame))
    {
        uint32_t copy = pmm_alloc_user(process_memory_floor(process->flags));
        if (!copy)
            return false;
        copy_frame(copy, frame);
        if (!vmm_map(process->directory, page, copy, rights))
        {
            pmm_free(copy);
            return false;
        }
        pmm_free(frame); /* one owner less; the others keep it */
    }
    else if (!vmm_map(process->directory, page, frame, rights))
        return false;
    ++process->page_faults;
    ++page_faults_total;
    return true;
}

/* Room for pages pages at or above from in the map area: the first gap that also leaves a
   guard page after the map before the next one. */
static uint32_t find_room(const process_t *process, uint32_t from, uint32_t pages)
{
    uint32_t size = pages * PAGE_SIZE;
    uint32_t address = from;
    for (bool moved = true; moved;)
    {
        moved = false;
        if (address < PROCESS_MAP_BASE || address > PROCESS_MAP_LIMIT || size > PROCESS_MAP_LIMIT - address)
            return 0;
        for (unsigned i = 0; i < PROCESS_MAPS; ++i)
        {
            const process_map_t *map = &process->maps[i];
            uint32_t end = map->start + (map->pages + 1u) * PAGE_SIZE;
            if (map->start && address < end && map->start < address + size + PAGE_SIZE)
            {
                address = end;
                moved = true;
            }
        }
    }
    return address;
}

static process_map_t *free_map(process_t *process)
{
    for (unsigned i = 0; i < PROCESS_MAPS; ++i)
        if (!process->maps[i].start)
            return &process->maps[i];
    return 0;
}

static void unmap_pages(process_t *process, uint32_t start, uint32_t pages)
{
    for (uint32_t i = 0; i < pages; ++i)
    {
        uint32_t page = start + i * PAGE_SIZE;
        if (vmm_lookup(process->directory, page) & PAGE_PRESENT)
        {
            vmm_unmap(process->directory, page);
            --process->user_pages;
        }
    }
    vmm_prune(process->directory, start, start + pages * PAGE_SIZE);
}

/* Reads the file from offset into the map's pages; pages past the end of the file stay to
   come zeroed on demand. */
static bool fill_from_file(process_t *process, const process_map_t *map, const char *path, uint32_t offset)
{
    fat32_entry_t file;
    if (fat32_stat(path, &file) != FAT32_OK || file.directory || offset > file.size)
        return false;
    uint32_t left = file.size - offset;
    uint32_t pages = page_up(left) / PAGE_SIZE;
    if (pages > map->pages)
        pages = map->pages;
    uint32_t keep = process_memory_floor(process->flags);
    if (!pmm_user_available(pages, keep))
        return false;
    for (uint32_t i = 0; i < pages; ++i)
    {
        uint32_t frame = pmm_alloc_user(keep);
        if (!frame)
            return false;
        zero_frame(frame);
        uint32_t part = left - i * PAGE_SIZE < PAGE_SIZE ? left - i * PAGE_SIZE : PAGE_SIZE;
        uint32_t count = 0;
        if (fat32_read_range(path, offset + i * PAGE_SIZE, phys_to_virt(frame), part, &count) != FAT32_OK ||
            count != part ||
            !vmm_map(process->directory, map->start + i * PAGE_SIZE, frame, map_rights(process, map->flags)))
        {
            pmm_free(frame);
            return false;
        }
        ++process->user_pages;
    }
    return true;
}

uintptr_t process_mmap(uint32_t address, uint32_t size, uint32_t flags, const char *path, uint32_t offset)
{
    process_t *process = process_current;
    if (!process || (process->flags & PROCESS_KERNEL_LEVEL) || !size || size > PROCESS_MAP_LIMIT - PROCESS_MAP_BASE ||
        (flags & ~(MMAP_WRITE | MMAP_FIXED)) || (offset & 0xFFFu))
        return 0;
    uint32_t pages = page_up(size) / PAGE_SIZE;
    process_map_t *map = free_map(process);
    if (!map)
        return 0;
    if (!process->map_base)
    {
        uint32_t shift = 0;
        if (process->aslr)
            random_fill(&shift, sizeof(shift));
        process->map_base = PROCESS_MAP_BASE + shift % 4096u * PAGE_SIZE;
    }
    uint32_t start;
    if (flags & MMAP_FIXED)
    {
        if ((address & 0xFFFu) || find_room(process, address, pages) != address)
            return 0;
        start = address;
    }
    else if (!(start = find_room(process, process->map_base, pages)) &&
             !(start = find_room(process, PROCESS_MAP_BASE, pages)))
        return 0;
    *map = (process_map_t){.start = start, .pages = pages, .flags = flags & MMAP_WRITE};
    if (path && !fill_from_file(process, map, path, offset))
    {
        unmap_pages(process, start, pages);
        *map = (process_map_t){0};
        return 0;
    }
    return start;
}

int32_t process_munmap(uint32_t address, uint32_t size)
{
    process_t *process = process_current;
    if (!process || (address & 0xFFFu) || !size || !process_map_covers(process, address, size))
        return PROCESS_INVALID;
    uint32_t end = address + page_up(size);
    /* a hole in the middle of a map needs a free slot for the part after it */
    for (unsigned i = 0; i < PROCESS_MAPS; ++i)
    {
        const process_map_t *map = &process->maps[i];
        if (map->start && address > map->start && end < map->start + map->pages * PAGE_SIZE && !free_map(process))
            return PROCESS_NO_MEMORY;
    }
    for (unsigned i = 0; i < PROCESS_MAPS; ++i)
    {
        process_map_t *map = &process->maps[i];
        uint32_t map_end = map->start + map->pages * PAGE_SIZE;
        if (!map->start || map_end <= address || map->start >= end)
            continue;
        uint32_t cut_start = address > map->start ? address : map->start;
        uint32_t cut_end = end < map_end ? end : map_end;
        unmap_pages(process, cut_start, (cut_end - cut_start) / PAGE_SIZE);
        if (cut_start == map->start && cut_end == map_end)
            *map = (process_map_t){0};
        else if (cut_start == map->start)
            *map = (process_map_t){.start = cut_end, .pages = (map_end - cut_end) / PAGE_SIZE, .flags = map->flags};
        else if (cut_end == map_end)
            map->pages = (cut_start - map->start) / PAGE_SIZE;
        else
        {
            /* a hole in the middle: the part after it becomes a map of its own */
            process_map_t *rest = free_map(process);
            *rest = (process_map_t){.start = cut_end, .pages = (map_end - cut_end) / PAGE_SIZE, .flags = map->flags};
            map->pages = (cut_start - map->start) / PAGE_SIZE;
        }
    }
    return 0;
}

/* ---- Fork ---- */

int32_t process_fork(const trap_frame_t *frame)
{
    process_t *parent = process_current;
    if (!parent || (parent->flags & (PROCESS_KERNEL_LEVEL | PROCESS_DRIVER | PROCESS_GUI_CORE | PROCESS_SHELL)) ||
        parent->shm_count || parent->shm_pages || parent->driver)
        return PROCESS_NO_FORK;
    /* a kernel stack, page tables for the copy and a few pages of copies right away */
    if (!pmm_user_available(PROCESS_STACK_PAGES + vmm_table_frames(parent->directory) + 8u,
                            process_memory_floor(parent->flags | PROCESS_BACKGROUND)))
        return PROCESS_NO_MEMORY;
    process_t *child = loader_fork_process(parent);
    if (!child)
        return PROCESS_NO_MEMORY;
    if (!vmm_fork(parent->directory, child->directory))
    {
        process_destroy(child);
        return PROCESS_NO_MEMORY;
    }
    child->user_pages = parent->user_pages;
    child->window_base = parent->window_base;
    child->image_end = parent->image_end;
    child->stack_low = parent->stack_low;
    child->stack_top = parent->stack_top;
    child->heap_start = parent->heap_start;
    child->heap_end = parent->heap_end;
    child->heap_limit = parent->heap_limit;
    child->aslr = parent->aslr;
    child->map_base = parent->map_base;
    for (unsigned i = 0; i < PROCESS_MAPS; ++i)
        child->maps[i] = parent->maps[i];
    /* the processor's x87 and SSE state is the parent's in this call */
    __asm__ volatile("fxsave64 (%0)" : : "r"(process_fpu(child)) : "memory");
    return loader_start_fork(child, parent, frame);
}
