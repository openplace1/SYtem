#include "shm.h"
#include "heap.h"
#include "igd.h"
#include "pmm.h"
#include "vmm.h"

typedef struct shm_object
{
    struct shm_object *next;
    uint32_t id;
    uint32_t owner;
    uint32_t peer;
    uint32_t pages;
    uint32_t users;       /* mappings */
    uint32_t list_pages;  /* frames of the frame list itself; 0 when it came from the heap */
    uint32_t *frames;
} shm_object_t;

typedef struct shm_mapping
{
    struct shm_mapping *next; /* sorted by address */
    shm_object_t *object;
    uint32_t address;
} shm_mapping_t;

static shm_object_t *objects;
static uint32_t next_id;

static shm_object_t *find(uint32_t id)
{
    for (shm_object_t *object = objects; object; object = object->next)
        if (object->id == id)
            return object;
    return 0;
}

static void free_object(shm_object_t *object)
{
    igd_shm_gone(object->id); /* the GPU stops seeing its pages first */
    for (shm_object_t **link = &objects; *link; link = &(*link)->next)
        if (*link == object)
        {
            *link = object->next;
            break;
        }
    for (uint32_t page = 0; page < object->pages; ++page)
        if (object->frames[page])
            pmm_free(object->frames[page]);
    if (object->list_pages)
        pmm_free_run((uint32_t)(uintptr_t)object->frames - PHYSMAP_BASE, object->list_pages);
    else
        kfree(object->frames);
    kfree(object);
}

/* The first gap that holds the pages and a guard page. */
static uint32_t find_space(const process_t *process, uint32_t pages)
{
    uint32_t size = (pages + 1) * PAGE_SIZE;
    uint32_t address = SHM_BASE;
    for (const shm_mapping_t *mapping = process->shm_mappings; mapping; mapping = mapping->next)
    {
        if (address + size <= mapping->address)
            break;
        uint32_t end = mapping->address + (mapping->object->pages + 1) * PAGE_SIZE;
        if (end > address)
            address = end;
    }
    return address + size <= SHM_LIMIT ? address : 0;
}

static bool map_into(process_t *process, shm_object_t *object, uint32_t *address)
{
    if (process->shm_count >= SHM_MAPPING_LIMIT)
        return false;
    uint32_t base = find_space(process, object->pages);
    shm_mapping_t *mapping = base ? kmalloc(sizeof(shm_mapping_t)) : 0;
    if (!mapping)
        return false;
    uint32_t flags = PAGE_USER | PAGE_SHARED;
    if (object->peer != SHM_PUBLIC || object->owner == process->pid)
        flags |= PAGE_WRITE;
    for (uint32_t page = 0; page < object->pages; ++page)
        if (!vmm_map(process->directory, base + page * PAGE_SIZE, object->frames[page], flags))
        {
            while (page--)
                vmm_unmap(process->directory, base + page * PAGE_SIZE);
            kfree(mapping);
            return false;
        }
    mapping->object = object;
    mapping->address = base;
    shm_mapping_t **link = &process->shm_mappings;
    while (*link && (*link)->address < base)
        link = &(*link)->next;
    mapping->next = *link;
    *link = mapping;
    ++process->shm_count;
    ++object->users;
    if (object->owner == process->pid)
        process->shm_pages += object->pages;
    *address = base;
    return true;
}

/* While the process exits its page tables go away anyway, so they are left alone then. */
static void unmap_from(process_t *process, shm_mapping_t **link, bool unmap_pages)
{
    shm_mapping_t *mapping = *link;
    shm_object_t *object = mapping->object;
    *link = mapping->next;
    --process->shm_count;
    if (unmap_pages)
        for (uint32_t page = 0; page < object->pages; ++page)
            vmm_unmap(process->directory, mapping->address + page * PAGE_SIZE);
    if (object->owner == process->pid)
        process->shm_pages -= object->pages;
    kfree(mapping);
    if (!--object->users)
        free_object(object);
}

int32_t shm_create(uint32_t size, uint32_t peer, uint32_t *address)
{
    process_t *self = process_current;
    if (!size || size > SHM_MAX_SIZE)
        return PROCESS_INVALID;
    if (peer == SHM_PUBLIC && !(self->flags & (PROCESS_GUI_CORE | PROCESS_SYSTEM)))
        return PROCESS_DENIED;
    uint32_t pages = (size + PAGE_SIZE - 1) / PAGE_SIZE;
    uint32_t keep = process_memory_floor(self->flags);
    uint32_t list_bytes = pages * (uint32_t)sizeof(uint32_t);
    uint32_t list_pages = list_bytes > HEAP_MAX_OBJECT ? (list_bytes + PAGE_SIZE - 1) / PAGE_SIZE : 0;
    if (!pmm_user_available(pages + list_pages + 4, keep))
        return PROCESS_NO_MEMORY;
    shm_object_t *object = kmalloc(sizeof(shm_object_t));
    if (!object)
        return PROCESS_NO_MEMORY;
    if (list_pages)
    {
        uint32_t run = pmm_alloc_run(list_pages);
        object->frames = run ? phys_to_virt(run) : 0;
    }
    else
        object->frames = kmalloc(list_bytes);
    if (!object->frames)
    {
        kfree(object);
        return PROCESS_NO_MEMORY;
    }
    for (uint32_t page = 0; page < pages; ++page)
        object->frames[page] = 0;
    do
        ++next_id;
    while (!next_id || find(next_id));
    object->id = next_id;
    object->owner = self->pid;
    object->peer = peer;
    object->pages = pages;
    object->users = 0;
    object->list_pages = list_pages;
    object->next = objects;
    objects = object;
    for (uint32_t page = 0; page < pages; ++page)
    {
        uint32_t frame = pmm_alloc_user(keep);
        if (!frame)
        {
            free_object(object);
            return PROCESS_NO_MEMORY;
        }
        uint32_t *words = phys_to_virt(frame);
        for (unsigned i = 0; i < PAGE_SIZE / 4u; ++i)
            words[i] = 0;
        object->frames[page] = frame;
    }
    if (!map_into(self, object, address))
    {
        free_object(object);
        return PROCESS_NO_MEMORY;
    }
    return (int32_t)object->id;
}

int32_t shm_map(uint32_t id, uint32_t *address, uint32_t *size)
{
    process_t *self = process_current;
    shm_object_t *object = find(id);
    if (!object)
        return PROCESS_NO_SUCH;
    if (object->owner != self->pid && object->peer != self->pid && object->peer != SHM_PUBLIC)
        return PROCESS_DENIED;
    *size = object->pages * PAGE_SIZE;
    for (const shm_mapping_t *mapping = self->shm_mappings; mapping; mapping = mapping->next)
        if (mapping->object == object)
        {
            *address = mapping->address;
            return (int32_t)id;
        }
    return map_into(self, object, address) ? (int32_t)id : PROCESS_NO_MEMORY;
}

int32_t shm_unmap(uint32_t id)
{
    process_t *self = process_current;
    for (shm_mapping_t **link = &self->shm_mappings; *link; link = &(*link)->next)
        if ((*link)->object->id == id)
        {
            unmap_from(self, link, true);
            return 0;
        }
    return PROCESS_NO_SUCH;
}

uint32_t shm_address(uint32_t id, uint32_t *size)
{
    for (const shm_mapping_t *mapping = process_current->shm_mappings; mapping;
         mapping = mapping->next)
        if (mapping->object->id == id)
        {
            *size = mapping->object->pages * PAGE_SIZE;
            return mapping->address;
        }
    return 0;
}

bool shm_covers(const process_t *process, uint32_t address, uint32_t size)
{
    for (const shm_mapping_t *mapping = process->shm_mappings; mapping; mapping = mapping->next)
    {
        if (mapping->object->peer == SHM_PUBLIC && mapping->object->owner != process->pid)
            continue; /* read only */
        uint32_t length = mapping->object->pages * PAGE_SIZE;
        if (address >= mapping->address && address - mapping->address <= length &&
            size <= length - (address - mapping->address))
            return true;
    }
    return false;
}

void shm_release(process_t *process)
{
    while (process->shm_mappings)
        unmap_from(process, &process->shm_mappings, false);
}

bool shm_gpu_frames(void *who, uint32_t id, bool write, const uint32_t **frames, uint32_t *pages)
{
    const process_t *process = who;
    for (const shm_mapping_t *mapping = process->shm_mappings; mapping; mapping = mapping->next)
        if (mapping->object->id == id)
        {
            const shm_object_t *object = mapping->object;
            if (write && object->peer == SHM_PUBLIC && object->owner != process->pid)
                return false;
            *frames = object->frames;
            *pages = object->pages;
            return true;
        }
    return false;
}
