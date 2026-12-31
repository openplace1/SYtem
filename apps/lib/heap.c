#include "heap.h"
#include "runtime.h"

/* Each block starts and ends with its size, the lowest bit set while it is used, so a block
   that is freed merges with free neighbours. Free blocks wait in lists by the power of two of
   their size; the links of the list are where the data would be. A used word of 0 stands
   before the first block and after the last one. Blocks start 4 bytes before a 16-byte
   boundary and their sizes are multiples of 16, so the data of every block is 16-byte aligned,
   as x86-64 code expects of allocated memory. */

#define USED 1u
#define WORD 4u
#define ALIGN 16u
#define MINIMUM 32u /* the size word, two links of 8 bytes, the closing size word */
#define CLASSES 27u
#define GROW_STEP (256u * 1024u)
#define LIMIT 0x7FFFFFF0u
/* The heap does not grow into the last of the free memory of the system: pages come when they
   are first touched, and a program that touches one when none is left is stopped. Without
   this room, an allocation fails instead, which the program can handle. */
#define RESERVE_KIB 4096u

typedef struct free_link
{
    struct free_link *next;
    struct free_link *previous;
} free_link_t;

static uint8_t *start;
static uint8_t *end; /* the last word: the closing used 0 */
static free_link_t *lists[CLASSES];

static uint32_t *word(uint8_t *at)
{
    return (uint32_t *)(void *)at;
}

static uint32_t size_of(uint8_t *block)
{
    return *word(block) & ~USED;
}

static free_link_t *link_of(uint8_t *block)
{
    return (free_link_t *)(void *)(block + WORD);
}

static uint8_t *block_of(free_link_t *entry)
{
    return (uint8_t *)entry - WORD;
}

static void mark(uint8_t *block, uint32_t size, uint32_t used)
{
    *word(block) = size | used;
    *word(block + size - WORD) = size | used;
}

static unsigned class_of(uint32_t size)
{
    unsigned class = 0;
    while (size > MINIMUM && class + 1 < CLASSES)
    {
        size >>= 1;
        ++class;
    }
    return class;
}

static void link(uint8_t *block)
{
    free_link_t *entry = link_of(block);
    unsigned class = class_of(size_of(block));
    entry->previous = 0;
    entry->next = lists[class];
    if (entry->next)
        entry->next->previous = entry;
    lists[class] = entry;
}

static void unlink(uint8_t *block)
{
    free_link_t *entry = link_of(block);
    if (entry->previous)
        entry->previous->next = entry->next;
    else
        lists[class_of(size_of(block))] = entry->next;
    if (entry->next)
        entry->next->previous = entry->previous;
}

/* Joins a free block that is not in a list with its free neighbours and lists the result. */
static void release(uint8_t *block)
{
    uint32_t size = size_of(block);
    uint8_t *next = block + size;
    if (!(*word(next) & USED))
    {
        unlink(next);
        size += size_of(next);
    }
    uint32_t before = *word(block - WORD);
    if (!(before & USED))
    {
        block -= before;
        unlink(block);
        size += before;
    }
    mark(block, size, 0);
    link(block);
}

static bool begin(void)
{
    /* the opening word 8 bytes past a 16-byte boundary, so the first block starts at 12 */
    uint32_t base = ((app_api->brk(0) + 7u) & ~(ALIGN - 1u)) + 8u;
    uint32_t top = base + 2u * WORD;
    if (app_api->brk(top) != top)
        return false;
    start = (uint8_t *)(uintptr_t)base;
    *word(start) = USED;
    end = start + WORD;
    *word(end) = USED;
    return true;
}

static bool memory_left(uint32_t bytes)
{
    memory_info_t info;
    app_api->memory_info(&info);
    uint32_t kib = (bytes >> 10) + 1u;
    return info.free_kib > RESERVE_KIB && info.free_kib - RESERVE_KIB >= kib;
}

/* Adds at least size bytes after the last block. */
static bool grow(uint32_t size)
{
    uint32_t step = size < GROW_STEP ? GROW_STEP : (size + 4095u) & ~4095u;
    uint32_t top = (uint32_t)(uintptr_t)end + WORD;
    if (!memory_left(step))
    {
        step = (size + 4095u) & ~4095u;
        if (!memory_left(step))
            return false;
    }
    if (step > LIMIT - top || app_api->brk(top + step) != top + step)
    {
        step = size < MINIMUM ? MINIMUM : size;
        if (step > LIMIT - top || app_api->brk(top + step) != top + step)
            return false;
    }
    uint8_t *block = end;
    end += step;
    *word(end) = USED;
    mark(block, step, 0);
    release(block);
    return true;
}

/* Uses size bytes at the start of a free block that is not in a list; the rest goes back. */
static void *take(uint8_t *block, uint32_t size)
{
    uint32_t whole = size_of(block);
    if (whole - size >= MINIMUM)
    {
        mark(block, size, USED);
        mark(block + size, whole - size, 0);
        link(block + size);
    }
    else
        mark(block, whole, USED);
    return block + WORD;
}

static uint32_t block_size(uint32_t size)
{
    if (size > LIMIT - 2u * WORD - ALIGN)
        return 0;
    size = (size + 2u * WORD + ALIGN - 1u) & ~(ALIGN - 1u);
    return size < MINIMUM ? MINIMUM : size;
}

void *heap_alloc(uint32_t size)
{
    uint32_t needed = block_size(size);
    if (!needed || (!start && !begin()))
        return 0;
    for (unsigned round = 0; round < 2; ++round)
    {
        /* A few blocks of its own class, which may be too small; then any block of a bigger
           class fits. A long list of small free blocks left by a program that frees many
           would otherwise be walked at every allocation. */
        unsigned first = class_of(needed), tries = 0;
        for (unsigned class = first; class < CLASSES; ++class)
            for (free_link_t *entry = lists[class]; entry; entry = entry->next)
            {
                if (size_of(block_of(entry)) >= needed)
                {
                    uint8_t *block = block_of(entry);
                    unlink(block);
                    return take(block, needed);
                }
                if (class == first && ++tries >= 8)
                    break;
            }
        /* Before the heap grows, the whole list: that happens once per new piece of heap */
        for (free_link_t *entry = lists[first]; entry; entry = entry->next)
            if (size_of(block_of(entry)) >= needed)
            {
                uint8_t *block = block_of(entry);
                unlink(block);
                return take(block, needed);
            }
        if (!round && !grow(needed))
            return 0;
    }
    return 0;
}

void heap_shrink(void *pointer, uint32_t size)
{
    uint32_t needed = block_size(size);
    if (!pointer || !needed)
        return;
    uint8_t *block = (uint8_t *)pointer - WORD;
    uint32_t have = size_of(block);
    if (needed > have || have - needed < MINIMUM)
        return;
    mark(block, needed, USED);
    mark(block + needed, have - needed, 0);
    release(block + needed);
}

void heap_free(void *pointer)
{
    if (!pointer)
        return;
    uint8_t *block = (uint8_t *)pointer - WORD;
    mark(block, size_of(block), 0);
    release(block);
}

/* Free blocks from this size on give their whole pages back in heap_give_back */
#define GIVE_BACK_AT (64u * 1024u)

void heap_give_back(void)
{
    if (!start)
        return;
    /* A free end goes back with brk, all but a piece of GROW_STEP */
    uint32_t last = *word(end - WORD);
    if (!(last & USED) && last >= 2u * GROW_STEP)
    {
        uint8_t *block = end - last;
        uint32_t top = (uint32_t)(uintptr_t)(block + GROW_STEP) + WORD;
        if (app_api->brk(top) == top)
        {
            unlink(block);
            mark(block, GROW_STEP, 0);
            link(block);
            end = block + GROW_STEP;
            *word(end) = USED;
        }
    }
    /* Big free blocks in the middle keep their size words and links, the pages between go
       back and come as zeros when touched again. An older kernel has no such call. */
    if (app_api->version < 21 || !app_api->discard)
        return;
    for (unsigned class = class_of(GIVE_BACK_AT); class < CLASSES; ++class)
        for (free_link_t *entry = lists[class]; entry; entry = entry->next)
        {
            uint8_t *block = block_of(entry);
            uint32_t size = size_of(block);
            if (size >= GIVE_BACK_AT)
                app_api->discard((uintptr_t)(entry + 1), size - WORD - (uint32_t)sizeof(*entry) - WORD);
        }
}

void *heap_resize(void *pointer, uint32_t size)
{
    if (!pointer)
        return heap_alloc(size);
    uint32_t needed = block_size(size);
    if (!needed)
        return 0;
    uint8_t *block = (uint8_t *)pointer - WORD;
    uint32_t have = size_of(block);
    if (needed <= have)
        return pointer;
    /* The free block after it, or new memory at the end, may be enough to grow in place. */
    uint8_t *next = block + have;
    if (next == end && grow(needed - have))
        next = block + have;
    if (!(*word(next) & USED) && have + size_of(next) >= needed)
    {
        unlink(next);
        mark(block, have + size_of(next), 0);
        return take(block, needed);
    }
    uint8_t *moved = heap_alloc(size);
    if (!moved)
        return 0;
    const uint8_t *from = pointer;
    for (uint32_t i = 0; i < have - 2u * WORD; ++i)
        moved[i] = from[i];
    heap_free(pointer);
    return moved;
}
