#include "diskcache.h"
#include "ata.h"
#include "pmm.h"
#include "vmm.h"

/* Blocks are found by a hash of (disk, block number) with chains of indices. What goes back
   first is chosen by the clock algorithm: a hand sweeps the slots, a block used since the hand
   last passed gets a second chance, the first one that was not is given back. The kernel runs
   with interrupts disabled, so the table never changes in the middle of a call; only an NVMe
   transfer may sleep between a read from the disk and diskcache_fill, so every write counts a
   generation and a fill whose read began before a write keeps nothing. */

#define SECTORS_PER_BLOCK 8u
#define BUCKETS 1024u
#define NONE 0xFFFFu

typedef struct
{
    uint32_t frame; /* 0: free slot */
    uint32_t block; /* lba / 8 */
    uint16_t next;  /* next in the bucket */
    uint8_t disk;
    bool referenced; /* used since the hand last passed */
} slot_t;

static slot_t slots[DISKCACHE_BLOCKS];
static uint16_t buckets[BUCKETS];
static uint16_t free_slots[DISKCACHE_BLOCKS];
static uint32_t free_slot_count;
static uint32_t held, hits, misses, hand, generation;

static uint32_t bucket_of(unsigned disk, uint32_t block)
{
    return (block * 2654435761u ^ disk * 40503u) % BUCKETS;
}

static void copy(uint8_t *to, const uint8_t *from, uint32_t count)
{
    uintptr_t n = count;
    __asm__ volatile("rep movsb" : "+D"(to), "+S"(from), "+c"(n) : : "memory");
}

static uint32_t shrink(uint32_t frames);

static uint32_t blocks_held(void)
{
    return held;
}

void diskcache_init(void)
{
    for (uint32_t i = 0; i < BUCKETS; ++i)
        buckets[i] = NONE;
    for (uint32_t i = 0; i < DISKCACHE_BLOCKS; ++i)
        free_slots[i] = (uint16_t)(DISKCACHE_BLOCKS - 1u - i);
    free_slot_count = DISKCACHE_BLOCKS;
    pmm_set_reclaim(shrink);
    pmm_set_reclaimable(blocks_held);
}

static bool cached(unsigned disk)
{
    return disk != ATA_RAM_DISK && disk < ATA_MAX_DEVICES;
}

static slot_t *find(unsigned disk, uint32_t block)
{
    for (uint16_t i = buckets[bucket_of(disk, block)]; i != NONE; i = slots[i].next)
        if (slots[i].disk == disk && slots[i].block == block)
            return &slots[i];
    return 0;
}

/* Takes a block out of the table; returns its frame, which the caller frees or reuses. */
static uint32_t unlink_slot(uint16_t index)
{
    slot_t *slot = &slots[index];
    uint16_t *link = &buckets[bucket_of(slot->disk, slot->block)];
    while (*link != NONE && *link != index)
        link = &slots[*link].next;
    if (*link == index)
        *link = slot->next;
    uint32_t frame = slot->frame;
    *slot = (slot_t){0};
    free_slots[free_slot_count++] = index;
    --held;
    return frame;
}

static void drop(uint16_t index)
{
    pmm_free(unlink_slot(index));
}

/* The clock: the next block not used since the hand last passed it */
static uint16_t victim(void)
{
    if (!held)
        return NONE;
    for (uint32_t step = 0; step < 2u * DISKCACHE_BLOCKS; ++step)
    {
        slot_t *slot = &slots[hand];
        uint16_t index = (uint16_t)hand;
        hand = (hand + 1u) % DISKCACHE_BLOCKS;
        if (!slot->frame)
            continue;
        if (!slot->referenced)
            return index;
        slot->referenced = false;
    }
    return NONE;
}

bool diskcache_read(unsigned disk, uint32_t lba, uint32_t count, uint8_t *buffer)
{
    if (!cached(disk) || !count)
        return false;
    uint32_t first = lba / SECTORS_PER_BLOCK, last = (lba + count - 1u) / SECTORS_PER_BLOCK;
    for (uint32_t block = first; block <= last; ++block)
        if (!find(disk, block))
        {
            ++misses;
            return false;
        }
    for (uint32_t block = first; block <= last; ++block)
    {
        slot_t *slot = find(disk, block);
        slot->referenced = true;
        uint32_t from = block * SECTORS_PER_BLOCK, to = from + SECTORS_PER_BLOCK;
        uint32_t start = lba > from ? lba : from, end = lba + count < to ? lba + count : to;
        copy(buffer + (start - lba) * ATA_SECTOR_SIZE,
             (const uint8_t *)phys_to_virt(slot->frame) + (start - from) * ATA_SECTOR_SIZE,
             (end - start) * ATA_SECTOR_SIZE);
    }
    ++hits;
    return true;
}

/* A frame for the cache only while more than the spare part of RAM is free */
static uint32_t take_frame(void)
{
    uint32_t keep = pmm_total_frames() / 100u * DISKCACHE_SPARE_PERCENT + PMM_RESERVE_FRAMES;
    return pmm_free_frames() > keep ? pmm_alloc() : 0;
}

uint32_t diskcache_generation(void)
{
    return generation;
}

void diskcache_fill(uint32_t read_generation, unsigned disk, uint32_t lba, uint32_t count, const uint8_t *buffer)
{
    if (!cached(disk) || read_generation != generation)
        return;
    uint32_t first = (lba + SECTORS_PER_BLOCK - 1u) / SECTORS_PER_BLOCK;
    uint32_t end = (lba + count) / SECTORS_PER_BLOCK; /* whole blocks only */
    for (uint32_t block = first; block < end; ++block)
    {
        if (find(disk, block))
            continue;
        uint32_t frame = free_slot_count ? take_frame() : 0;
        if (!frame)
        {
            /* full, or memory is not plentiful: the clock's block makes room */
            uint16_t old = victim();
            if (old == NONE)
                return;
            frame = unlink_slot(old);
        }
        uint16_t index = free_slots[--free_slot_count];
        slot_t *slot = &slots[index];
        copy(phys_to_virt(frame), buffer + (block * SECTORS_PER_BLOCK - lba) * ATA_SECTOR_SIZE, PAGE_SIZE);
        uint32_t bucket = bucket_of(disk, block);
        *slot = (slot_t){.frame = frame, .block = block, .next = buckets[bucket], .disk = (uint8_t)disk};
        buckets[bucket] = index;
        ++held;
    }
}

void diskcache_wrote(unsigned disk, uint32_t lba, uint32_t count, const uint8_t *buffer, uint32_t step, bool ok)
{
    if (!cached(disk) || !count)
        return;
    ++generation;
    uint32_t first = lba / SECTORS_PER_BLOCK, last = (lba + count - 1u) / SECTORS_PER_BLOCK;
    for (uint32_t block = first; block <= last; ++block)
    {
        slot_t *slot = find(disk, block);
        if (!slot)
            continue;
        if (!ok)
        {
            drop((uint16_t)(slot - slots));
            continue;
        }
        uint32_t from = block * SECTORS_PER_BLOCK;
        for (uint32_t sector = 0; sector < SECTORS_PER_BLOCK; ++sector)
            if (from + sector >= lba && from + sector < lba + count)
                copy((uint8_t *)phys_to_virt(slot->frame) + sector * ATA_SECTOR_SIZE,
                     buffer + (from + sector - lba) * step, ATA_SECTOR_SIZE);
    }
}

void diskcache_forget(unsigned disk)
{
    ++generation;
    for (uint32_t i = 0; i < DISKCACHE_BLOCKS; ++i)
        if (slots[i].frame && slots[i].disk == disk)
            drop((uint16_t)i);
}

static uint32_t shrink(uint32_t frames)
{
    uint32_t freed = 0;
    while (freed < frames && held)
    {
        uint16_t old = victim();
        if (old == NONE)
            break;
        drop(old);
        ++freed;
    }
    return freed;
}

uint32_t diskcache_shrink(uint32_t frames)
{
    return shrink(frames);
}

void diskcache_statistics(uint32_t *blocks, uint32_t *hit_count, uint32_t *miss_count)
{
    *blocks = held;
    *hit_count = hits;
    *miss_count = misses;
}
