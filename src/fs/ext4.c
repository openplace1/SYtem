#include "fs_driver.h"
#include "ata.h"
#include "console.h"
#include "scheduler.h"

#include <stddef.h>
#include <stdint.h>

/* ext2, ext3 and ext4 with blocks of 1, 2 or 4 KiB. Everything is read: extents, block maps,
   htree folders (as plain folders), inline data and symbolic links (shown, not followed).
   Writing needs extents and only known features; metadata checksums (crc32c) and group
   checksums (crc16) are kept right. This driver does not write a journal: changes go straight
   to their places, with the superblock marked "not clean" while they wait. A journal (jbd2)
   that Linux left waiting for recovery is replayed at a read-write mount (journal_replay
   below); one it cannot replay keeps the volume read-only. Large folders that Linux indexed (htree) become plain
   folders the first time this driver changes them; Linux and e2fsck accept those. */

#define SECTOR ATA_SECTOR_SIZE
#define MAX_BLOCK 4096u
#define MAX_INODE 1024u
#define ROOT_INODE 2u

/* features */
#define COMPAT_SPARSE_SUPER2 0x200u
#define INCOMPAT_FILETYPE 0x2u
#define INCOMPAT_RECOVER 0x4u
#define INCOMPAT_JOURNAL_DEV 0x8u
#define INCOMPAT_META_BG 0x10u
#define INCOMPAT_EXTENTS 0x40u
#define INCOMPAT_64BIT 0x80u
#define INCOMPAT_MMP 0x100u
#define INCOMPAT_FLEX_BG 0x200u
#define INCOMPAT_EA_INODE 0x400u
#define INCOMPAT_CSUM_SEED 0x2000u
#define INCOMPAT_LARGEDIR 0x4000u
#define INCOMPAT_INLINE_DATA 0x8000u
#define INCOMPAT_ENCRYPT 0x10000u
#define INCOMPAT_CASEFOLD 0x20000u
#define INCOMPAT_READABLE                                                                                    \
    (INCOMPAT_FILETYPE | INCOMPAT_RECOVER | INCOMPAT_META_BG | INCOMPAT_EXTENTS | INCOMPAT_64BIT |             \
     INCOMPAT_MMP | INCOMPAT_FLEX_BG | INCOMPAT_EA_INODE | INCOMPAT_CSUM_SEED | INCOMPAT_LARGEDIR |            \
     INCOMPAT_INLINE_DATA | INCOMPAT_ENCRYPT | INCOMPAT_CASEFOLD)
#define INCOMPAT_WRITABLE                                                                                    \
    (INCOMPAT_FILETYPE | INCOMPAT_META_BG | INCOMPAT_EXTENTS | INCOMPAT_64BIT | INCOMPAT_FLEX_BG |             \
     INCOMPAT_EA_INODE | INCOMPAT_CSUM_SEED | INCOMPAT_LARGEDIR | INCOMPAT_INLINE_DATA)
#define RO_SPARSE_SUPER 0x1u
#define RO_LARGE_FILE 0x2u
#define RO_HUGE_FILE 0x8u
#define RO_GDT_CSUM 0x10u
#define RO_DIR_NLINK 0x20u
#define RO_EXTRA_ISIZE 0x40u
#define RO_BIGALLOC 0x200u
#define RO_METADATA_CSUM 0x400u
#define RO_WRITABLE (RO_SPARSE_SUPER | RO_LARGE_FILE | RO_HUGE_FILE | RO_GDT_CSUM | RO_DIR_NLINK | RO_EXTRA_ISIZE | \
                     RO_METADATA_CSUM | 0x4u /* btree_dir */)

/* group flags */
#define BG_INODE_UNINIT 1u
#define BG_BLOCK_UNINIT 2u

/* inode flags */
#define FLAG_INDEX 0x1000u
#define FLAG_HUGE_FILE 0x40000u
#define FLAG_EXTENTS 0x80000u
#define FLAG_INLINE 0x10000000u

#define S_IFMT 0xF000u
#define S_IFDIR 0x4000u
#define S_IFREG 0x8000u
#define S_IFLNK 0xA000u

typedef struct ext4
{
    uint8_t sb[1024]; /* the superblock as on the disk */
    unsigned disk;
    uint32_t start;
    uint32_t block_size;
    uint32_t spb; /* sectors per block */
    uint32_t blocks;
    uint32_t first_data_block;
    uint32_t blocks_per_group;
    uint32_t inodes_per_group;
    uint32_t inode_size;
    uint32_t desc_size;
    uint32_t groups;
    uint32_t first_meta_bg;
    uint32_t incompat, ro_compat, compat;
    uint32_t seed;
    uint32_t first_inode;
    uint32_t reserved_gdt;
    uint32_t backup_groups[2];
    bool csum;
    bool gdt_csum;
    bool sb_dirty;
    bool dirty_marked;
    uint32_t group_hint;
    uint8_t type;
} ext4_t;

_Static_assert(sizeof(ext4_t) <= FS_STATE_SIZE, "ext4 state");

static ext4_t *v;

static uint16_t u16(const uint8_t *b)
{
    return (uint16_t)(b[0] | b[1] << 8);
}

static uint32_t u32(const uint8_t *b)
{
    return (uint32_t)u16(b) | (uint32_t)u16(b + 2) << 16;
}

static void put16(uint8_t *b, uint32_t value)
{
    b[0] = (uint8_t)value;
    b[1] = (uint8_t)(value >> 8);
}

static void put32(uint8_t *b, uint32_t value)
{
    put16(b, value);
    put16(b + 2, value >> 16);
}

static uint32_t crc(uint32_t seed, const void *data, uint32_t size)
{
    return fs_crc32c(seed, data, size);
}

static uint32_t crc_u32(uint32_t seed, uint32_t value)
{
    uint8_t b[4];
    put32(b, value);
    return crc(seed, b, 4);
}

static uint16_t crc16(uint16_t value, const uint8_t *data, uint32_t size)
{
    for (uint32_t i = 0; i < size; ++i)
    {
        value ^= data[i];
        for (int k = 0; k < 8; ++k)
            value = (uint16_t)(value & 1 ? (value >> 1) ^ 0xA001u : value >> 1);
    }
    return value;
}

/* ---- Block cache: metadata blocks, written back at the end of each change ---- */

#define SLOTS 24u
static uint8_t cache[SLOTS][MAX_BLOCK];
static uint32_t cached[SLOTS]; /* block plus one */
static ext4_t *cache_owner[SLOTS];
static bool cache_dirty[SLOTS];
static uint32_t cache_age[SLOTS];
static uint32_t clock;

static bool block_read(uint32_t block, void *buffer)
{
    return block < v->blocks && fs_read(v->disk, v->start + block * v->spb, v->spb, buffer);
}

static bool block_write(uint32_t block, const void *buffer)
{
    return block < v->blocks && block > v->first_data_block &&
           fs_write(v->disk, v->start + block * v->spb, v->spb, buffer);
}

static bool write_slot(unsigned s)
{
    ext4_t *keep = v;
    v = cache_owner[s];
    bool ok = block_write(cached[s] - 1, cache[s]);
    v = keep;
    cache_dirty[s] = false;
    return ok;
}

/* The block in the cache; 0 when it cannot be read. The pointer stays good across the next
   SLOTS - 1 other blocks asked for. */
static uint8_t *get(uint32_t block)
{
    unsigned oldest = 0;
    for (unsigned s = 0; s < SLOTS; ++s)
    {
        if (cached[s] == block + 1 && cache_owner[s] == v)
        {
            cache_age[s] = ++clock;
            return cache[s];
        }
        if (cache_age[s] < cache_age[oldest])
            oldest = s;
    }
    if (cache_dirty[oldest] && !write_slot(oldest))
        return 0;
    cached[oldest] = 0;
    if (!block_read(block, cache[oldest]))
        return 0;
    cached[oldest] = block + 1;
    cache_owner[oldest] = v;
    cache_age[oldest] = ++clock;
    return cache[oldest];
}

/* A block about to be filled whole: no read */
static uint8_t *get_new(uint32_t block)
{
    unsigned oldest = 0;
    for (unsigned s = 0; s < SLOTS; ++s)
    {
        if (cached[s] == block + 1 && cache_owner[s] == v)
        {
            oldest = s;
            break;
        }
        if (cache_age[s] < cache_age[oldest])
            oldest = s;
    }
    if (cache_dirty[oldest] && !(cached[oldest] == block + 1 && cache_owner[oldest] == v) && !write_slot(oldest))
        return 0;
    fs_zero(cache[oldest], MAX_BLOCK);
    cached[oldest] = block + 1;
    cache_owner[oldest] = v;
    cache_age[oldest] = ++clock;
    cache_dirty[oldest] = true;
    return cache[oldest];
}

static void touch(const uint8_t *pointer)
{
    for (unsigned s = 0; s < SLOTS; ++s)
        if (pointer >= cache[s] && pointer < cache[s] + MAX_BLOCK)
            cache_dirty[s] = true;
}

/* Blocks written around the cache (file data) or freed */
static void forget_blocks(uint32_t first, uint32_t count)
{
    for (unsigned s = 0; s < SLOTS; ++s)
        if (cached[s] && cache_owner[s] == v && cached[s] - 1 - first < count)
        {
            cached[s] = 0;
            cache_dirty[s] = false;
        }
}

static void forget_volume(ext4_t *volume)
{
    for (unsigned s = 0; s < SLOTS; ++s)
        if (cache_owner[s] == volume)
        {
            cached[s] = 0;
            cache_dirty[s] = false;
            cache_owner[s] = 0;
        }
}

static bool write_back(void)
{
    bool ok = true;
    for (unsigned s = 0; s < SLOTS; ++s)
        if (cache_dirty[s] && cache_owner[s] == v)
            ok = write_slot(s) && ok;
    return ok;
}

/* ---- Superblock ---- */

static uint32_t sb_free_blocks(void)
{
    return u32(v->sb + 0x0C);
}

static void sb_add_free_blocks(int32_t delta)
{
    put32(v->sb + 0x0C, u32(v->sb + 0x0C) + (uint32_t)delta);
    v->sb_dirty = true;
}

static void sb_add_free_inodes(int32_t delta)
{
    put32(v->sb + 0x10, u32(v->sb + 0x10) + (uint32_t)delta);
    v->sb_dirty = true;
}

static bool sb_write(void)
{
    put32(v->sb + 0x30, fs_now());
    if (v->csum)
        put32(v->sb + 0x3FC, crc(0xFFFFFFFFu, v->sb, 0x3FC));
    static uint8_t two[2 * SECTOR];
    fs_copy(two, v->sb, sizeof(two));
    bool ok = fs_write(v->disk, v->start + 2, 2, two);
    v->sb_dirty = false;
    return ok;
}

static fat32_result_t settle(fat32_result_t result)
{
    bool ok = write_back();
    if (v->sb_dirty)
        ok = sb_write() && ok;
    ok = fs_flush(v->disk) && ok;
    return result == FAT32_OK && !ok ? FAT32_IO_ERROR : result;
}

static fat32_result_t mark_dirty(void)
{
    if (v->dirty_marked)
        return FAT32_OK;
    v->dirty_marked = true;
    put16(v->sb + 0x3A, u16(v->sb + 0x3A) & ~1u);
    return sb_write() && fs_flush(v->disk) ? FAT32_OK : FAT32_IO_ERROR;
}

static fat32_result_t finish(fat32_result_t result)
{
    result = settle(result);
    if (v->dirty_marked)
    {
        put16(v->sb + 0x3A, u16(v->sb + 0x3A) | 1u);
        bool ok = sb_write() && fs_flush(v->disk);
        v->dirty_marked = false;
        if (result == FAT32_OK && !ok)
            result = FAT32_IO_ERROR;
    }
    return result;
}

/* ---- Groups ---- */

static bool power_of(uint32_t value, uint32_t base)
{
    while (value > 1 && value % base == 0)
        value /= base;
    return value == 1;
}

static bool has_super(uint32_t group)
{
    if (group == 0)
        return true;
    if (v->compat & COMPAT_SPARSE_SUPER2)
        return group == v->backup_groups[0] || group == v->backup_groups[1];
    if (group <= 1 || !(v->ro_compat & RO_SPARSE_SUPER))
        return true;
    if (!(group & 1))
        return false;
    return power_of(group, 3) || power_of(group, 5) || power_of(group, 7);
}

static uint32_t group_first(uint32_t group)
{
    return v->first_data_block + group * v->blocks_per_group;
}

static uint32_t group_blocks(uint32_t group)
{
    if (group + 1 < v->groups)
        return v->blocks_per_group;
    return v->blocks - group_first(group);
}

static uint32_t descs_per_block(void)
{
    return v->block_size / v->desc_size;
}

static uint32_t desc_block(uint32_t group)
{
    uint32_t meta = group / descs_per_block();
    if ((v->incompat & INCOMPAT_META_BG) && meta >= v->first_meta_bg)
    {
        uint32_t first = meta * descs_per_block();
        return group_first(first) + (has_super(first) ? 1 : 0);
    }
    return v->first_data_block + 1 + meta;
}

/* Blocks at the start of a group taken by the superblock and the group descriptors */
static uint32_t base_meta(uint32_t group)
{
    if (!has_super(group))
    {
        if (!(v->incompat & INCOMPAT_META_BG))
            return 0;
    }
    uint32_t count = has_super(group) ? 1 : 0;
    uint32_t dpb = descs_per_block();
    uint32_t meta_groups = (v->groups + dpb - 1) / dpb;
    if (!(v->incompat & INCOMPAT_META_BG))
        return has_super(group) ? count + meta_groups + v->reserved_gdt : 0;
    uint32_t old = v->first_meta_bg < meta_groups ? v->first_meta_bg : meta_groups;
    if (group / dpb < v->first_meta_bg)
        return has_super(group) ? count + old + v->reserved_gdt : 0;
    uint32_t inside = group % dpb;
    if (inside == 0 || inside == 1 || inside == dpb - 1)
        ++count;
    return count;
}

static uint8_t *desc(uint32_t group)
{
    uint8_t *block = get(desc_block(group));
    return block ? block + group % descs_per_block() * v->desc_size : 0;
}

static uint32_t desc_field(const uint8_t *d, unsigned low, unsigned high, bool wide)
{
    uint32_t value = wide ? u32(d + low) : u16(d + low);
    if (v->desc_size >= 64 && high)
        value |= wide ? 0 : (uint32_t)u16(d + high) << 16;
    return value;
}

static uint32_t desc_block_bitmap(const uint8_t *d)
{
    return u32(d);
}

static uint32_t desc_inode_bitmap(const uint8_t *d)
{
    return u32(d + 4);
}

static uint32_t desc_inode_table(const uint8_t *d)
{
    return u32(d + 8);
}

static uint32_t desc_free_blocks(const uint8_t *d)
{
    return desc_field(d, 0x0C, 0x2C, false);
}

static uint32_t desc_free_inodes(const uint8_t *d)
{
    return desc_field(d, 0x0E, 0x2E, false);
}

static void desc_set16(uint8_t *d, unsigned low, unsigned high, uint32_t value)
{
    put16(d + low, value);
    if (v->desc_size >= 64)
        put16(d + high, value >> 16);
}

static void desc_seal(uint32_t group, uint8_t *d)
{
    if (v->csum)
    {
        static const uint8_t zero_field[2];
        uint32_t c = crc_u32(v->seed, group);
        c = crc(c, d, 0x1E);
        c = crc(c, zero_field, 2);
        if (v->desc_size > 0x20)
            c = crc(c, d + 0x20, v->desc_size - 0x20);
        put16(d + 0x1E, c & 0xFFFF);
    }
    else if (v->gdt_csum)
    {
        uint8_t g[4];
        put32(g, group);
        uint16_t c = crc16(0xFFFF, v->sb + 0x68, 16);
        c = crc16(c, g, 4);
        c = crc16(c, d, 0x1E);
        if (v->desc_size > 0x20)
            c = crc16(c, d + 0x20, v->desc_size - 0x20);
        put16(d + 0x1E, c);
    }
    touch(d);
}

static void bitmap_seal(uint8_t *d, const uint8_t *bitmap, bool inodes)
{
    if (!v->csum)
        return;
    uint32_t size = inodes ? v->inodes_per_group / 8 : v->blocks_per_group / 8;
    uint32_t c = crc(v->seed, bitmap, size);
    put16(d + (inodes ? 0x1A : 0x18), c & 0xFFFF);
    if (v->desc_size >= 64)
        put16(d + (inodes ? 0x3A : 0x38), c >> 16);
}

static void mark_bits(uint8_t *bitmap, uint32_t first, uint32_t count, bool set)
{
    for (uint32_t i = first; i < first + count; ++i)
        if (set)
            bitmap[i / 8] = (uint8_t)(bitmap[i / 8] | 1u << (i % 8));
        else
            bitmap[i / 8] = (uint8_t)(bitmap[i / 8] & ~(1u << (i % 8)));
}

/* The block bitmap of a group, made for a group that has none yet (BLOCK_UNINIT); 0 when it
   cannot be used. */
static uint8_t *block_bitmap(uint32_t group)
{
    uint8_t *d = desc(group);
    if (!d)
        return 0;
    uint32_t where = desc_block_bitmap(d);
    if (!(u16(d + 0x12) & BG_BLOCK_UNINIT))
        return get(where);
    uint32_t free_wanted = desc_free_blocks(d);
    uint32_t first = group_first(group), size = group_blocks(group);
    uint32_t own[3] = {desc_block_bitmap(d), desc_inode_bitmap(d), desc_inode_table(d)};
    uint32_t table_blocks = (v->inodes_per_group * v->inode_size + v->block_size - 1) / v->block_size;
    uint8_t *bitmap = get_new(where);
    if (!bitmap)
        return 0;
    mark_bits(bitmap, 0, base_meta(group), true);
    for (unsigned k = 0; k < 3; ++k)
    {
        uint32_t count = k == 2 ? table_blocks : 1;
        for (uint32_t b = own[k]; b < own[k] + count; ++b)
            if (b - first < size)
                mark_bits(bitmap, b - first, 1, true);
    }
    mark_bits(bitmap, size, v->block_size * 8 - size, true);
    uint32_t free = 0;
    for (uint32_t i = 0; i < size; ++i)
        free += !((bitmap[i / 8] >> (i % 8)) & 1);
    if (free != free_wanted)
    {
        forget_blocks(where, 1);
        return 0;
    }
    d = desc(group);
    put16(d + 0x12, u16(d + 0x12) & ~BG_BLOCK_UNINIT);
    bitmap_seal(d, bitmap, false);
    desc_seal(group, d);
    return get(where);
}

static uint8_t *inode_bitmap(uint32_t group)
{
    uint8_t *d = desc(group);
    if (!d)
        return 0;
    uint32_t where = desc_inode_bitmap(d);
    if (!(u16(d + 0x12) & BG_INODE_UNINIT))
        return get(where);
    uint8_t *bitmap = get_new(where);
    if (!bitmap)
        return 0;
    mark_bits(bitmap, v->inodes_per_group, v->block_size * 8 - v->inodes_per_group, true);
    d = desc(group);
    put16(d + 0x12, u16(d + 0x12) & ~BG_INODE_UNINIT);
    bitmap_seal(d, bitmap, true);
    desc_seal(group, d);
    return get(where);
}

/* ---- Inodes ---- */

typedef struct
{
    uint32_t number;
    uint8_t raw[MAX_INODE];
} inode_t;

static uint8_t *inode_place(uint32_t number)
{
    if (!number || number > v->groups * v->inodes_per_group)
        return 0;
    uint32_t group = (number - 1) / v->inodes_per_group, index = (number - 1) % v->inodes_per_group;
    uint8_t *d = desc(group);
    if (!d)
        return 0;
    uint32_t offset = index * v->inode_size;
    uint8_t *block = get(desc_inode_table(d) + offset / v->block_size);
    return block ? block + offset % v->block_size : 0;
}

static fat32_result_t inode_read(uint32_t number, inode_t *inode)
{
    uint8_t *place = inode_place(number);
    if (!place)
        return FAT32_IO_ERROR;
    inode->number = number;
    fs_zero(inode->raw, MAX_INODE);
    fs_copy(inode->raw, place, v->inode_size);
    return FAT32_OK;
}

static uint32_t inode_seed(const inode_t *inode)
{
    return crc_u32(crc_u32(v->seed, inode->number), u32(inode->raw + 0x64));
}

static bool has_checksum_hi(const inode_t *inode)
{
    return v->inode_size > 128 && u16(inode->raw + 0x80) >= 4;
}

static fat32_result_t inode_write(inode_t *inode)
{
    fat32_result_t result = mark_dirty();
    if (result != FAT32_OK)
        return result;
    if (v->csum)
    {
        put16(inode->raw + 0x7C, 0);
        if (has_checksum_hi(inode))
            put16(inode->raw + 0x82, 0);
        uint32_t c = crc(inode_seed(inode), inode->raw, v->inode_size);
        put16(inode->raw + 0x7C, c & 0xFFFF);
        if (has_checksum_hi(inode))
            put16(inode->raw + 0x82, c >> 16);
    }
    uint8_t *place = inode_place(inode->number);
    if (!place)
        return FAT32_IO_ERROR;
    fs_copy(place, inode->raw, v->inode_size);
    touch(place);
    return FAT32_OK;
}

static uint16_t mode_of(const inode_t *inode)
{
    return u16(inode->raw);
}

static bool is_directory(const inode_t *inode)
{
    return (mode_of(inode) & S_IFMT) == S_IFDIR;
}

static uint32_t flags_of(const inode_t *inode)
{
    return u32(inode->raw + 0x20);
}

static uint32_t size_of(const inode_t *inode)
{
    return u32(inode->raw + 4);
}

static uint32_t size_high(const inode_t *inode)
{
    return u32(inode->raw + 0x6C);
}

static void set_size(inode_t *inode, uint32_t size)
{
    put32(inode->raw + 4, size);
    put32(inode->raw + 0x6C, 0);
}

static void add_sectors(inode_t *inode, int32_t blocks)
{
    uint32_t sectors = u32(inode->raw + 0x1C) + (uint32_t)(blocks * (int32_t)v->spb);
    put32(inode->raw + 0x1C, sectors);
    put16(inode->raw + 0x74, 0);
}

static void stamp(inode_t *inode, bool modified)
{
    uint32_t now = fs_now();
    put32(inode->raw + 0x0C, now);
    if (modified)
        put32(inode->raw + 0x10, now);
}

/* ---- Mapping file blocks ---- */

#define EXTENT_MAGIC 0xF30Au

static bool extent_header(const uint8_t *h, uint32_t room)
{
    return u16(h) == EXTENT_MAGIC && u16(h + 4) <= room && u16(h + 2) <= u16(h + 4) && u16(h + 6) <= 5;
}

/* The physical block of logical block number logical, and how many follow it in order (run);
   *physical is 0 in a hole or an unwritten extent. */
static fat32_result_t map_block(const inode_t *inode, uint32_t logical, uint32_t *physical, uint32_t *run)
{
    *physical = 0;
    *run = 1;
    if (flags_of(inode) & FLAG_EXTENTS)
    {
        const uint8_t *h = inode->raw + 0x28;
        static uint8_t node[MAX_BLOCK];
        if (!extent_header(h, 4))
            return FAT32_BAD_VOLUME;
        for (unsigned depth = 0; depth < 6; ++depth)
        {
            unsigned entries = u16(h + 2);
            if (u16(h + 6) == 0)
            {
                for (unsigned i = 0; i < entries; ++i)
                {
                    const uint8_t *e = h + 12 + i * 12;
                    uint32_t first = u32(e), length = u16(e + 4);
                    bool unwritten = length > 32768;
                    if (unwritten)
                        length -= 32768;
                    if (logical >= first && logical - first < length)
                    {
                        *run = length - (logical - first);
                        if (!unwritten)
                            *physical = u32(e + 8) + (logical - first);
                        return FAT32_OK;
                    }
                    if (first > logical)
                    {
                        *run = first - logical;
                        return FAT32_OK;
                    }
                }
                return FAT32_OK;
            }
            unsigned chosen = entries;
            for (unsigned i = 0; i < entries; ++i)
                if (u32(h + 12 + i * 12) <= logical)
                    chosen = i;
            if (chosen == entries)
                return FAT32_OK;
            uint32_t child = u32(h + 12 + chosen * 12 + 4);
            uint8_t *block = get(child);
            if (!block)
                return FAT32_IO_ERROR;
            fs_copy(node, block, v->block_size);
            h = node;
            if (!extent_header(h, (v->block_size - 12) / 12))
                return FAT32_BAD_VOLUME;
        }
        return FAT32_BAD_VOLUME;
    }
    /* block map of ext2 and ext3 */
    uint32_t per = v->block_size / 4;
    const uint8_t *map = inode->raw + 0x28;
    if (logical < 12)
    {
        *physical = u32(map + logical * 4);
        return FAT32_OK;
    }
    logical -= 12;
    unsigned level;
    uint32_t span = per;
    for (level = 1; level <= 3 && logical >= span; ++level)
    {
        logical -= span;
        span *= per;
    }
    if (level > 3)
        return FAT32_OK;
    uint32_t block = u32(map + (11 + level) * 4);
    for (unsigned l = level; l > 0 && block; --l)
    {
        span /= per;
        uint8_t *table = get(block);
        if (!table)
            return FAT32_IO_ERROR;
        block = u32(table + logical / span * 4);
        logical %= span;
    }
    *physical = block;
    return FAT32_OK;
}

static fat32_result_t read_range(const inode_t *inode, uint32_t offset, uint8_t *buffer, uint32_t count)
{
    if (flags_of(inode) & FLAG_INLINE)
    {
        for (uint32_t i = 0; i < count; ++i)
            buffer[i] = offset + i < 60 ? inode->raw[0x28 + offset + i] : 0;
        return FAT32_OK;
    }
    static uint8_t part[MAX_BLOCK];
    while (count)
    {
        fat32_pause();
        uint32_t logical = offset / v->block_size, inside = offset % v->block_size;
        uint32_t physical, run;
        fat32_result_t result = map_block(inode, logical, &physical, &run);
        if (result != FAT32_OK)
            return result;
        if (inside || count < v->block_size)
        {
            uint32_t piece = v->block_size - inside < count ? v->block_size - inside : count;
            if (!physical)
                fs_zero(buffer, piece);
            else
            {
                if (!block_read(physical, part))
                    return FAT32_IO_ERROR;
                fs_copy(buffer, part + inside, piece);
            }
            buffer += piece;
            offset += piece;
            count -= piece;
            continue;
        }
        uint32_t whole = count / v->block_size;
        if (run > whole)
            run = whole;
        if (run > 32768 / v->block_size * 2)
            run = 32768 / v->block_size * 2;
        uint32_t bytes = run * v->block_size;
        if (!physical)
            fs_zero(buffer, bytes);
        else if (!fs_read(v->disk, v->start + physical * v->spb, run * v->spb, buffer))
            return FAT32_IO_ERROR;
        buffer += bytes;
        offset += bytes;
        count -= bytes;
    }
    return FAT32_OK;
}

/* ---- Allocation ---- */

static fat32_result_t change_blocks(uint32_t first, uint32_t count, bool used)
{
    while (count)
    {
        uint32_t group = (first - v->first_data_block) / v->blocks_per_group;
        uint32_t inside = first - group_first(group);
        uint32_t part = group_blocks(group) - inside < count ? group_blocks(group) - inside : count;
        uint8_t *bitmap = block_bitmap(group);
        if (!bitmap)
            return FAT32_IO_ERROR;
        mark_bits(bitmap, inside, part, used);
        touch(bitmap);
        uint8_t *d = desc(group);
        if (!d)
            return FAT32_IO_ERROR;
        uint32_t free = desc_free_blocks(d);
        free = used ? free - part : free + part;
        desc_set16(d, 0x0C, 0x2C, free);
        bitmap = block_bitmap(group);
        d = desc(group);
        bitmap_seal(d, bitmap, false);
        desc_seal(group, d);
        sb_add_free_blocks(used ? -(int32_t)part : (int32_t)part);
        if (!used)
            forget_blocks(first, part);
        first += part;
        count -= part;
    }
    return FAT32_OK;
}

/* A run of up to want free blocks near goal: the first run of want blocks, else the longest. */
static fat32_result_t allocate_run(uint32_t want, uint32_t goal_group, uint32_t *first, uint32_t *got)
{
    fat32_result_t result = mark_dirty();
    if (result != FAT32_OK)
        return result;
    if (!sb_free_blocks())
        return FAT32_NO_SPACE;
    /* a run this long is taken at once, so large files do not walk the whole volume */
    uint32_t enough = want < 2048 ? want : 2048;
    uint32_t best = 0, best_first = 0;
    /* groups whose bitmap still has to be made come last */
    for (uint32_t step = 0; step < 2 * v->groups && best < enough; ++step)
    {
        uint32_t group = (goal_group + step) % v->groups;
        uint8_t *d = desc(group);
        if (!d)
            return FAT32_IO_ERROR;
        if (!desc_free_blocks(d) || (step < v->groups) == ((u16(d + 0x12) & BG_BLOCK_UNINIT) != 0))
            continue;
        uint8_t *bitmap = block_bitmap(group);
        if (!bitmap)
            continue;
        uint32_t size = group_blocks(group), run = 0, run_start = 0;
        for (uint32_t i = 0; i < size; ++i)
        {
            if ((bitmap[i / 8] >> (i % 8)) & 1)
            {
                run = 0;
                if (bitmap[i / 8] == 0xFF)
                    i |= 7;
                continue;
            }
            if (!run++)
                run_start = i;
            if (run > best)
            {
                best = run;
                best_first = group_first(group) + run_start;
            }
            if (run == want || (run >= enough && best == run))
                break;
        }
        fat32_pause();
    }
    if (!best)
        return FAT32_NO_SPACE;
    *first = best_first;
    *got = best < want ? best : want;
    v->group_hint = (best_first - v->first_data_block) / v->blocks_per_group;
    return change_blocks(*first, *got, true);
}

static fat32_result_t allocate_inode(bool directory, uint32_t near, uint32_t *number)
{
    fat32_result_t result = mark_dirty();
    if (result != FAT32_OK)
        return result;
    uint32_t start = near ? (near - 1) / v->inodes_per_group : 0;
    for (uint32_t step = 0; step < v->groups; ++step)
    {
        uint32_t group = (start + step) % v->groups;
        uint8_t *d = desc(group);
        if (!d)
            return FAT32_IO_ERROR;
        if (!desc_free_inodes(d))
            continue;
        uint8_t *bitmap = inode_bitmap(group);
        if (!bitmap)
            return FAT32_IO_ERROR;
        for (uint32_t i = 0; i < v->inodes_per_group; ++i)
        {
            if ((bitmap[i / 8] >> (i % 8)) & 1)
                continue;
            uint32_t candidate = group * v->inodes_per_group + i + 1;
            if (candidate < v->first_inode)
                continue;
            mark_bits(bitmap, i, 1, true);
            touch(bitmap);
            d = desc(group);
            desc_set16(d, 0x0E, 0x2E, desc_free_inodes(d) - 1);
            if (directory)
                desc_set16(d, 0x10, 0x30, desc_field(d, 0x10, 0x30, false) + 1);
            if (v->csum || v->gdt_csum)
            {
                uint32_t unused = desc_field(d, 0x1C, 0x32, false);
                if (i >= v->inodes_per_group - unused)
                    desc_set16(d, 0x1C, 0x32, v->inodes_per_group - i - 1);
            }
            bitmap = inode_bitmap(group);
            d = desc(group);
            bitmap_seal(d, bitmap, true);
            desc_seal(group, d);
            sb_add_free_inodes(-1);
            *number = candidate;
            return FAT32_OK;
        }
    }
    return FAT32_NO_SPACE;
}

static fat32_result_t release_inode(uint32_t number, bool directory)
{
    uint32_t group = (number - 1) / v->inodes_per_group, i = (number - 1) % v->inodes_per_group;
    uint8_t *bitmap = inode_bitmap(group);
    if (!bitmap)
        return FAT32_IO_ERROR;
    mark_bits(bitmap, i, 1, false);
    touch(bitmap);
    uint8_t *d = desc(group);
    desc_set16(d, 0x0E, 0x2E, desc_free_inodes(d) + 1);
    if (directory)
        desc_set16(d, 0x10, 0x30, desc_field(d, 0x10, 0x30, false) - 1);
    bitmap = inode_bitmap(group);
    d = desc(group);
    bitmap_seal(d, bitmap, true);
    desc_seal(group, d);
    sb_add_free_inodes(1);
    return FAT32_OK;
}

/* ---- Extent trees of files written here ---- */

typedef struct
{
    uint32_t logical;
    uint32_t physical;
    uint32_t length;
} run_t;

#define MAX_RUNS 340u
static run_t runs[MAX_RUNS];

static void extent_seal(const inode_t *inode, uint8_t *block)
{
    if (!v->csum)
        return;
    uint32_t tail = 12 + 12 * u16(block + 4);
    put32(block + tail, crc(inode_seed(inode), block, tail));
}

static void put_extent(uint8_t *e, const run_t *r)
{
    put32(e, r->logical);
    put16(e + 4, r->length);
    put16(e + 6, 0);
    put32(e + 8, r->physical);
}

/* Writes the tree of count runs into the inode: in the inode itself for up to four, else in one
   leaf block (leaf, already allocated). */
static fat32_result_t build_tree(inode_t *inode, const run_t *list, unsigned count, uint32_t leaf)
{
    uint8_t *h = inode->raw + 0x28;
    fs_zero(h, 60);
    put16(h, EXTENT_MAGIC);
    put16(h + 4, 4);
    put32(inode->raw + 0x20, (flags_of(inode) | FLAG_EXTENTS) & ~(FLAG_INLINE | FLAG_INDEX));
    if (count <= 4)
    {
        put16(h + 2, count);
        for (unsigned i = 0; i < count; ++i)
            put_extent(h + 12 + i * 12, &list[i]);
        return FAT32_OK;
    }
    if ((v->block_size - 12) / 12 < count)
        return FAT32_NO_SPACE;
    uint8_t *block = get_new(leaf);
    if (!block)
        return FAT32_IO_ERROR;
    put16(block, EXTENT_MAGIC);
    put16(block + 2, count);
    put16(block + 4, (v->block_size - 12) / 12);
    for (unsigned i = 0; i < count; ++i)
        put_extent(block + 12 + i * 12, &list[i]);
    extent_seal(inode, block);
    touch(block);
    put16(h + 2, 1);
    put16(h + 6, 1);
    put32(h + 12, 0);
    put32(h + 16, leaf);
    return FAT32_OK;
}

/* Blocks of a new file of size bytes, near the group of near (an inode number) */
static fat32_result_t allocate_data(uint32_t size, uint32_t near, unsigned *count, uint32_t *leaf)
{
    *count = 0;
    *leaf = 0;
    uint32_t blocks = (size + v->block_size - 1) / v->block_size;
    uint32_t goal = near ? (near - 1) / v->inodes_per_group : v->group_hint;
    uint32_t logical = 0;
    while (logical < blocks)
    {
        if (*count == MAX_RUNS)
            return FAT32_NO_SPACE;
        uint32_t want = blocks - logical < 32768 ? blocks - logical : 32768;
        uint32_t first, got;
        fat32_result_t result = allocate_run(want, goal, &first, &got);
        if (result != FAT32_OK)
            return result;
        /* a run right after the last one makes it longer */
        run_t *last = *count ? &runs[*count - 1] : 0;
        if (last && last->physical + last->length == first && last->length + got <= 32768)
            last->length += got;
        else
            runs[(*count)++] = (run_t){logical, first, got};
        logical += got;
    }
    if (*count > 4)
    {
        uint32_t got;
        fat32_result_t result = allocate_run(1, goal, leaf, &got);
        if (result != FAT32_OK)
            return result;
    }
    return FAT32_OK;
}

static fat32_result_t release_runs(unsigned count, uint32_t leaf)
{
    for (unsigned i = 0; i < count; ++i)
    {
        fat32_result_t result = change_blocks(runs[i].physical, runs[i].length, false);
        if (result != FAT32_OK)
            return result;
    }
    return leaf ? change_blocks(leaf, 1, false) : FAT32_OK;
}

static fat32_result_t write_runs(const uint8_t *data, uint32_t size, unsigned count)
{
    static uint8_t last[MAX_BLOCK];
    for (unsigned i = 0; i < count; ++i)
    {
        uint32_t offset = runs[i].logical * v->block_size;
        for (uint32_t done = 0; done < runs[i].length;)
        {
            fat32_pause();
            uint32_t part = runs[i].length - done < 64u * 1024u / v->block_size ? runs[i].length - done
                                                                                : 64u * 1024u / v->block_size;
            uint32_t from = offset + done * v->block_size;
            uint32_t bytes = part * v->block_size;
            uint32_t physical = runs[i].physical + done;
            forget_blocks(physical, part);
            if (from + bytes <= size)
            {
                if (!fs_write(v->disk, v->start + physical * v->spb, part * v->spb, data + from))
                    return FAT32_IO_ERROR;
            }
            else
            {
                /* the last blocks: whole ones, then the tail padded with zeros */
                uint32_t whole = (size - from) / v->block_size;
                if (whole && !fs_write(v->disk, v->start + physical * v->spb, whole * v->spb, data + from))
                    return FAT32_IO_ERROR;
                fs_zero(last, v->block_size);
                fs_copy(last, data + from + whole * v->block_size, size - from - whole * v->block_size);
                if (!fs_write(v->disk, v->start + (physical + whole) * v->spb, v->spb, last))
                    return FAT32_IO_ERROR;
            }
            done += part;
        }
    }
    return FAT32_OK;
}

/* Frees every block of an inode: data, extent nodes, block map tables. */
static fat32_result_t free_tree_node(const inode_t *inode, const uint8_t *h, unsigned depth_left)
{
    unsigned entries = u16(h + 2);
    if (u16(h + 6) == 0)
    {
        for (unsigned i = 0; i < entries; ++i)
        {
            const uint8_t *e = h + 12 + i * 12;
            uint32_t length = u16(e + 4);
            if (length > 32768)
                length -= 32768;
            fat32_result_t result = change_blocks(u32(e + 8), length, false);
            if (result != FAT32_OK)
                return result;
        }
        return FAT32_OK;
    }
    if (!depth_left)
        return FAT32_BAD_VOLUME;
    static uint8_t nodes[5][MAX_BLOCK];
    for (unsigned i = 0; i < entries; ++i)
    {
        uint32_t child = u32(h + 12 + i * 12 + 4);
        uint8_t *block = get(child);
        if (!block)
            return FAT32_IO_ERROR;
        uint8_t *copy = nodes[depth_left - 1];
        fs_copy(copy, block, v->block_size);
        if (!extent_header(copy, (v->block_size - 12) / 12))
            return FAT32_BAD_VOLUME;
        fat32_result_t result = free_tree_node(inode, copy, depth_left - 1);
        if (result == FAT32_OK)
            result = change_blocks(child, 1, false);
        if (result != FAT32_OK)
            return result;
    }
    return FAT32_OK;
}

static fat32_result_t free_map(uint32_t block, unsigned level)
{
    if (!block)
        return FAT32_OK;
    if (level)
    {
        static uint8_t tables[3][MAX_BLOCK];
        uint8_t *table = get(block);
        if (!table)
            return FAT32_IO_ERROR;
        fs_copy(tables[level - 1], table, v->block_size);
        for (uint32_t i = 0; i < v->block_size / 4; ++i)
        {
            fat32_result_t result = free_map(u32(tables[level - 1] + i * 4), level - 1);
            if (result != FAT32_OK)
                return result;
        }
    }
    return change_blocks(block, 1, false);
}

static fat32_result_t free_blocks_of(const inode_t *inode)
{
    if ((mode_of(inode) & S_IFMT) == S_IFLNK && size_of(inode) < 60 && !u32(inode->raw + 0x1C))
        return FAT32_OK; /* a fast symbolic link keeps its target in the inode */
    if (flags_of(inode) & FLAG_INLINE)
        return FAT32_OK;
    if (flags_of(inode) & FLAG_EXTENTS)
    {
        if (!extent_header(inode->raw + 0x28, 4))
            return FAT32_BAD_VOLUME;
        static uint8_t root[60];
        fs_copy(root, inode->raw + 0x28, 60);
        return free_tree_node(inode, root, 5);
    }
    static uint8_t map[60];
    fs_copy(map, inode->raw + 0x28, 60);
    for (unsigned i = 0; i < 15; ++i)
    {
        fat32_result_t result = free_map(u32(map + i * 4), i < 12 ? 0 : i - 11);
        if (result != FAT32_OK)
            return result;
    }
    return FAT32_OK;
}

/* Adds block physical as logical block logical at the end of a folder (extents only). */
static fat32_result_t append_block(inode_t *inode, uint32_t logical, uint32_t physical)
{
    uint8_t *h = inode->raw + 0x28;
    if (!(flags_of(inode) & FLAG_EXTENTS) || !extent_header(h, 4))
        return FAT32_UNSUPPORTED;
    uint8_t *leaf_header = h;
    uint8_t *leaf_block = 0;
    if (u16(h + 6) == 1 && u16(h + 2) >= 1)
    {
        leaf_block = get(u32(h + 12 + (u16(h + 2) - 1) * 12 + 4));
        if (!leaf_block || !extent_header(leaf_block, (v->block_size - 12) / 12) || u16(leaf_block + 6))
            return FAT32_BAD_VOLUME;
        leaf_header = leaf_block;
    }
    else if (u16(h + 6) != 0)
        return FAT32_UNSUPPORTED;
    unsigned entries = u16(leaf_header + 2);
    if (entries)
    {
        uint8_t *e = leaf_header + 12 + (entries - 1) * 12;
        if (u32(e) + u16(e + 4) == logical && u32(e + 8) + u16(e + 4) == physical && u16(e + 4) < 32768)
        {
            put16(e + 4, u16(e + 4) + 1);
            if (leaf_block)
            {
                extent_seal(inode, leaf_block);
                touch(leaf_block);
            }
            return FAT32_OK;
        }
    }
    run_t r = {logical, physical, 1};
    if (entries < u16(leaf_header + 4))
    {
        put_extent(leaf_header + 12 + entries * 12, &r);
        put16(leaf_header + 2, entries + 1);
        if (leaf_block)
        {
            extent_seal(inode, leaf_block);
            touch(leaf_block);
        }
        return FAT32_OK;
    }
    if (leaf_block)
        return FAT32_NO_SPACE;
    /* the four extents of the inode move into a new leaf */
    uint32_t leaf, got;
    fat32_result_t result = allocate_run(1, (inode->number - 1) / v->inodes_per_group, &leaf, &got);
    if (result != FAT32_OK)
        return result;
    unsigned count = 0;
    for (unsigned i = 0; i < entries; ++i)
    {
        const uint8_t *e = h + 12 + i * 12;
        runs[count++] = (run_t){u32(e), u32(e + 8), u16(e + 4)};
    }
    runs[count++] = r;
    add_sectors(inode, 1);
    return build_tree(inode, runs, count, leaf);
}

/* ---- Folders ---- */

static uint32_t tail_size(void)
{
    return v->csum ? 12u : 0u;
}

static void dir_seal(const inode_t *dir, uint8_t *block)
{
    if (!v->csum)
        return;
    uint8_t *t = block + v->block_size - 12;
    put32(t, 0);
    put16(t + 4, 12);
    t[6] = 0;
    t[7] = 0xDE;
    put32(t + 8, crc(inode_seed(dir), block, v->block_size - 12));
}

static uint32_t entry_need(uint32_t name_length)
{
    return (8 + name_length + 3) & ~3u;
}

typedef struct
{
    uint32_t inode;
    uint8_t type;
    char name[FS_NAME_CAPACITY];
    uint32_t block;  /* physical block of the entry */
    uint32_t offset; /* inside the block */
    uint32_t previous; /* offset of the entry before it in the block, or offset when first */
} dirent_t;

typedef bool (*dir_visit_t)(void *context, const dirent_t *entry);

/* Calls visit for every entry of a folder (also . and ..) */
static fat32_result_t dir_walk(const inode_t *dir, dir_visit_t visit, void *context)
{
    static dirent_t entry;
    if (flags_of(dir) & FLAG_INLINE)
    {
        /* inline folders: the parent, then entries in the rest of the 60 bytes */
        const uint8_t *data = dir->raw + 0x28;
        fs_zero(&entry, sizeof(entry));
        entry.inode = u32(data);
        entry.type = 2;
        fs_copy_text(entry.name, "..", sizeof(entry.name));
        if (!visit(context, &entry))
            return FAT32_OK;
        for (uint32_t at = 4; at + 8 <= 60;)
        {
            const uint8_t *e = data + at;
            uint32_t length = u16(e + 4);
            if (length < 8 || at + length > 60)
                break;
            if (u32(e) && e[6] && at + 8 + e[6] <= 60)
            {
                entry.inode = u32(e);
                entry.type = e[7];
                fs_copy(entry.name, e + 8, e[6]);
                entry.name[e[6]] = '\0';
                if (!visit(context, &entry))
                    return FAT32_OK;
            }
            at += length;
        }
        return FAT32_OK;
    }
    uint32_t blocks = size_of(dir) / v->block_size;
    for (uint32_t logical = 0; logical < blocks; ++logical)
    {
        uint32_t physical, run;
        fat32_result_t result = map_block(dir, logical, &physical, &run);
        if (result != FAT32_OK)
            return result;
        if (!physical)
            continue;
        uint8_t *block = get(physical);
        if (!block)
            return FAT32_IO_ERROR;
        uint32_t previous = 0;
        for (uint32_t at = 0; at + 8 <= v->block_size;)
        {
            const uint8_t *e = block + at;
            uint32_t length = u16(e + 4);
            if (length < 8 || at + length > v->block_size || (length & 3))
                return FAT32_BAD_VOLUME;
            if (u32(e) && e[6] && 8u + e[6] <= length)
            {
                entry.inode = u32(e);
                entry.type = e[7];
                fs_copy(entry.name, e + 8, e[6]);
                entry.name[e[6]] = '\0';
                entry.block = physical;
                entry.offset = at;
                entry.previous = previous;
                if (!visit(context, &entry))
                    return FAT32_OK;
                block = get(physical);
                if (!block)
                    return FAT32_IO_ERROR;
            }
            previous = at;
            at += length;
        }
        if ((logical & 15) == 15)
            fat32_pause();
    }
    return FAT32_OK;
}

typedef struct
{
    const char *wanted;
    dirent_t found;
    bool present;
} find_t;

static bool find_visit(void *context, const dirent_t *entry)
{
    find_t *f = context;
    if (!fs_same_bytes(entry->name, f->wanted))
        return true;
    f->found = *entry;
    f->present = true;
    return false;
}

static fat32_result_t dir_find(const inode_t *dir, const char *name, find_t *f)
{
    f->wanted = name;
    f->present = false;
    return dir_walk(dir, find_visit, f);
}

/* Finds path: the inode, and for anything but the root its entry and folder. */
typedef struct
{
    inode_t inode;
    inode_t parent;
    dirent_t entry;
    bool root;
} found_t;

static fat32_result_t lookup(const char *path, found_t *out)
{
    fat32_result_t result = inode_read(ROOT_INODE, &out->inode);
    if (result != FAT32_OK)
        return result;
    out->root = true;
    char name[FS_NAME_CAPACITY];
    static find_t f;
    while (fs_next_component(&path, name))
    {
        if (!is_directory(&out->inode))
            return FAT32_NOT_DIRECTORY;
        if ((result = dir_find(&out->inode, name, &f)) != FAT32_OK)
            return result;
        if (!f.present)
            return FAT32_NOT_FOUND;
        out->parent = out->inode;
        out->entry = f.found;
        out->root = false;
        if ((result = inode_read(f.found.inode, &out->inode)) != FAT32_OK)
            return result;
    }
    return FAT32_OK;
}

/* Turns an indexed (htree) folder into a plain one before it changes. */
static fat32_result_t unindex(inode_t *dir)
{
    if (!(flags_of(dir) & FLAG_INDEX))
        return FAT32_OK;
    uint32_t blocks = size_of(dir) / v->block_size;
    for (uint32_t logical = 0; logical < blocks; ++logical)
    {
        uint32_t physical, run;
        fat32_result_t result = map_block(dir, logical, &physical, &run);
        if (result != FAT32_OK)
            return result;
        if (!physical)
            continue;
        uint8_t *block = get(physical);
        if (!block)
            return FAT32_IO_ERROR;
        if (logical == 0)
        {
            /* "." then ".." covering the rest, which held the index */
            uint32_t dot = u16(block + 4);
            if (dot != 12 || u16(block + dot + 4) + dot != v->block_size)
                return FAT32_BAD_VOLUME;
            put16(block + dot + 4, v->block_size - dot - tail_size());
            fs_zero(block + dot + 12, v->block_size - dot - 12);
        }
        else if (!u32(block) && u16(block + 4) == v->block_size)
        {
            /* an index node: an empty block */
            fs_zero(block, v->block_size);
            put16(block + 4, v->block_size - tail_size());
        }
        else
            continue;
        dir_seal(dir, block);
        touch(block);
    }
    put32(dir->raw + 0x20, flags_of(dir) & ~FLAG_INDEX);
    return inode_write(dir);
}

static uint8_t type_byte(uint16_t mode)
{
    switch (mode & S_IFMT)
    {
    case S_IFREG:
        return 1;
    case S_IFDIR:
        return 2;
    case S_IFLNK:
        return 7;
    default:
        return 0;
    }
}

static void put_entry(uint8_t *e, uint32_t inode, uint32_t length, const char *name, uint8_t type)
{
    uint32_t name_length = fs_length(name);
    put32(e, inode);
    put16(e + 4, length);
    e[6] = (uint8_t)name_length;
    e[7] = (v->incompat & INCOMPAT_FILETYPE) ? type : 0;
    fs_copy(e + 8, name, name_length);
}

static fat32_result_t dir_add(inode_t *dir, const char *name, uint32_t inode, uint8_t type)
{
    uint32_t name_length = fs_length(name);
    if (!name_length || name_length > 255)
        return FAT32_INVALID_NAME;
    if (flags_of(dir) & FLAG_INLINE)
        return FAT32_UNSUPPORTED;
    fat32_result_t result = unindex(dir);
    if (result != FAT32_OK)
        return result;
    uint32_t need = entry_need(name_length);
    uint32_t usable = v->block_size - tail_size();
    uint32_t blocks = size_of(dir) / v->block_size;
    for (uint32_t logical = 0; logical < blocks; ++logical)
    {
        uint32_t physical, run;
        if ((result = map_block(dir, logical, &physical, &run)) != FAT32_OK)
            return result;
        if (!physical)
            continue;
        uint8_t *block = get(physical);
        if (!block)
            return FAT32_IO_ERROR;
        for (uint32_t at = 0; at < usable;)
        {
            uint8_t *e = block + at;
            uint32_t length = u16(e + 4);
            if (length < 8 || at + length > usable)
                break;
            uint32_t used = u32(e) ? entry_need(e[6]) : 0;
            if (length - used >= need)
            {
                if (used)
                {
                    put16(e + 4, used);
                    e += used;
                }
                put_entry(e, inode, length - used, name, type);
                dir_seal(dir, block);
                touch(block);
                return FAT32_OK;
            }
            at += length;
        }
    }
    /* a new block at the end */
    uint32_t physical, got;
    if ((result = allocate_run(1, (dir->number - 1) / v->inodes_per_group, &physical, &got)) != FAT32_OK)
        return result;
    uint8_t *block = get_new(physical);
    if (!block)
        return FAT32_IO_ERROR;
    put_entry(block, inode, usable, name, type);
    dir_seal(dir, block);
    touch(block);
    if ((result = append_block(dir, blocks, physical)) != FAT32_OK)
    {
        forget_blocks(physical, 1);
        (void)change_blocks(physical, 1, false);
        return result;
    }
    set_size(dir, (blocks + 1) * v->block_size);
    add_sectors(dir, 1);
    stamp(dir, true);
    return inode_write(dir);
}

static fat32_result_t dir_remove(inode_t *dir, const dirent_t *entry)
{
    if (flags_of(dir) & FLAG_INLINE)
        return FAT32_UNSUPPORTED;
    fat32_result_t result = unindex(dir);
    if (result != FAT32_OK)
        return result;
    uint8_t *block = get(entry->block);
    if (!block)
        return FAT32_IO_ERROR;
    uint8_t *e = block + entry->offset;
    if (entry->offset == 0 || entry->previous == entry->offset)
        put32(e, 0);
    else
    {
        uint8_t *before = block + entry->previous;
        put16(before + 4, u16(before + 4) + u16(e + 4));
    }
    dir_seal(dir, block);
    touch(block);
    stamp(dir, true);
    return inode_write(dir);
}

/* ---- The calls ---- */

static void use(void *state)
{
    v = state;
}

static void describe(const inode_t *inode, const char *name, fs_entry_t *e)
{
    fs_zero(e, sizeof(*e));
    fs_copy_text(e->name, name, sizeof(e->name));
    fs_make_alias(e->name, e->alias);
    uint16_t mode = mode_of(inode);
    e->mode = mode & 0777;
    if ((mode & S_IFMT) == S_IFDIR)
        e->flags |= FS_ENTRY_DIRECTORY;
    else if ((mode & S_IFMT) == S_IFLNK)
        e->flags |= FS_ENTRY_LINK;
    if (!(mode & 0200))
        e->flags |= FS_ENTRY_READ_ONLY;
    if (name[0] == '.')
        e->flags |= FS_ENTRY_HIDDEN;
    if (!(e->flags & FS_ENTRY_DIRECTORY))
    {
        e->size = size_of(inode);
        e->size_high = size_high(inode);
    }
    e->modified = u32(inode->raw + 0x10);
    e->id = inode->number;
    e->owner = u16(inode->raw + 2);
    e->group = u16(inode->raw + 0x18);
}

static fat32_result_t e4_stat(void *state, const char *path, fs_entry_t *entry)
{
    use(state);
    static found_t f;
    fat32_result_t result = lookup(path, &f);
    if (result == FAT32_OK)
        describe(&f.inode, f.root ? "/" : f.entry.name, entry);
    return result;
}

typedef struct
{
    fs_visit_t visit;
    void *context;
    fat32_result_t result;
} list_t;

static bool list_visit(void *context, const dirent_t *entry)
{
    list_t *l = context;
    if (fs_same_bytes(entry->name, ".") || fs_same_bytes(entry->name, ".."))
        return true;
    static inode_t inode;
    static fs_entry_t e;
    static dirent_t copy;
    copy = *entry;
    if ((l->result = inode_read(copy.inode, &inode)) != FAT32_OK)
        return false;
    describe(&inode, copy.name, &e);
    return l->visit(l->context, &e);
}

static fat32_result_t e4_list(void *state, const char *path, fs_visit_t visit, void *context)
{
    use(state);
    static found_t f;
    fat32_result_t result = lookup(path, &f);
    if (result != FAT32_OK)
        return result;
    if (!is_directory(&f.inode))
        return FAT32_NOT_DIRECTORY;
    list_t l = {visit, context, FAT32_OK};
    static inode_t dir;
    dir = f.inode;
    result = dir_walk(&dir, list_visit, &l);
    return result == FAT32_OK ? l.result : result;
}

static fat32_result_t e4_read(void *state, const char *path, uint32_t offset, uint8_t *buffer, uint32_t capacity,
                              uint32_t *count)
{
    use(state);
    static found_t f;
    *count = 0;
    fat32_result_t result = lookup(path, &f);
    if (result != FAT32_OK)
        return result;
    if (is_directory(&f.inode))
        return FAT32_IS_DIRECTORY;
    if (u32(f.inode.raw + 0x20) & 0x800u)
        return FAT32_UNSUPPORTED; /* encrypted */
    uint32_t size = size_high(&f.inode) ? 0xFFFFFFFFu : size_of(&f.inode);
    if ((mode_of(&f.inode) & S_IFMT) == S_IFLNK && size < 60 && !u32(f.inode.raw + 0x1C))
    {
        /* the target of a fast link */
        for (uint32_t i = 0; offset + i < size && i < capacity; ++i, ++*count)
            buffer[i] = f.inode.raw[0x28 + offset + i];
        return FAT32_OK;
    }
    if (offset >= size || !capacity)
        return FAT32_OK;
    uint32_t length = size - offset < capacity ? size - offset : capacity;
    result = read_range(&f.inode, offset, buffer, length);
    if (result == FAT32_OK)
        *count = length;
    return result;
}

typedef struct
{
    inode_t parent;
    char name[FS_NAME_CAPACITY];
    find_t existing;
} place_t;

static fat32_result_t prepare(const char *path, place_t *place)
{
    char parent[FS_PATH_CAPACITY];
    fat32_result_t result = fs_split(path, parent, place->name);
    if (result != FAT32_OK)
        return result;
    if (fs_length(place->name) > 255 || !fs_valid_name(place->name))
        return FAT32_INVALID_NAME;
    static found_t f;
    if ((result = lookup(parent, &f)) != FAT32_OK)
        return result;
    if (!is_directory(&f.inode))
        return FAT32_NOT_DIRECTORY;
    place->parent = f.inode;
    return dir_find(&place->parent, place->name, &place->existing);
}

static void new_inode(inode_t *inode, uint32_t number, uint16_t mode)
{
    fs_zero(inode->raw, MAX_INODE);
    inode->number = number;
    put16(inode->raw, mode);
    uint32_t now = fs_now();
    put32(inode->raw + 0x08, now);
    put32(inode->raw + 0x0C, now);
    put32(inode->raw + 0x10, now);
    put16(inode->raw + 0x1A, 1);
    put32(inode->raw + 0x64, now ^ (number * 2654435761u));
    if (v->inode_size > 128)
    {
        uint16_t extra = u16(v->sb + 0x15E);
        if (extra < 32 || extra > v->inode_size - 128)
            extra = v->inode_size - 128 >= 32 ? 32 : (uint16_t)(v->inode_size - 128);
        put16(inode->raw + 0x80, extra);
        if (extra >= 0x94 - 0x80)
            put32(inode->raw + 0x90, now);
    }
    uint8_t *h = inode->raw + 0x28;
    put32(inode->raw + 0x20, FLAG_EXTENTS);
    put16(h, EXTENT_MAGIC);
    put16(h + 4, 4);
}

/* A new file with its data already in runs */
static fat32_result_t make_file(place_t *place, uint32_t size, unsigned count, uint32_t leaf)
{
    uint32_t number;
    fat32_result_t result = allocate_inode(false, place->parent.number, &number);
    if (result != FAT32_OK)
        return result;
    static inode_t inode;
    new_inode(&inode, number, S_IFREG | 0644);
    set_size(&inode, size);
    uint32_t blocks = 0;
    for (unsigned i = 0; i < count; ++i)
        blocks += runs[i].length;
    add_sectors(&inode, (int32_t)(blocks + (leaf ? 1 : 0)));
    if ((result = build_tree(&inode, runs, count, leaf)) == FAT32_OK)
        result = inode_write(&inode);
    if (result == FAT32_OK)
        result = dir_add(&place->parent, place->name, number, 1);
    if (result != FAT32_OK)
        (void)release_inode(number, false);
    return result;
}

static fat32_result_t writable(void)
{
    return mark_dirty();
}

static fat32_result_t e4_create(void *state, const char *path)
{
    use(state);
    static place_t place;
    fat32_result_t result = prepare(path, &place);
    if (result != FAT32_OK)
        return finish(result);
    if (place.existing.present)
        return finish(place.existing.found.type == 2 ? FAT32_IS_DIRECTORY : FAT32_OK);
    if ((result = writable()) != FAT32_OK)
        return finish(result);
    return finish(make_file(&place, 0, 0, 0));
}

static fat32_result_t e4_write(void *state, const char *path, const uint8_t *data, uint32_t size)
{
    use(state);
    static place_t place;
    fat32_result_t result = prepare(path, &place);
    if (result != FAT32_OK)
        return finish(result);
    static inode_t old;
    if (place.existing.present)
    {
        if ((result = inode_read(place.existing.found.inode, &old)) != FAT32_OK)
            return finish(result);
        if ((mode_of(&old) & S_IFMT) != S_IFREG)
            return finish(is_directory(&old) ? FAT32_IS_DIRECTORY : FAT32_UNSUPPORTED);
        if (!(mode_of(&old) & 0200))
            return finish(FAT32_PERMISSION);
    }
    if ((result = writable()) != FAT32_OK)
        return finish(result);
    unsigned count;
    uint32_t leaf;
    uint32_t near = place.existing.present ? old.number : place.parent.number;
    result = allocate_data(size, near, &count, &leaf);
    if (result == FAT32_OK)
        result = write_runs(data, size, count);
    if (result == FAT32_OK)
        result = settle(FAT32_OK);
    if (result != FAT32_OK)
    {
        (void)release_runs(count, leaf);
        return finish(result);
    }
    if (!place.existing.present)
    {
        result = make_file(&place, size, count, leaf);
        if (result != FAT32_OK)
            (void)release_runs(count, leaf);
        return finish(result);
    }
    /* the new blocks go into the inode, then the old ones are freed */
    static inode_t updated;
    updated = old;
    put32(updated.raw + 0x1C, 0);
    put16(updated.raw + 0x74, 0);
    put32(updated.raw + 0x20, flags_of(&updated) & ~FLAG_HUGE_FILE);
    uint32_t blocks = 0;
    for (unsigned i = 0; i < count; ++i)
        blocks += runs[i].length;
    add_sectors(&updated, (int32_t)(blocks + (leaf ? 1 : 0)));
    set_size(&updated, size);
    stamp(&updated, true);
    if ((result = build_tree(&updated, runs, count, leaf)) == FAT32_OK)
        result = inode_write(&updated);
    if (result == FAT32_OK)
        result = settle(FAT32_OK);
    if (result != FAT32_OK)
    {
        (void)release_runs(count, leaf);
        return finish(result);
    }
    return finish(free_blocks_of(&old));
}

static fat32_result_t e4_write_stream(void *state, const char *path, uint32_t size, fs_reader_t read, void *context)
{
    ext4_t *self = state;
    use(self);
    static place_t place;
    fat32_result_t result = prepare(path, &place);
    if (result == FAT32_OK && place.existing.present)
        result = FAT32_EXISTS;
    if (result == FAT32_OK)
        result = writable();
    static run_t stream_runs[MAX_RUNS];
    unsigned count = 0;
    uint32_t leaf = 0;
    if (result == FAT32_OK)
        result = allocate_data(size, place.parent.number, &count, &leaf);
    if (result == FAT32_OK)
        result = settle(FAT32_OK);
    if (result != FAT32_OK)
    {
        if (count)
            (void)release_runs(count, leaf);
        return finish(result);
    }
    fs_copy(stream_runs, runs, count * sizeof(run_t));
    uint8_t *incoming = fs_stream_take();
    use(self);
    for (unsigned i = 0; i < count && result == FAT32_OK; ++i)
    {
        uint32_t per = FS_STREAM_SIZE / v->block_size;
        for (uint32_t done = 0; done < stream_runs[i].length && result == FAT32_OK;)
        {
            uint32_t blocks = stream_runs[i].length - done < per ? stream_runs[i].length - done : per;
            uint32_t from = (stream_runs[i].logical + done) * v->block_size;
            uint32_t bytes = blocks * v->block_size;
            uint32_t real = size - from < bytes ? size - from : bytes;
            fat32_unlock();
            result = read(context, from, incoming, real);
            fat32_lock();
            use(self);
            if (result != FAT32_OK)
                break;
            fs_zero(incoming + real, bytes - real);
            forget_blocks(stream_runs[i].physical + done, blocks);
            if (!fs_write(v->disk, v->start + (stream_runs[i].physical + done) * v->spb, blocks * v->spb, incoming))
                result = FAT32_IO_ERROR;
            done += blocks;
        }
    }
    fs_stream_give();
    fs_copy(runs, stream_runs, count * sizeof(run_t));
    if (result == FAT32_OK)
        result = settle(prepare(path, &place));
    if (result == FAT32_OK && place.existing.present)
        result = FAT32_EXISTS;
    if (result == FAT32_OK)
        result = make_file(&place, size, count, leaf);
    if (result != FAT32_OK)
    {
        fs_copy(runs, stream_runs, count * sizeof(run_t));
        (void)release_runs(count, leaf);
    }
    return finish(result);
}

static fat32_result_t e4_make_directory(void *state, const char *path)
{
    use(state);
    static place_t place;
    fat32_result_t result = prepare(path, &place);
    if (result != FAT32_OK)
        return finish(result);
    if (place.existing.present)
        return finish(FAT32_EXISTS);
    if ((result = writable()) != FAT32_OK)
        return finish(result);
    uint32_t number, block, got;
    if ((result = allocate_inode(true, place.parent.number, &number)) != FAT32_OK)
        return finish(result);
    if ((result = allocate_run(1, (number - 1) / v->inodes_per_group, &block, &got)) != FAT32_OK)
    {
        (void)release_inode(number, true);
        return finish(result);
    }
    static inode_t dir;
    new_inode(&dir, number, S_IFDIR | 0755);
    put16(dir.raw + 0x1A, 2);
    set_size(&dir, v->block_size);
    add_sectors(&dir, 1);
    run_t r = {0, block, 1};
    (void)build_tree(&dir, &r, 1, 0);
    uint8_t *data = get_new(block);
    if (!data)
        return finish(FAT32_IO_ERROR);
    put_entry(data, number, 12, ".", 2);
    put_entry(data + 12, place.parent.number, v->block_size - 12 - tail_size(), "..", 2);
    dir_seal(&dir, data);
    touch(data);
    result = inode_write(&dir);
    if (result == FAT32_OK)
        result = dir_add(&place.parent, place.name, number, 2);
    if (result == FAT32_OK)
    {
        /* the parent gets a link from ".." */
        static inode_t parent;
        if ((result = inode_read(place.parent.number, &parent)) == FAT32_OK)
        {
            uint16_t links = u16(parent.raw + 0x1A);
            if (links > 1 && links < 64999)
                put16(parent.raw + 0x1A, links + 1);
            result = inode_write(&parent);
        }
    }
    else
    {
        (void)change_blocks(block, 1, false);
        (void)release_inode(number, true);
    }
    return finish(result);
}

typedef struct
{
    bool empty;
} empty_t;

static bool empty_visit(void *context, const dirent_t *entry)
{
    empty_t *e = context;
    if (fs_same_bytes(entry->name, ".") || fs_same_bytes(entry->name, ".."))
        return true;
    e->empty = false;
    return false;
}

static fat32_result_t e4_remove(void *state, const char *path, bool directory)
{
    use(state);
    static found_t f;
    fat32_result_t result = lookup(path, &f);
    if (result != FAT32_OK)
        return finish(result);
    if (f.root)
        return finish(FAT32_INVALID_NAME);
    bool is_dir = is_directory(&f.inode);
    if (is_dir != directory)
        return finish(is_dir ? FAT32_IS_DIRECTORY : FAT32_NOT_DIRECTORY);
    if (is_dir)
    {
        empty_t e = {true};
        if ((result = dir_walk(&f.inode, empty_visit, &e)) != FAT32_OK)
            return finish(result);
        if (!e.empty)
            return finish(FAT32_NOT_EMPTY);
    }
    if ((result = writable()) != FAT32_OK)
        return finish(result);
    static inode_t parent;
    parent = f.parent;
    if ((result = dir_remove(&parent, &f.entry)) != FAT32_OK)
        return finish(result);
    uint16_t links = u16(f.inode.raw + 0x1A);
    if (is_dir || links <= 1)
    {
        if (is_dir)
        {
            if ((result = inode_read(parent.number, &parent)) != FAT32_OK)
                return finish(result);
            uint16_t parent_links = u16(parent.raw + 0x1A);
            if (parent_links > 2)
                put16(parent.raw + 0x1A, parent_links - 1);
            if ((result = inode_write(&parent)) != FAT32_OK)
                return finish(result);
        }
        if ((result = settle(FAT32_OK)) != FAT32_OK)
            return finish(result);
        if ((result = free_blocks_of(&f.inode)) != FAT32_OK)
            return finish(result);
        put16(f.inode.raw + 0x1A, 0);
        put32(f.inode.raw + 0x14, fs_now() ? fs_now() : 1);
        if ((result = inode_write(&f.inode)) != FAT32_OK)
            return finish(result);
        return finish(release_inode(f.inode.number, is_dir));
    }
    put16(f.inode.raw + 0x1A, links - 1);
    stamp(&f.inode, false);
    return finish(inode_write(&f.inode));
}

static bool inside(const char *path, const char *folder)
{
    while (*path && *folder && *path == *folder)
    {
        ++path;
        ++folder;
    }
    return !*folder && (*path == '/' || !*path);
}

static fat32_result_t e4_move(void *state, const char *source, const char *destination)
{
    use(state);
    static found_t from;
    fat32_result_t result = lookup(source, &from);
    if (result != FAT32_OK)
        return finish(result);
    if (from.root)
        return finish(FAT32_INVALID_NAME);
    bool is_dir = is_directory(&from.inode);
    if (is_dir && inside(destination, source))
        return finish(fs_same_bytes(destination, source) ? FAT32_OK : FAT32_INVALID_NAME);
    static place_t place;
    if ((result = prepare(destination, &place)) != FAT32_OK)
        return finish(result);
    if (place.existing.present)
        return finish(place.existing.found.inode == from.inode.number ? FAT32_OK : FAT32_EXISTS);
    if ((result = writable()) != FAT32_OK)
        return finish(result);
    if ((result = dir_add(&place.parent, place.name, from.inode.number, type_byte(mode_of(&from.inode)))) != FAT32_OK)
        return finish(result);
    if ((result = settle(FAT32_OK)) != FAT32_OK)
        return finish(result);
    /* the source entry again: adding may have changed its folder (the same one) */
    if ((result = lookup(source, &from)) != FAT32_OK)
        return finish(result);
    static inode_t old_parent;
    old_parent = from.parent;
    if ((result = dir_remove(&old_parent, &from.entry)) != FAT32_OK)
        return finish(result);
    if (is_dir && old_parent.number != place.parent.number)
    {
        /* ".." points to the new parent, which gets the link */
        static inode_t moved;
        if ((result = inode_read(from.inode.number, &moved)) != FAT32_OK)
            return finish(result);
        uint32_t physical, run;
        if ((result = map_block(&moved, 0, &physical, &run)) != FAT32_OK || !physical)
            return finish(result != FAT32_OK ? result : FAT32_BAD_VOLUME);
        uint8_t *block = get(physical);
        if (!block)
            return finish(FAT32_IO_ERROR);
        uint32_t dot = u16(block + 4);
        if (dot >= v->block_size - 8 || block[dot + 6] != 2 || block[dot + 8] != '.' || block[dot + 9] != '.')
            return finish(FAT32_BAD_VOLUME);
        put32(block + dot, place.parent.number);
        dir_seal(&moved, block);
        touch(block);
        static inode_t parent;
        if ((result = inode_read(old_parent.number, &parent)) != FAT32_OK)
            return finish(result);
        if (u16(parent.raw + 0x1A) > 2)
            put16(parent.raw + 0x1A, u16(parent.raw + 0x1A) - 1);
        if ((result = inode_write(&parent)) != FAT32_OK)
            return finish(result);
        if ((result = inode_read(place.parent.number, &parent)) != FAT32_OK)
            return finish(result);
        uint16_t links = u16(parent.raw + 0x1A);
        if (links > 1 && links < 64999)
            put16(parent.raw + 0x1A, links + 1);
        result = inode_write(&parent);
    }
    return finish(result);
}

static fat32_result_t e4_set_mode(void *state, const char *path, uint16_t mode)
{
    use(state);
    static found_t f;
    fat32_result_t result = lookup(path, &f);
    if (result != FAT32_OK)
        return result;
    put16(f.inode.raw, (mode_of(&f.inode) & S_IFMT) | (mode & 07777));
    stamp(&f.inode, false);
    return finish(inode_write(&f.inode));
}

static fat32_result_t e4_sync(void *state)
{
    use(state);
    return finish(FAT32_OK);
}

/* ---- Journal recovery (jbd2) ----
   What Linux does at mount or e2fsck before its first pass: the transactions that reached
   their commit block are written to their places, except blocks a later revoke record
   withdrew; then the journal is marked empty and the superblock no longer asks for recovery.
   Three passes over the log as in jbd2: find the last committed transaction, collect the
   revokes, replay. Kept simple and safe: journals in the inode of the volume only (no
   external journal device), no fast commits, no asynchronous commits (their commit blocks may
   precede the data), checksums (v2, v3) are not verified but their layouts are read. Anything
   else, or more than JOURNAL_REVOKES revoke records, leaves the volume read-only as before.
   The journal's big-endian numbers use be32. */
#define JBD_MAGIC 0xC03B3998u
#define JBD_DESCRIPTOR 1u
#define JBD_COMMIT 2u
#define JBD_SUPER_V1 3u
#define JBD_SUPER_V2 4u
#define JBD_REVOKE 5u
#define JBD_REVOKE_FEATURE 0x1u
#define JBD_64BIT 0x2u
#define JBD_ASYNC_COMMIT 0x4u
#define JBD_CSUM_V2 0x8u
#define JBD_CSUM_V3 0x10u
#define JBD_KNOWN (JBD_REVOKE_FEATURE | JBD_64BIT | JBD_CSUM_V2 | JBD_CSUM_V3)
#define JBD_ESCAPE 1u
#define JBD_SAME_UUID 2u
#define JBD_LAST_TAG 8u
#define JOURNAL_REVOKES 2048u

typedef struct
{
    inode_t inode;
    uint32_t first, size; /* log blocks first .. size - 1 */
    uint32_t features;
    uint32_t tag_bytes;
    uint32_t tail; /* bytes at the end of a descriptor block: its checksum */
    uint32_t revoked[JOURNAL_REVOKES];
    uint32_t revoked_in[JOURNAL_REVOKES]; /* sequence of the latest revoke of that block */
    uint32_t revokes;
    uint32_t replayed;
} journal_t;

static journal_t journal;
static ext4_t checked; /* the volume e4_check looks at; it never replays */
static uint8_t journal_block[MAX_BLOCK];
static uint8_t journal_data[MAX_BLOCK];

static uint32_t be32(const uint8_t *b)
{
    return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
}

static void put_be32(uint8_t *b, uint32_t value)
{
    b[0] = (uint8_t)(value >> 24);
    b[1] = (uint8_t)(value >> 16);
    b[2] = (uint8_t)(value >> 8);
    b[3] = (uint8_t)value;
}

/* Block number of the volume (straight on the disk: the superblock may be among them) */
static bool raw_block(uint32_t block, void *buffer, bool write)
{
    if (block >= v->blocks)
        return false;
    return write ? fs_write(v->disk, v->start + block * v->spb, v->spb, buffer)
                 : fs_read(v->disk, v->start + block * v->spb, v->spb, buffer);
}

static bool journal_io(uint32_t logical, uint8_t *buffer, bool write)
{
    uint32_t physical, run;
    return map_block(&journal.inode, logical, &physical, &run) == FAT32_OK && physical &&
           raw_block(physical, buffer, write);
}

static uint32_t journal_next(uint32_t block)
{
    return ++block >= journal.size ? journal.first : block;
}

/* The tags of the descriptor in journal_block: calls visit(target block, flags) in order.
   Returns how many data blocks follow it, or -1 when a tag is malformed. */
typedef bool (*tag_visit_t)(uint32_t target, uint32_t flags, uint32_t log_block, uint32_t sequence);

static int32_t journal_tags(uint32_t log_block, uint32_t sequence, tag_visit_t visit)
{
    uint32_t at = 12u, end = v->block_size - journal.tail;
    int32_t count = 0;
    while (at + journal.tag_bytes <= end)
    {
        const uint8_t *tag = journal_block + at;
        uint32_t target = be32(tag);
        uint32_t flags = (journal.features & JBD_CSUM_V3) ? be32(tag + 4) : (uint32_t)(tag[6] << 8 | tag[7]);
        uint32_t high = (journal.features & JBD_64BIT) ? be32(tag + 8) : 0;
        if (high)
            return -1; /* beyond 2^32 blocks: not a volume this driver mounts */
        log_block = journal_next(log_block);
        if (visit && !visit(target, flags, log_block, sequence))
            return -1;
        ++count;
        at += journal.tag_bytes + ((flags & JBD_SAME_UUID) ? 0u : 16u);
        if (flags & JBD_LAST_TAG)
            break;
    }
    return count;
}

static bool revoked(uint32_t block, uint32_t sequence)
{
    for (uint32_t i = 0; i < journal.revokes; ++i)
        if (journal.revoked[i] == block)
            return (int32_t)(journal.revoked_in[i] - sequence) >= 0;
    return false;
}

static bool replay_tag(uint32_t target, uint32_t flags, uint32_t log_block, uint32_t sequence)
{
    if (revoked(target, sequence))
        return true;
    if (!journal_io(log_block, journal_data, false))
        return false;
    if (flags & JBD_ESCAPE)
        put_be32(journal_data, JBD_MAGIC);
    ++journal.replayed;
    return raw_block(target, journal_data, true);
}

/* The revoke block in journal_block, of a transaction with sequence */
static bool collect_revokes(uint32_t sequence)
{
    uint32_t used = be32(journal_block + 12), width = (journal.features & JBD_64BIT) ? 8u : 4u;
    if (used > v->block_size || used < 16u)
        return false;
    for (uint32_t at = 16u; at + width <= used; at += width)
    {
        if (width == 8u && be32(journal_block + at))
            return false;
        uint32_t block = be32(journal_block + at + width - 4u);
        uint32_t i = 0;
        while (i < journal.revokes && journal.revoked[i] != block)
            ++i;
        if (i == journal.revokes)
        {
            if (journal.revokes == JOURNAL_REVOKES)
                return false;
            journal.revoked[journal.revokes++] = block;
            journal.revoked_in[i] = sequence;
        }
        else if ((int32_t)(sequence - journal.revoked_in[i]) > 0)
            journal.revoked_in[i] = sequence;
    }
    return true;
}

/* One walk over the log from start: pass 0 finds the end (the first sequence without a
   commit), pass 1 collects revokes and pass 2 replays, both only before end. */
static bool journal_pass(unsigned pass, uint32_t start, uint32_t sequence, uint32_t *end)
{
    uint32_t block = start;
    for (uint32_t guard = 0; guard < journal.size; ++guard)
    {
        if (pass && sequence == *end)
            return true;
        if (!journal_io(block, journal_block, false))
            return false;
        if (be32(journal_block) != JBD_MAGIC || be32(journal_block + 8) != sequence)
            break; /* the end of the log */
        uint32_t type = be32(journal_block + 4);
        if (type == JBD_DESCRIPTOR)
        {
            int32_t count = journal_tags(block, sequence, pass == 2 ? replay_tag : 0);
            if (count < 0)
                return false;
            for (int32_t i = 0; i <= count; ++i)
                block = journal_next(block);
            continue;
        }
        if (type == JBD_COMMIT)
        {
            ++sequence;
            if (!pass)
                *end = sequence;
        }
        else if (type == JBD_REVOKE)
        {
            if (pass == 1 && !collect_revokes(sequence))
                return false;
        }
        else
            break;
        block = journal_next(block);
    }
    return !pass || sequence == *end;
}

static bool journal_replay(void)
{
    uint32_t number = u32(v->sb + 0xE0);
    if (!number || (v->incompat & INCOMPAT_JOURNAL_DEV) || inode_read(number, &journal.inode) != FAT32_OK)
        return false;
    static uint8_t super[MAX_BLOCK];
    if (!journal_io(0, super, false) || be32(super) != JBD_MAGIC)
        return false;
    uint32_t kind = be32(super + 4);
    if ((kind != JBD_SUPER_V1 && kind != JBD_SUPER_V2) || be32(super + 0x0C) != v->block_size)
        return false;
    journal.size = be32(super + 0x10);
    journal.first = be32(super + 0x14);
    uint32_t sequence = be32(super + 0x18), start = be32(super + 0x1C);
    journal.features = kind == JBD_SUPER_V2 ? be32(super + 0x28) : 0;
    uint64_t bytes = (uint64_t)size_high(&journal.inode) << 32 | size_of(&journal.inode);
    if ((journal.features & ~JBD_KNOWN) || !journal.first || journal.first >= journal.size ||
        journal.size > bytes / v->block_size)
        return false;
    bool sums = (journal.features & (JBD_CSUM_V2 | JBD_CSUM_V3)) != 0;
    journal.tag_bytes = (journal.features & JBD_CSUM_V3) ? 16u
                        : 8u + ((journal.features & JBD_64BIT) ? 4u : 0u) + ((journal.features & JBD_CSUM_V2) ? 2u : 0u);
    journal.tail = sums ? 4u : 0u;
    journal.revokes = journal.replayed = 0;
    uint32_t end = sequence;
    if (start)
    {
        if (start < journal.first || start >= journal.size || !journal_pass(0, start, sequence, &end) ||
            !journal_pass(1, start, sequence, &end) || !journal_pass(2, start, sequence, &end) ||
            !fs_flush(v->disk))
            return false;
        /* the journal is empty now; the next transaction gets the next number */
        put_be32(super + 0x18, end);
        put_be32(super + 0x1C, 0);
        if (sums)
        {
            put_be32(super + 0xFC, 0);
            put_be32(super + 0xFC, crc(0xFFFFFFFFu, super, 1024));
        }
        if (!journal_io(0, super, true) || !fs_flush(v->disk))
            return false;
    }
    /* the superblock may have come back from the journal: read it again, then clear the flag */
    static uint8_t two[2 * SECTOR];
    if (!fs_read(v->disk, v->start + 2, 2, two) || u16(two + 0x38) != 0xEF53)
        return false;
    fs_copy(v->sb, two, 1024);
    put32(v->sb + 0x60, u32(v->sb + 0x60) & ~INCOMPAT_RECOVER);
    v->incompat &= ~INCOMPAT_RECOVER;
    if (v->csum)
        put32(v->sb + 0x3FC, crc(0xFFFFFFFFu, v->sb, 0x3FC));
    fs_copy(two, v->sb, sizeof(two));
    if (!fs_write(v->disk, v->start + 2, 2, two) || !fs_flush(v->disk))
        return false;
    console_print("ext4: journal recovered: ");
    console_print_u32(end - sequence);
    console_print(" transactions, ");
    console_print_u32(journal.replayed);
    console_print(" blocks written back\n");
    return true;
}

static bool e4_mount(void *state, unsigned disk, uint32_t start, uint32_t count, bool *read_only, uint8_t *reason)
{
    ext4_t *e = state;
    static uint8_t two[2 * SECTOR];
    if (count < 8 || !fs_read(disk, start + 2, 2, two))
        return false;
    const uint8_t *sb = two;
    if (u16(sb + 0x38) != 0xEF53)
        return false;
    uint32_t log = u32(sb + 0x18);
    if (log > 2)
        return false;
    fs_zero(e, sizeof(*e));
    fs_copy(e->sb, sb, 1024);
    e->disk = disk;
    e->start = start;
    e->block_size = 1024u << log;
    e->spb = e->block_size / SECTOR;
    e->blocks = u32(sb + 0x04);
    e->first_data_block = u32(sb + 0x14);
    e->blocks_per_group = u32(sb + 0x20);
    e->inodes_per_group = u32(sb + 0x28);
    bool revision = u32(sb + 0x4C) >= 1;
    e->inode_size = revision ? u16(sb + 0x58) : 128;
    e->first_inode = revision ? u32(sb + 0x54) : 11;
    e->compat = u32(sb + 0x5C);
    e->incompat = revision ? u32(sb + 0x60) : 0;
    e->ro_compat = revision ? u32(sb + 0x64) : 0;
    e->desc_size = (e->incompat & INCOMPAT_64BIT) ? u16(sb + 0xFE) : 32;
    e->first_meta_bg = u32(sb + 0x104);
    e->reserved_gdt = (e->compat & 0x10) ? u16(sb + 0xCE) : 0;
    e->backup_groups[0] = u32(sb + 0x24C);
    e->backup_groups[1] = u32(sb + 0x250);
    if (!e->blocks_per_group || !e->inodes_per_group || e->blocks_per_group > e->block_size * 8 ||
        e->inodes_per_group > e->block_size * 8 || e->inode_size < 128 || e->inode_size > MAX_INODE ||
        (e->inode_size & (e->inode_size - 1)) || e->desc_size < 32 || e->desc_size > 1024 ||
        (e->desc_size & (e->desc_size - 1)) || e->blocks <= e->first_data_block)
        return false;
    if (((uint64_t)e->blocks * e->spb) > count)
        return false;
    if ((e->incompat & INCOMPAT_64BIT) && (u32(sb + 0x150) || u32(sb + 0x158)))
        return false; /* more than 2^32 blocks */
    if (e->incompat & ~INCOMPAT_READABLE)
        return false;
    e->groups = (e->blocks - e->first_data_block + e->blocks_per_group - 1) / e->blocks_per_group;
    e->csum = (e->ro_compat & RO_METADATA_CSUM) != 0;
    e->gdt_csum = !e->csum && (e->ro_compat & RO_GDT_CSUM);
    e->seed = (e->incompat & INCOMPAT_CSUM_SEED) ? u32(sb + 0x270) : crc(0xFFFFFFFFu, sb + 0x68, 16);
    if (e->csum && crc(0xFFFFFFFFu, sb, 0x3FC) != u32(sb + 0x3FC))
        return false;
    bool extents = (e->incompat & INCOMPAT_EXTENTS) != 0;
    e->type = extents || (e->incompat & (INCOMPAT_FLEX_BG | INCOMPAT_64BIT)) || e->csum ? FS_TYPE_EXT4
              : (e->compat & 4)                                                       ? FS_TYPE_EXT3
                                                                                      : FS_TYPE_EXT2;
    forget_volume(e);
    v = e;
    /* the root must be a folder */
    static inode_t root;
    if (inode_read(ROOT_INODE, &root) != FAT32_OK || !is_directory(&root))
        return false;
    /* A read-write mount replays a journal Linux left behind, then mounts what it wrote. */
    static bool replaying;
    if ((e->incompat & INCOMPAT_RECOVER) && !*read_only && state != &checked && !replaying)
    {
        replaying = true;
        bool replayed = journal_replay();
        forget_volume(e);
        replaying = false;
        if (replayed)
            return e4_mount(state, disk, start, count, read_only, reason);
    }
    if (e->incompat & INCOMPAT_RECOVER)
        *read_only = true, *reason = FS_READ_ONLY_JOURNAL;
    else if ((e->incompat & ~INCOMPAT_WRITABLE) || (e->ro_compat & ~RO_WRITABLE) || !extents ||
             e->block_size > MAX_BLOCK || e->blocks_per_group != u32(sb + 0x24))
        *read_only = true, *reason = FS_READ_ONLY_FEATURES;
    else if (!(u16(sb + 0x3A) & 1) || (u16(sb + 0x3A) & 2) || u32(sb + 0xE8))
        *read_only = true, *reason = FS_READ_ONLY_DIRTY;
    return true;
}

static void e4_unmount(void *state)
{
    use(state);
    (void)settle(FAT32_OK);
    forget_volume(v);
}

static void e4_info(void *state, fs_volume_t *volume)
{
    use(state);
    volume->type = v->type;
    char label[17];
    fs_copy(label, v->sb + 0x78, 16);
    label[16] = '\0';
    fs_copy_text(volume->label, label, sizeof(volume->label));
    volume->cluster_size = v->block_size;
    volume->total_kib = v->blocks * (v->block_size / 1024);
    volume->free_kib = sb_free_blocks() * (v->block_size / 1024);
}

static uint32_t count_clear(const uint8_t *bitmap, uint32_t bits)
{
    uint32_t free = 0;
    for (uint32_t i = 0; i < bits; ++i)
        free += !((bitmap[i / 8] >> (i % 8)) & 1);
    return free;
}

static fat32_result_t e4_check(unsigned disk, uint32_t start, uint32_t count, bool repair,
                               void (*report)(const char *line), uint32_t *problems)
{
    bool read_only = false;
    uint8_t reason = 0;
    if (!e4_mount(&checked, disk, start, count, &read_only, &reason))
        return FAT32_UNSUPPORTED;
    use(&checked);
    uint32_t found = 0;
    if (reason == FS_READ_ONLY_JOURNAL || reason == FS_READ_ONLY_FEATURES)
    {
        fs_say(report, reason == FS_READ_ONLY_JOURNAL ? "The journal waits for recovery; use e2fsck on Linux."
                                                      : "Features this check does not know; use e2fsck on Linux.",
               0, 0, false);
        forget_volume(v);
        *problems = 1;
        return FAT32_OK;
    }
    uint32_t free_blocks = 0, free_inodes = 0, bad_counts = 0, bad_sums = 0;
    for (uint32_t g = 0; g < v->groups; ++g)
    {
        uint8_t *d = desc(g);
        if (!d)
            break;
        uint8_t saved[64];
        fs_copy(saved, d, v->desc_size < 64 ? v->desc_size : 64);
        uint16_t flags = u16(d + 0x12);
        uint32_t blocks_free = desc_free_blocks(d), inodes_free = desc_free_inodes(d);
        if (!(flags & BG_BLOCK_UNINIT))
        {
            uint8_t *bitmap = get(desc_block_bitmap(d));
            if (!bitmap)
                break;
            uint32_t real = count_clear(bitmap, group_blocks(g));
            d = desc(g);
            if (real != blocks_free)
            {
                ++bad_counts;
                if (repair)
                    desc_set16(d, 0x0C, 0x2C, real);
                blocks_free = real;
            }
            if (repair)
                bitmap_seal(d, get(desc_block_bitmap(d)), false);
        }
        if (!(flags & BG_INODE_UNINIT))
        {
            uint8_t *bitmap = get(desc_inode_bitmap(d));
            if (!bitmap)
                break;
            uint32_t real = count_clear(bitmap, v->inodes_per_group);
            d = desc(g);
            if (real != inodes_free)
            {
                ++bad_counts;
                if (repair)
                    desc_set16(d, 0x0E, 0x2E, real);
                inodes_free = real;
            }
            if (repair)
                bitmap_seal(d, get(desc_inode_bitmap(d)), true);
        }
        d = desc(g);
        uint16_t stored = u16(d + 0x1E);
        if (v->csum || v->gdt_csum)
        {
            desc_seal(g, d);
            if (u16(d + 0x1E) != stored)
                ++bad_sums;
            if (!repair)
                fs_copy(d, saved, v->desc_size < 64 ? v->desc_size : 64);
        }
        if (!repair)
            forget_blocks(desc_block(g), 1);
        free_blocks += blocks_free;
        free_inodes += inodes_free;
        fat32_pause();
    }
    if (free_blocks != sb_free_blocks() || free_inodes != u32(v->sb + 0x10))
    {
        fs_say(report, "Free counts of the superblock were wrong", repair ? "; corrected." : ".", 0, false);
        ++found;
        if (repair)
        {
            put32(v->sb + 0x0C, free_blocks);
            put32(v->sb + 0x10, free_inodes);
            v->sb_dirty = true;
        }
    }
    if (bad_counts)
        fs_say(report, "Group counts that did not match their bitmaps: ", repair ? " (corrected)" : 0, bad_counts, true);
    if (bad_sums)
        fs_say(report, "Group checksums that were wrong: ", repair ? " (corrected)" : 0, bad_sums, true);
    found += bad_counts + bad_sums;
    if (reason == FS_READ_ONLY_DIRTY)
    {
        fs_say(report, repair ? "The volume was not unmounted cleanly; marked clean." :
                                "The volume was not unmounted cleanly.", 0, 0, false);
        ++found;
        if (repair)
        {
            put16(v->sb + 0x3A, (u16(v->sb + 0x3A) | 1u) & ~2u);
            v->sb_dirty = true;
        }
    }
    fat32_result_t result = FAT32_OK;
    if (repair)
        result = settle(FAT32_OK);
    else
        forget_volume(v);
    forget_volume(v);
    *problems = found;
    return result;
}

const fs_driver_t ext4_driver = {
    .type_hint = FS_TYPE_EXT4,
    .case_sensitive = true,
    .mount = e4_mount,
    .unmount = e4_unmount,
    .info = e4_info,
    .stat = e4_stat,
    .list = e4_list,
    .read = e4_read,
    .create = e4_create,
    .write = e4_write,
    .write_stream = e4_write_stream,
    .make_directory = e4_make_directory,
    .remove = e4_remove,
    .move = e4_move,
    .copy = 0,
    .set_mode = e4_set_mode,
    .sync = e4_sync,
    .check = e4_check,
};
