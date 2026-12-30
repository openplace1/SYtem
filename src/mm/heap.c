#include "heap.h"
#include "console.h"
#include "pmm.h"
#include "vmm.h"
#include <stdbool.h>

#define CLASS_COUNT 8u
#define SLAB_LARGEST 2048u /* 16 << (CLASS_COUNT - 1) */
#define SLAB_MAGIC 0x534C4142u
#define LARGE_MAGIC 0x4C415247u

/* A large object: this header at the start of its own run of pages, then the object */
typedef struct
{
    uint32_t magic;
    uint32_t pages;
    uint64_t reserved; /* keeps the object 16-byte aligned */
} large_t;
_Static_assert(sizeof(large_t) == 16, "large objects stay 16-byte aligned");

/* Each slab is one page: this header, then objects of a single size class. */
typedef struct slab
{
    uint32_t magic;
    struct slab *next;
    uint32_t size;
    uint32_t used;
    uint32_t capacity;
    void *free_list;
} slab_t;

static slab_t *classes[CLASS_COUNT];

static unsigned class_of(uint32_t size)
{
    unsigned index = 0;
    uint32_t class_size = 16;
    while (class_size < size)
    {
        class_size <<= 1;
        ++index;
    }
    return index;
}

static slab_t *new_slab(unsigned index)
{
    uint32_t frame = pmm_alloc();
    if (!frame)
        return 0;
    slab_t *slab = phys_to_virt(frame);
    uint32_t size = 16u << index;
    uint32_t start = (sizeof(slab_t) + size - 1) / size * size;
    *slab = (slab_t){.magic = SLAB_MAGIC, .next = classes[index], .size = size};
    for (uint32_t offset = start; offset + size <= PAGE_SIZE; offset += size)
    {
        void **object = (void **)((uint8_t *)slab + offset);
        *object = slab->free_list;
        slab->free_list = object;
        ++slab->capacity;
    }
    classes[index] = slab;
    return slab;
}

static void *large_alloc(uint32_t size)
{
    unsigned pages = (sizeof(large_t) + size + PAGE_SIZE - 1) / PAGE_SIZE;
    uint32_t frame = pmm_alloc_run(pages);
    if (!frame)
        return 0;
    large_t *large = phys_to_virt(frame);
    *large = (large_t){.magic = LARGE_MAGIC, .pages = pages};
    uint8_t *bytes = (uint8_t *)(large + 1);
    for (uint32_t i = 0; i < size; ++i)
        bytes[i] = 0;
    return bytes;
}

void *kmalloc(uint32_t size)
{
    if (!size || size > HEAP_MAX_OBJECT)
        return 0;
    if (size > SLAB_LARGEST)
        return large_alloc(size);
    unsigned index = class_of(size);
    slab_t *slab = classes[index];
    while (slab && !slab->free_list)
        slab = slab->next;
    if (!slab && !(slab = new_slab(index)))
        return 0;
    void **object = slab->free_list;
    slab->free_list = *object;
    ++slab->used;
    uint8_t *bytes = (uint8_t *)object;
    for (uint32_t i = 0; i < slab->size; ++i)
        bytes[i] = 0;
    return object;
}

void kfree(void *object)
{
    if (!object)
        return;
    slab_t *slab = (slab_t *)((uintptr_t)object & ~(uintptr_t)(PAGE_SIZE - 1));
    large_t *large = (large_t *)slab;
    if (large->magic == LARGE_MAGIC && object == (void *)(large + 1))
    {
        unsigned pages = large->pages;
        large->magic = 0;
        pmm_free_run((uint32_t)(uintptr_t)large - PHYSMAP_BASE, pages);
        return;
    }
    if (slab->magic != SLAB_MAGIC || !slab->used)
    {
        console_print("Memory error: invalid kernel object release.\n");
        return;
    }
    *(void **)object = slab->free_list;
    slab->free_list = object;
    if (--slab->used)
        return;
    /* An empty slab goes back to the frame allocator so exited processes leave nothing behind. */
    unsigned index = class_of(slab->size);
    slab_t **link = &classes[index];
    while (*link && *link != slab)
        link = &(*link)->next;
    if (*link)
        *link = slab->next;
    slab->magic = 0;
    pmm_free((uint32_t)(uintptr_t)slab - PHYSMAP_BASE);
}
