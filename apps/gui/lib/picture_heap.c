#include "gui.h"

/* The heap of the picture decoders (lib/picture.c, lib/webp.c, lib/inflate.c) in desktop
   programs. Those are SYB programs without a heap of their own (brk gives them nothing), so the
   decoders' copies in them call gui_heap_* instead of heap_* (the Makefile renames the calls
   with objcopy). Large blocks are shared memory of their own; small ones come one after another
   from arenas of shared memory, which go back when the last small block is freed. A decode
   frees all it took, so the arenas are gone again after each picture. */

#define LARGE_BLOCK (128u * 1024u)
#define LARGE_LIMIT 48u
#define ARENA_SIZE (1024u * 1024u)
#define ARENA_LIMIT 8u
#define HEADER 16u /* the size of a small block before its data, keeping 16-byte alignment */

static struct
{
    uint8_t *data;
    uint32_t id, size;
} large[LARGE_LIMIT];

static struct
{
    uint8_t *data;
    uint32_t id, used;
} arenas[ARENA_LIMIT];
static unsigned arena_count, small_live;

static void *large_alloc(uint32_t size)
{
    for (unsigned i = 0; i < LARGE_LIMIT; ++i)
        if (!large[i].data)
        {
            uintptr_t address = 0;
            int32_t id = app_api->shm_create(size, 0, &address);
            if (id < 0)
                return 0;
            large[i].data = (uint8_t *)address;
            large[i].id = (uint32_t)id;
            large[i].size = size;
            return large[i].data;
        }
    return 0;
}

static void *small_alloc(uint32_t size)
{
    uint32_t need = (HEADER + size + 15u) & ~15u;
    if (!arena_count || arenas[arena_count - 1].used + need > ARENA_SIZE)
    {
        if (arena_count >= ARENA_LIMIT)
            return 0;
        uintptr_t address = 0;
        int32_t id = app_api->shm_create(ARENA_SIZE, 0, &address);
        if (id < 0)
            return 0;
        arenas[arena_count].data = (uint8_t *)address;
        arenas[arena_count].id = (uint32_t)id;
        arenas[arena_count].used = 0;
        ++arena_count;
    }
    uint8_t *block = arenas[arena_count - 1].data + arenas[arena_count - 1].used;
    arenas[arena_count - 1].used += need;
    *(uint32_t *)(void *)block = size;
    ++small_live;
    return block + HEADER;
}

/* The size of a block, or 0 when it is none of these */
static uint32_t block_size(const uint8_t *data)
{
    for (unsigned i = 0; i < LARGE_LIMIT; ++i)
        if (large[i].data == data)
            return large[i].size;
    for (unsigned i = 0; i < arena_count; ++i)
        if (data >= arenas[i].data + HEADER && data < arenas[i].data + ARENA_SIZE)
            return *(const uint32_t *)(const void *)(data - HEADER);
    return 0;
}

void *gui_heap_alloc(uint32_t size)
{
    if (!size)
        size = 1;
    return size >= LARGE_BLOCK ? large_alloc(size) : small_alloc(size);
}

void gui_heap_free(void *block)
{
    uint8_t *data = block;
    if (!data)
        return;
    for (unsigned i = 0; i < LARGE_LIMIT; ++i)
        if (large[i].data == data)
        {
            (void)app_api->shm_unmap(large[i].id);
            large[i].data = 0;
            return;
        }
    if (small_live && --small_live == 0)
    {
        for (unsigned i = 0; i < arena_count; ++i)
            (void)app_api->shm_unmap(arenas[i].id);
        arena_count = 0;
    }
}

void *gui_heap_resize(void *block, uint32_t size)
{
    if (!block)
        return gui_heap_alloc(size);
    uint32_t old = block_size(block);
    uint8_t *grown = gui_heap_alloc(size);
    if (!grown)
        return 0;
    const uint8_t *from = block;
    for (uint32_t i = 0; i < old && i < size; ++i)
        grown[i] = from[i];
    gui_heap_free(block);
    return grown;
}

void gui_heap_shrink(void *block, uint32_t size)
{
    (void)block;
    (void)size; /* the memory goes back with the block */
}
