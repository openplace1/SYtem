#include "pmm.h"
#include "console.h"
#include "vmm.h"

#define MAX_FRAMES (PHYSMAP_LIMIT / PAGE_SIZE)

/* One bit per frame below PHYSMAP_LIMIT; a set bit marks a free frame. */
static uint32_t bitmap[MAX_FRAMES / 32];
static uint32_t frame_limit;
static uint32_t free_count;
static uint32_t total_count;
static uint32_t hint;
/* Owners of each frame besides the first (copy-on-write sharing) */
static uint8_t sharers[MAX_FRAMES];
static uint32_t (*reclaim_hook)(uint32_t frames);
static void (*low_memory_hook)(uint32_t free_frames);
static bool reclaiming;
static uint32_t (*reclaimable_hook)(void);

void pmm_set_reclaimable(uint32_t (*reclaimable)(void))
{
    reclaimable_hook = reclaimable;
}

uint32_t pmm_available_frames(void)
{
    return free_count + (reclaimable_hook ? reclaimable_hook() : 0u);
}
static bool is_free(uint32_t frame);

void pmm_set_reclaim(uint32_t (*reclaim)(uint32_t frames))
{
    reclaim_hook = reclaim;
}

void pmm_set_low_memory(void (*low_memory)(uint32_t free_frames))
{
    low_memory_hook = low_memory;
}

/* Asks the reclaim hook for frames so that more than keep + wanted are free; true if so. */
static bool make_room(uint32_t wanted, uint32_t keep)
{
    if (free_count >= wanted && free_count - wanted >= keep)
        return true;
    if (!reclaim_hook || reclaiming)
        return false;
    reclaiming = true;
    uint32_t short_by = keep + wanted - free_count;
    (void)reclaim_hook(short_by + 16u);
    reclaiming = false;
    return free_count >= wanted && free_count - wanted >= keep;
}

bool pmm_share(uint32_t address)
{
    uint32_t frame = address / PAGE_SIZE;
    if (!address || frame >= frame_limit || is_free(frame) || sharers[frame] >= PMM_SHARE_LIMIT)
        return false;
    ++sharers[frame];
    return true;
}

uint32_t pmm_sharers(uint32_t address)
{
    uint32_t frame = address / PAGE_SIZE;
    return frame < frame_limit ? sharers[frame] : 0;
}

static bool is_free(uint32_t frame)
{
    return (bitmap[frame / 32] >> (frame % 32)) & 1u;
}

static void set_free(uint32_t frame, bool free)
{
    if (free)
        bitmap[frame / 32] |= 1u << (frame % 32);
    else
        bitmap[frame / 32] &= ~(1u << (frame % 32));
}

void pmm_init(uint32_t first, uint32_t limit)
{
    if (limit > PHYSMAP_LIMIT)
        limit = PHYSMAP_LIMIT;
    uint32_t start = (first + PAGE_SIZE - 1) / PAGE_SIZE;
    frame_limit = limit / PAGE_SIZE;
    for (uint32_t frame = start; frame < frame_limit; ++frame)
        set_free(frame, true);
    total_count = frame_limit > start ? frame_limit - start : 0;
    free_count = total_count;
    hint = start;
}

void pmm_mark(uint32_t start, uint32_t end, bool free)
{
    uint32_t first = (start + (free ? PAGE_SIZE - 1 : 0)) / PAGE_SIZE;
    uint32_t last = free ? end / PAGE_SIZE : (end + PAGE_SIZE - 1) / PAGE_SIZE;
    if (last > frame_limit)
        last = frame_limit;
    for (uint32_t frame = first; frame < last; ++frame)
    {
        if (is_free(frame) == free)
            continue;
        set_free(frame, free);
        if (free)
            ++free_count, ++total_count;
        else
            --free_count, --total_count;
    }
}

static uint32_t take(void)
{
    for (uint32_t step = 0; step < frame_limit; ++step)
    {
        uint32_t frame = hint + step;
        if (frame >= frame_limit)
            frame -= frame_limit;
        if (!bitmap[frame / 32])
        {
            step += 31 - frame % 32;
            continue;
        }
        if (is_free(frame))
        {
            set_free(frame, false);
            --free_count;
            hint = frame + 1 < frame_limit ? frame + 1 : 0;
            return frame * PAGE_SIZE;
        }
    }
    return 0;
}

uint32_t pmm_alloc(void)
{
    return free_count || make_room(1, 0) ? take() : 0;
}

uint32_t pmm_alloc_user(uint32_t keep)
{
    if (free_count > keep || make_room(1, keep))
        return take();
    if (low_memory_hook)
        low_memory_hook(free_count);
    return 0;
}

uint32_t pmm_alloc_run(unsigned count)
{
    if (!count || !make_room(count, 0))
        return 0;
    uint32_t run = 0;
    for (uint32_t frame = 0; frame < frame_limit; ++frame)
    {
        run = is_free(frame) ? run + 1 : 0;
        if (run == count)
        {
            uint32_t first = frame + 1 - count;
            for (uint32_t i = first; i <= frame; ++i)
                set_free(i, false);
            free_count -= count;
            return first * PAGE_SIZE;
        }
    }
    return 0;
}

void pmm_free(uint32_t address)
{
    uint32_t frame = address / PAGE_SIZE;
    if (!address || address % PAGE_SIZE || frame >= frame_limit || is_free(frame))
    {
        console_print("Memory error: invalid frame release.\n");
        return;
    }
    if (sharers[frame])
    {
        --sharers[frame]; /* another address space still maps it */
        return;
    }
    set_free(frame, true);
    ++free_count;
}

void pmm_free_run(uint32_t address, unsigned count)
{
    for (unsigned i = 0; i < count; ++i)
        pmm_free(address + i * PAGE_SIZE);
}

uint32_t pmm_free_frames(void)
{
    return free_count;
}

uint32_t pmm_total_frames(void)
{
    return total_count;
}

bool pmm_user_available(uint32_t frames, uint32_t keep)
{
    if (make_room(frames, keep))
        return true;
    if (low_memory_hook)
        low_memory_hook(free_count);
    return false;
}

static struct
{
    uint64_t start, end;
} ram[PMM_RAM_RANGES];
static uint32_t ram_count;
static bool ram_overflow; /* more ranges than fit: everything counts as RAM */

void pmm_note_ram(uint64_t start, uint64_t end)
{
    if (start >= end)
        return;
    if (ram_count == PMM_RAM_RANGES)
    {
        ram_overflow = true;
        return;
    }
    ram[ram_count].start = start;
    ram[ram_count].end = end;
    ++ram_count;
}

bool pmm_is_ram(uint64_t start, uint64_t end)
{
    if (ram_overflow || !ram_count)
        return true;
    for (uint32_t i = 0; i < ram_count; ++i)
        if (start < ram[i].end && end > ram[i].start)
            return true;
    return false;
}
