#include "fs_driver.h"
#include "ata.h"
#include "scheduler.h"

#include <stddef.h>
#include <stdint.h>

/* exFAT with 512-byte sectors. Files of one run of clusters carry the NoFatChain flag and use no
   FAT entries; others are chained in the FAT. The allocation bitmap tells which clusters are
   used. Changes follow the order of the FAT driver: data first, then the folder entries, then
   the clusters that are no longer used; the volume is marked dirty while changes wait. */

#define SECTOR ATA_SECTOR_SIZE
#define END 0xFFFFFFFFu
#define MAX_SECONDARY 18u
#define MAX_SET (MAX_SECONDARY + 1u)

typedef struct
{
    uint32_t first;
    bool contiguous; /* NoFatChain */
    uint32_t size;   /* bytes, for walking; whole clusters of folders */
    bool root;       /* the root folder: its chain ends it */
} stream_t;

typedef struct exfat
{
    unsigned disk;
    uint32_t start;
    uint32_t fat_lba;
    uint32_t fat_length;
    uint32_t heap_lba;
    uint32_t clusters;
    uint32_t shift; /* sectors per cluster, as a power of two */
    uint32_t cluster_bytes;
    uint32_t root;
    uint32_t bitmap_first;
    uint32_t bitmap_bytes;
    uint32_t upcase_sum;
    uint32_t upcase_first;
    uint32_t upcase_bytes;
    uint16_t volume_flags;
    bool dirty_marked;
    bool free_known;
    uint32_t free;
    uint32_t hint;
    char label[32];
} exfat_t;

_Static_assert(sizeof(exfat_t) <= FS_STATE_SIZE, "exFAT state");

static exfat_t *x;
static uint8_t sector[SECTOR];
static const uint8_t zero_block[SECTOR];

static uint16_t u16(const uint8_t *b)
{
    return (uint16_t)(b[0] | b[1] << 8);
}

static uint32_t u32(const uint8_t *b)
{
    return (uint32_t)u16(b) | (uint32_t)u16(b + 2) << 16;
}

static void put16(uint8_t *b, uint16_t value)
{
    b[0] = (uint8_t)value;
    b[1] = (uint8_t)(value >> 8);
}

static void put32(uint8_t *b, uint32_t value)
{
    put16(b, (uint16_t)value);
    put16(b + 2, (uint16_t)(value >> 16));
}

static bool valid_cluster_of(const exfat_t *volume, uint32_t cluster)
{
    return cluster >= 2 && cluster - 2 < volume->clusters;
}

static bool valid_cluster(uint32_t cluster)
{
    return valid_cluster_of(x, cluster);
}

static uint32_t cluster_lba(uint32_t cluster)
{
    return x->heap_lba + ((cluster - 2) << x->shift);
}

/* ---- Up-case table: one is kept, loaded again when a volume with another one is used ---- */

#define UPCASE_KEPT 0x2000u
static uint16_t upcase[UPCASE_KEPT];
static uint32_t upcase_loaded; /* checksum of the table in upcase; 0: only ASCII */
static bool upcase_ready;

static void upcase_ascii(void)
{
    for (uint32_t i = 0; i < UPCASE_KEPT; ++i)
        upcase[i] = (uint16_t)(i >= 'a' && i <= 'z' ? i - 32 : i);
    upcase_loaded = 0;
    upcase_ready = true;
}

/* ---- Caches ---- */

#define FAT_SLOTS 32u
static uint8_t fat_cache[FAT_SLOTS][SECTOR];
static uint32_t fat_cached[FAT_SLOTS];
static exfat_t *fat_owner[FAT_SLOTS];
static bool fat_dirty[FAT_SLOTS];

#define MAP_SLOTS 32u
static uint8_t map_cache[MAP_SLOTS][SECTOR];
static uint32_t map_cached[MAP_SLOTS]; /* LBA plus one */
static exfat_t *map_owner[MAP_SLOTS];
static bool map_dirty[MAP_SLOTS];

#define META_SLOTS 64u
static uint8_t meta_cache[META_SLOTS][SECTOR];
static uint32_t meta_cached[META_SLOTS];
static exfat_t *meta_owner[META_SLOTS];

static bool write_back(exfat_t *owner)
{
    bool ok = true;
    for (unsigned s = 0; s < FAT_SLOTS; ++s)
        if (fat_dirty[s] && fat_owner[s] == owner)
        {
            ok = fs_write(owner->disk, owner->fat_lba + fat_cached[s] - 1, 1, fat_cache[s]) && ok;
            fat_dirty[s] = false;
        }
    for (unsigned s = 0; s < MAP_SLOTS; ++s)
        if (map_dirty[s] && map_owner[s] == owner)
        {
            ok = fs_write(owner->disk, map_cached[s] - 1, 1, map_cache[s]) && ok;
            map_dirty[s] = false;
        }
    return ok;
}

static void forget(exfat_t *owner)
{
    for (unsigned s = 0; s < FAT_SLOTS; ++s)
        if (fat_owner[s] == owner)
            fat_cached[s] = 0, fat_dirty[s] = false, fat_owner[s] = 0;
    for (unsigned s = 0; s < MAP_SLOTS; ++s)
        if (map_owner[s] == owner)
            map_cached[s] = 0, map_dirty[s] = false, map_owner[s] = 0;
    for (unsigned s = 0; s < META_SLOTS; ++s)
        if (meta_owner[s] == owner)
            meta_cached[s] = 0, meta_owner[s] = 0;
}

static uint8_t *fat_sector(uint32_t index, unsigned *slot_out)
{
    if (index >= x->fat_length)
        return 0;
    unsigned slot = index % FAT_SLOTS;
    if (fat_cached[slot] != index + 1 || fat_owner[slot] != x)
    {
        if (fat_dirty[slot] && !fs_write(fat_owner[slot]->disk, fat_owner[slot]->fat_lba + fat_cached[slot] - 1, 1,
                                         fat_cache[slot]))
            return 0;
        fat_dirty[slot] = false;
        fat_cached[slot] = 0;
        if (!fs_read(x->disk, x->fat_lba + index, 1, fat_cache[slot]))
            return 0;
        fat_cached[slot] = index + 1;
        fat_owner[slot] = x;
    }
    *slot_out = slot;
    return fat_cache[slot];
}

static fat32_result_t fat_get(uint32_t cluster, uint32_t *value)
{
    unsigned slot;
    uint8_t *block = fat_sector(cluster / 128u, &slot);
    if (!block)
        return FAT32_IO_ERROR;
    *value = u32(block + cluster % 128u * 4u);
    return FAT32_OK;
}

static fat32_result_t fat_put(uint32_t cluster, uint32_t value)
{
    unsigned slot;
    uint8_t *block = fat_sector(cluster / 128u, &slot);
    if (!block)
        return FAT32_IO_ERROR;
    put32(block + cluster % 128u * 4u, value);
    fat_dirty[slot] = true;
    return FAT32_OK;
}

static bool meta_read(uint32_t lba, uint8_t block[SECTOR])
{
    unsigned slot = lba % META_SLOTS;
    if (meta_cached[slot] != lba + 1 || meta_owner[slot] != x)
    {
        meta_cached[slot] = 0;
        if (!fs_read(x->disk, lba, 1, meta_cache[slot]))
            return false;
        meta_cached[slot] = lba + 1;
        meta_owner[slot] = x;
    }
    fs_copy(block, meta_cache[slot], SECTOR);
    return true;
}

static bool meta_write(uint32_t lba, const uint8_t block[SECTOR])
{
    unsigned slot = lba % META_SLOTS;
    meta_cached[slot] = 0;
    if (!fs_write(x->disk, lba, 1, block))
        return false;
    fs_copy(meta_cache[slot], block, SECTOR);
    meta_cached[slot] = lba + 1;
    meta_owner[slot] = x;
    return true;
}

static void meta_forget(uint32_t lba, uint32_t count)
{
    for (unsigned s = 0; s < META_SLOTS; ++s)
        if (meta_cached[s] && meta_owner[s] == x && meta_cached[s] - 1 - lba < count)
            meta_cached[s] = 0;
}

/* ---- Streams: a run of clusters, or a chain in the FAT ---- */

static struct
{
    exfat_t *owner;
    uint32_t first;
    uint32_t index;
    uint32_t cluster;
} cursor;

/* The cluster number index of a stream; END past its end. */
static fat32_result_t stream_cluster(const stream_t *s, uint32_t index, uint32_t *cluster)
{
    if (s->contiguous)
    {
        uint32_t count = (s->size + x->cluster_bytes - 1) / x->cluster_bytes;
        *cluster = index < count ? s->first + index : END;
        return *cluster == END || valid_cluster(*cluster) ? FAT32_OK : FAT32_BAD_VOLUME;
    }
    uint32_t at = 0, c = s->first;
    if (cursor.owner == x && cursor.first == s->first && cursor.index <= index)
    {
        at = cursor.index;
        c = cursor.cluster;
    }
    while (at < index)
    {
        if (!valid_cluster(c))
            return FAT32_BAD_VOLUME;
        uint32_t next;
        fat32_result_t result = fat_get(c, &next);
        if (result != FAT32_OK)
            return result;
        if (next == END)
        {
            *cluster = END;
            return FAT32_OK;
        }
        c = next;
        ++at;
        if ((at & 1023) == 0)
            fat32_pause();
    }
    if (!valid_cluster(c))
        return FAT32_BAD_VOLUME;
    cursor.owner = x;
    cursor.first = s->first;
    cursor.index = index;
    cursor.cluster = c;
    *cluster = c;
    return FAT32_OK;
}

/* Moves count bytes at offset of a stream into or out of buffer, sector runs at a time. Writes
   of a part of a sector keep the rest of it. */
static fat32_result_t stream_io(const stream_t *s, uint32_t offset, uint8_t *buffer, uint32_t count, bool write)
{
    while (count)
    {
        fat32_pause();
        uint32_t cluster;
        fat32_result_t result = stream_cluster(s, offset / x->cluster_bytes, &cluster);
        if (result != FAT32_OK)
            return result;
        if (cluster == END)
            return FAT32_BAD_VOLUME;
        uint32_t inside = offset % x->cluster_bytes;
        uint32_t room = x->cluster_bytes - inside;
        /* neighbouring clusters of a contiguous stream go in one request */
        if (s->contiguous)
        {
            uint32_t total = (s->size + x->cluster_bytes - 1) / x->cluster_bytes * x->cluster_bytes;
            room = total - offset;
        }
        uint32_t part = count < room ? count : room;
        if (part > 32u * 1024u)
            part = 32u * 1024u;
        uint32_t lba = cluster_lba(cluster) + inside / SECTOR;
        uint32_t skip = inside % SECTOR;
        if (skip || part < SECTOR)
        {
            uint32_t piece = SECTOR - skip < part ? SECTOR - skip : part;
            if (!fs_read(x->disk, lba, 1, sector))
                return FAT32_IO_ERROR;
            if (write)
            {
                fs_copy(sector + skip, buffer, piece);
                meta_forget(lba, 1);
                if (!fs_write(x->disk, lba, 1, sector))
                    return FAT32_IO_ERROR;
            }
            else
                fs_copy(buffer, sector + skip, piece);
            part = piece;
        }
        else
        {
            part -= part % SECTOR;
            if (write)
            {
                meta_forget(lba, part / SECTOR);
                if (!fs_write(x->disk, lba, part / SECTOR, buffer))
                    return FAT32_IO_ERROR;
            }
            else if (!fs_read(x->disk, lba, part / SECTOR, buffer))
                return FAT32_IO_ERROR;
        }
        buffer += part;
        offset += part;
        count -= part;
    }
    return FAT32_OK;
}

/* ---- The allocation bitmap ---- */

static stream_t bitmap_stream(void)
{
    return (stream_t){.first = x->bitmap_first, .contiguous = false, .size = x->bitmap_bytes};
}

/* The cached sector of the bitmap holding the bit of cluster */
static uint8_t *map_sector(uint32_t cluster, unsigned *slot_out)
{
    uint32_t bit = cluster - 2;
    uint32_t offset = bit / 8;
    stream_t s = bitmap_stream();
    uint32_t c;
    if (stream_cluster(&s, offset / x->cluster_bytes, &c) != FAT32_OK || c == END)
        return 0;
    uint32_t lba = cluster_lba(c) + offset % x->cluster_bytes / SECTOR;
    unsigned slot = lba % MAP_SLOTS;
    if (map_cached[slot] != lba + 1 || map_owner[slot] != x)
    {
        if (map_dirty[slot] && !fs_write(map_owner[slot]->disk, map_cached[slot] - 1, 1, map_cache[slot]))
            return 0;
        map_dirty[slot] = false;
        map_cached[slot] = 0;
        if (!fs_read(x->disk, lba, 1, map_cache[slot]))
            return 0;
        map_cached[slot] = lba + 1;
        map_owner[slot] = x;
    }
    *slot_out = slot;
    return map_cache[slot];
}

static fat32_result_t map_get(uint32_t cluster, bool *used)
{
    unsigned slot;
    uint8_t *block = map_sector(cluster, &slot);
    if (!block)
        return FAT32_IO_ERROR;
    uint32_t bit = cluster - 2;
    *used = (block[bit / 8 % SECTOR] >> (bit % 8)) & 1;
    return FAT32_OK;
}

static fat32_result_t mark_dirty(void);

static fat32_result_t map_set(uint32_t cluster, bool used)
{
    if (!valid_cluster(cluster))
        return FAT32_BAD_VOLUME;
    fat32_result_t result = mark_dirty();
    if (result != FAT32_OK)
        return result;
    unsigned slot;
    uint8_t *block = map_sector(cluster, &slot);
    if (!block)
        return FAT32_IO_ERROR;
    uint32_t bit = cluster - 2;
    uint8_t *byte = &block[bit / 8 % SECTOR];
    bool was = (*byte >> (bit % 8)) & 1;
    if (used)
        *byte = (uint8_t)(*byte | 1u << (bit % 8));
    else
        *byte = (uint8_t)(*byte & ~(1u << (bit % 8)));
    map_dirty[slot] = true;
    if (x->free_known && was != used)
        x->free += used ? (uint32_t)-1 : 1u;
    return FAT32_OK;
}

static fat32_result_t count_free(void)
{
    if (x->free_known)
        return FAT32_OK;
    uint32_t used = 0;
    for (uint32_t c = 2; c - 2 < x->clusters; c += 8)
    {
        unsigned slot;
        uint8_t *block = map_sector(c, &slot);
        if (!block)
            return FAT32_IO_ERROR;
        uint8_t byte = block[(c - 2) / 8 % SECTOR];
        uint32_t bits = x->clusters - (c - 2) < 8 ? x->clusters - (c - 2) : 8;
        for (uint32_t b = 0; b < bits; ++b)
            used += (byte >> b) & 1;
        if ((c & 0xFFFF) == 2)
            fat32_pause();
    }
    x->free = x->clusters - used;
    x->free_known = true;
    return FAT32_OK;
}

/* ---- The boot sector's dirty flag ---- */

static fat32_result_t set_volume_flags(uint16_t flags)
{
    if (!fs_read(x->disk, x->start, 1, sector))
        return FAT32_IO_ERROR;
    put16(sector + 106, flags);
    if (!fs_write(x->disk, x->start, 1, sector) || !fs_flush(x->disk))
        return FAT32_IO_ERROR;
    x->volume_flags = flags;
    return FAT32_OK;
}

static fat32_result_t mark_dirty(void)
{
    if (x->dirty_marked)
        return FAT32_OK;
    x->dirty_marked = true;
    return set_volume_flags((uint16_t)(x->volume_flags | 2));
}

static fat32_result_t settle(fat32_result_t result)
{
    bool written = write_back(x);
    bool flushed = fs_flush(x->disk);
    return result == FAT32_OK && (!written || !flushed) ? FAT32_IO_ERROR : result;
}

/* ---- Allocation ---- */

/* Count clusters for a new stream, in one run when there is one (contiguous set), else chained
   in the FAT. Clusters are not cleared. */
static fat32_result_t allocate(uint32_t count, stream_t *s)
{
    s->first = 0;
    s->contiguous = true;
    if (!count)
        return FAT32_OK;
    fat32_result_t result = count_free();
    if (result != FAT32_OK)
        return result;
    if (count > x->free)
        return FAT32_NO_SPACE;
    if (x->hint < 2 || x->hint - 2 >= x->clusters)
        x->hint = 2;
    /* a run of count free clusters, from the hint around the volume */
    uint32_t run = 0, run_start = 0;
    for (uint32_t checked = 0; checked < x->clusters + count && run < count; ++checked)
    {
        uint32_t c = x->hint + checked;
        while (c - 2 >= x->clusters)
            c -= x->clusters;
        if (c == 2)
            run = 0; /* a run does not wrap around */
        bool used;
        result = map_get(c, &used);
        if (result != FAT32_OK)
            return result;
        if (used)
            run = 0;
        else if (!run++)
            run_start = c;
        if ((checked & 4095) == 4095)
            fat32_pause();
    }
    if (run >= count)
    {
        for (uint32_t i = 0; i < count; ++i)
            if ((result = map_set(run_start + i, true)) != FAT32_OK)
                return result;
        s->first = run_start;
        x->hint = run_start + count;
        return FAT32_OK;
    }
    /* no run is long enough: any free clusters, chained */
    s->contiguous = false;
    uint32_t previous = 0, got = 0;
    for (uint32_t c = 2; c - 2 < x->clusters && got < count; ++c)
    {
        bool used;
        if ((result = map_get(c, &used)) != FAT32_OK)
            return result;
        if (used)
            continue;
        if ((result = map_set(c, true)) != FAT32_OK)
            return result;
        if (previous)
            result = fat_put(previous, c);
        else
            s->first = c;
        if (result != FAT32_OK)
            return result;
        previous = c;
        ++got;
    }
    return previous ? fat_put(previous, END) : FAT32_NO_SPACE;
}

static fat32_result_t release(const stream_t *s)
{
    if (!s->first)
        return FAT32_OK;
    uint32_t count = (s->size + x->cluster_bytes - 1) / x->cluster_bytes;
    if (s->contiguous)
    {
        for (uint32_t i = 0; i < count; ++i)
        {
            fat32_result_t result = map_set(s->first + i, false);
            if (result != FAT32_OK)
                return result;
        }
        return FAT32_OK;
    }
    uint32_t c = s->first;
    for (uint32_t steps = 0; valid_cluster(c) && steps < x->clusters; ++steps)
    {
        fat32_result_t result = map_set(c, false);
        if (result != FAT32_OK)
            return result;
        uint32_t next;
        if ((result = fat_get(c, &next)) != FAT32_OK)
            return result;
        if (next == END || (!s->root && steps + 1 >= count && count))
            break;
        c = next;
    }
    cursor.owner = 0;
    return FAT32_OK;
}

/* ---- Names ---- */

static uint16_t up(uint16_t unit)
{
    if (unit < UPCASE_KEPT)
        return upcase[unit];
    if (unit >= 0xFF41 && unit <= 0xFF5A)
        return (uint16_t)(unit - 0x20); /* full-width Latin */
    return unit;
}

static uint16_t name_hash(const uint16_t *units, unsigned count)
{
    uint16_t hash = 0;
    for (unsigned i = 0; i < count; ++i)
    {
        uint16_t u = up(units[i]);
        hash = (uint16_t)(((hash & 1) ? 0x8000 : 0) + (hash >> 1) + (u & 0xFF));
        hash = (uint16_t)(((hash & 1) ? 0x8000 : 0) + (hash >> 1) + (u >> 8));
    }
    return hash;
}

static uint16_t set_checksum(const uint8_t *entries, unsigned count)
{
    uint16_t sum = 0;
    for (unsigned i = 0; i < count * 32; ++i)
    {
        if (i == 2 || i == 3)
            continue;
        sum = (uint16_t)(((sum & 1) ? 0x8000 : 0) + (sum >> 1) + entries[i]);
    }
    return sum;
}

static uint32_t stamp_now(void)
{
    uint32_t now = fs_now();
    if (!now)
        return 0;
    uint16_t year;
    uint8_t month, day, hour, minute, second;
    fs_time_parts(now, &year, &month, &day, &hour, &minute, &second);
    if (year < 1980)
        return 0;
    return (uint32_t)(year - 1980) << 25 | (uint32_t)month << 21 | (uint32_t)day << 16 | (uint32_t)hour << 11 |
           (uint32_t)minute << 5 | second / 2u;
}

static uint32_t unix_time(uint32_t stamp)
{
    if (!stamp)
        return 0;
    return fs_time_from_parts((uint16_t)(1980 + (stamp >> 25)), (uint8_t)(stamp >> 21 & 15), (uint8_t)(stamp >> 16 & 31),
                              (uint8_t)(stamp >> 11 & 31), (uint8_t)(stamp >> 5 & 63), (uint8_t)((stamp & 31) * 2));
}

/* ---- Folders ---- */

typedef struct
{
    uint8_t raw[MAX_SET * 32];
    uint32_t lba[MAX_SET];
    uint16_t offset[MAX_SET];
    unsigned count;
    fs_entry_t entry;
    stream_t data;     /* the file's or folder's clusters */
    stream_t parent;   /* the folder holding it */
    uint32_t parent_lba;   /* where the parent's own entry set starts (0: root) */
    uint16_t parent_offset;
} set_t;

/* The folder walk: entry by entry */
typedef struct
{
    stream_t dir;
    uint32_t index; /* entry number */
    uint32_t lba;
    uint16_t offset;
    uint8_t block[SECTOR];
    uint32_t block_lba; /* LBA plus one of block */
} walk_t;

static fat32_result_t walk_entry(walk_t *w, uint32_t index, uint8_t **raw)
{
    uint32_t byte = index * 32;
    if (!w->dir.root && byte >= w->dir.size)
        return FAT32_NOT_FOUND;
    uint32_t cluster;
    fat32_result_t result = stream_cluster(&w->dir, byte / x->cluster_bytes, &cluster);
    if (result != FAT32_OK)
        return result;
    if (cluster == END)
        return FAT32_NOT_FOUND;
    uint32_t lba = cluster_lba(cluster) + byte % x->cluster_bytes / SECTOR;
    if (w->block_lba != lba + 1)
    {
        if (!meta_read(lba, w->block))
            return FAT32_IO_ERROR;
        w->block_lba = lba + 1;
    }
    w->lba = lba;
    w->offset = (uint16_t)(byte % SECTOR);
    *raw = w->block + w->offset;
    return FAT32_OK;
}

static uint16_t wanted_units[256];
static uint16_t found_units[256];

static void describe(set_t *set, unsigned name_length)
{
    fs_entry_t *e = &set->entry;
    fs_zero(e, sizeof(*e));
    if (!fs_utf16_to_utf8(found_units, name_length, e->name, sizeof(e->name)))
        e->name[0] = '?';
    fs_make_alias(e->name, e->alias);
    uint16_t attributes = u16(set->raw + 4);
    e->flags = (attributes & 0x10 ? FS_ENTRY_DIRECTORY : 0) | (attributes & 1 ? FS_ENTRY_READ_ONLY : 0) |
               (attributes & 2 ? FS_ENTRY_HIDDEN : 0) | (attributes & 4 ? FS_ENTRY_SYSTEM : 0);
    e->mode = attributes & 0x10 ? 0755 : attributes & 1 ? 0444 : 0644;
    const uint8_t *stream = set->raw + 32;
    uint32_t low = u32(stream + 24), high = u32(stream + 28);
    e->size = attributes & 0x10 ? 0 : low;
    e->size_high = attributes & 0x10 ? 0 : high;
    e->id = u32(stream + 20);
    e->modified = unix_time(u32(set->raw + 12));
    set->data = (stream_t){.first = u32(stream + 20), .contiguous = (stream[1] & 2) != 0,
                           .size = high ? 0xFFFFFFFFu : low};
}

typedef struct
{
    const char *wanted; /* 0: visit everything */
    int wanted_count;
    set_t *found;
    fs_visit_t visit;
    void *context;
} scan_t;

static fat32_result_t scan(const stream_t *dir, scan_t *s)
{
    static walk_t w;
    static set_t candidate;
    fs_zero(&w, sizeof(w));
    w.dir = *dir;
    if (s->wanted)
    {
        s->wanted_count = fs_utf8_to_utf16(s->wanted, wanted_units, 255);
        if (s->wanted_count <= 0)
            return FAT32_NOT_FOUND;
    }
    for (uint32_t index = 0;; ++index)
    {
        uint8_t *raw;
        fat32_result_t result = walk_entry(&w, index, &raw);
        if (result == FAT32_NOT_FOUND)
            return s->wanted ? FAT32_NOT_FOUND : FAT32_OK;
        if (result != FAT32_OK)
            return result;
        if (raw[0] == 0)
            return s->wanted ? FAT32_NOT_FOUND : FAT32_OK;
        if (raw[0] != 0x85)
            continue;
        unsigned secondary = raw[1];
        if (secondary < 2 || secondary > MAX_SECONDARY)
            continue;
        set_t *set = s->wanted ? s->found : &candidate;
        set->count = secondary + 1;
        bool complete = true;
        for (unsigned i = 0; i < set->count; ++i)
        {
            uint8_t *entry;
            result = walk_entry(&w, index + i, &entry);
            if (result != FAT32_OK)
            {
                complete = false;
                break;
            }
            fs_copy(set->raw + i * 32, entry, 32);
            set->lba[i] = w.lba;
            set->offset[i] = w.offset;
        }
        if (!complete || set->raw[32] != 0xC0 || set_checksum(set->raw, set->count) != u16(set->raw + 2))
            continue;
        unsigned length = set->raw[32 + 3];
        unsigned units = 0;
        for (unsigned i = 2; i < set->count && units < length; ++i)
        {
            const uint8_t *name = set->raw + i * 32;
            if (name[0] != 0xC1)
                break;
            for (unsigned k = 0; k < 15 && units < length; ++k)
                found_units[units++] = u16(name + 2 + k * 2);
        }
        if (units != length)
            continue;
        index += set->count - 1;
        if (s->wanted)
        {
            bool same = (int)length == s->wanted_count;
            for (unsigned i = 0; same && i < length; ++i)
                same = up(found_units[i]) == up(wanted_units[i]);
            if (!same)
            {
                describe(set, length);
                if (!fs_same_name(set->entry.alias, s->wanted))
                    continue;
            }
            describe(set, length);
            set->parent = *dir;
            return FAT32_OK;
        }
        describe(set, length);
        if (s->visit && !s->visit(s->context, &set->entry))
            return FAT32_OK;
    }
}

static stream_t root_stream(void)
{
    return (stream_t){.first = x->root, .contiguous = false, .size = 0, .root = true};
}

/* Finds path; for the root, found->count is 0 and found->data the root folder. */
static fat32_result_t lookup(const char *path, set_t *found)
{
    found->count = 0;
    found->data = root_stream();
    found->parent_lba = 0;
    fs_zero(&found->entry, sizeof(found->entry));
    found->entry.flags = FS_ENTRY_DIRECTORY;
    found->entry.name[0] = '/';
    found->entry.mode = 0755;
    char name[FS_NAME_CAPACITY];
    while (fs_next_component(&path, name))
    {
        if (!(found->entry.flags & FS_ENTRY_DIRECTORY))
            return FAT32_NOT_DIRECTORY;
        stream_t dir = found->data;
        uint32_t parent_lba = found->count ? found->lba[0] : 0;
        uint16_t parent_offset = found->count ? found->offset[0] : 0;
        scan_t s = {.wanted = name, .found = found};
        fat32_result_t result = scan(&dir, &s);
        if (result != FAT32_OK)
            return result;
        found->parent_lba = parent_lba;
        found->parent_offset = parent_offset;
    }
    return FAT32_OK;
}

static fat32_result_t write_set(const set_t *set)
{
    fat32_result_t marked = mark_dirty();
    if (marked != FAT32_OK)
        return marked;
    for (unsigned i = 0; i < set->count; ++i)
    {
        uint8_t block[SECTOR];
        if (!meta_read(set->lba[i], block))
            return FAT32_IO_ERROR;
        fs_copy(block + set->offset[i], set->raw + i * 32, 32);
        /* entries of one sector go in one write */
        while (i + 1 < set->count && set->lba[i + 1] == set->lba[i])
        {
            ++i;
            fs_copy(block + set->offset[i], set->raw + i * 32, 32);
        }
        if (!meta_write(set->lba[i], block))
            return FAT32_IO_ERROR;
    }
    return FAT32_OK;
}

static fat32_result_t delete_set(set_t *set)
{
    for (unsigned i = 0; i < set->count; ++i)
        set->raw[i * 32] &= 0x7F;
    return write_set(set);
}

static void seal(set_t *set)
{
    put16(set->raw + 2, set_checksum(set->raw, set->count));
}

/* Updates the length of a folder's stream in its own entry set (owner) after it grew. */
static fat32_result_t grow_parent_entry(set_t *owner, const stream_t *dir)
{
    if (!owner || !owner->count)
        return FAT32_OK; /* the root has no entry */
    uint8_t *stream = owner->raw + 32;
    stream[1] = (uint8_t)((stream[1] & ~2u) | (dir->contiguous ? 2 : 0));
    put32(stream + 8, dir->size);
    put32(stream + 12, 0);
    put32(stream + 24, dir->size);
    put32(stream + 28, 0);
    put32(stream + 20, dir->first);
    seal(owner);
    return write_set(owner);
}

/* Adds a cleared cluster to a folder; a contiguous folder that cannot grow in place becomes a
   chain. */
static fat32_result_t extend_folder(stream_t *dir, set_t *owner)
{
    uint32_t count = dir->root ? 0 : dir->size / x->cluster_bytes;
    uint32_t last;
    fat32_result_t result;
    if (dir->root)
    {
        last = dir->first;
        for (uint32_t steps = 0;; ++steps)
        {
            uint32_t next;
            if ((result = fat_get(last, &next)) != FAT32_OK)
                return result;
            if (next == END)
                break;
            if (!valid_cluster(next) || steps > x->clusters)
                return FAT32_BAD_VOLUME;
            last = next;
        }
    }
    else
    {
        uint32_t c;
        if ((result = stream_cluster(dir, count - 1, &c)) != FAT32_OK)
            return result;
        last = c;
    }
    uint32_t added = 0;
    bool used = true;
    if (valid_cluster(last + 1) && (result = map_get(last + 1, &used)) != FAT32_OK)
        return result;
    if (!used && valid_cluster(last + 1) && dir->contiguous && !dir->root)
        added = last + 1;
    else
    {
        stream_t one;
        if ((result = allocate(1, &one)) != FAT32_OK)
            return result;
        added = one.first;
        if (dir->contiguous && !dir->root)
        {
            /* the run becomes a chain */
            for (uint32_t i = 0; i + 1 < count; ++i)
                if ((result = fat_put(dir->first + i, dir->first + i + 1)) != FAT32_OK)
                    return result;
            dir->contiguous = false;
        }
        if ((result = fat_put(last, added)) != FAT32_OK)
            return result;
        if ((result = fat_put(added, END)) != FAT32_OK)
            return result;
    }
    if (added == last + 1 && dir->contiguous && !dir->root && (result = map_set(added, true)) != FAT32_OK)
        return result;
    meta_forget(cluster_lba(added), 1u << x->shift);
    if (!ata_fill_sectors(x->disk, cluster_lba(added), 1u << x->shift, zero_block))
        return FAT32_IO_ERROR;
    cursor.owner = 0;
    if (!dir->root)
    {
        dir->size += x->cluster_bytes;
        result = settle(FAT32_OK);
        if (result == FAT32_OK)
            result = grow_parent_entry(owner, dir);
    }
    return result;
}

static uint16_t new_units[256];

/* Puts a new entry set for name into folder dir. */
static fat32_result_t add_set(stream_t *dir, set_t *owner, const char *name,
                              uint16_t attributes, const stream_t *data, uint32_t size, uint32_t created,
                              uint32_t modified, set_t *out)
{
    int units = fs_utf8_to_utf16(name, new_units, 255);
    if (units <= 0)
        return FAT32_INVALID_NAME;
    unsigned names = ((unsigned)units + 14) / 15;
    unsigned need = 2 + names;
    static walk_t w;
    fs_zero(&w, sizeof(w));
    w.dir = *dir;
    unsigned run = 0;
    uint32_t start = 0;
    for (uint32_t index = 0; run < need; ++index)
    {
        uint8_t *raw;
        fat32_result_t result = walk_entry(&w, index, &raw);
        if (result == FAT32_NOT_FOUND)
        {
            result = extend_folder(dir, owner);
            if (result != FAT32_OK)
                return result;
            w.dir = *dir;
            w.block_lba = 0;
            result = walk_entry(&w, index, &raw);
        }
        if (result != FAT32_OK)
            return result;
        if (raw[0] & 0x80)
            run = 0;
        else if (!run++)
            start = index;
    }
    out->count = need;
    fs_zero(out->raw, need * 32);
    uint8_t *file = out->raw;
    file[0] = 0x85;
    file[1] = (uint8_t)(need - 1);
    put16(file + 4, attributes);
    put32(file + 8, created);
    put32(file + 12, modified);
    put32(file + 16, modified);
    uint8_t *stream = out->raw + 32;
    stream[0] = 0xC0;
    stream[1] = (uint8_t)(1 | (data->contiguous && data->first ? 2 : 0));
    stream[3] = (uint8_t)units;
    put16(stream + 4, name_hash(new_units, (unsigned)units));
    put32(stream + 8, size);
    put32(stream + 20, data->first);
    put32(stream + 24, size);
    for (unsigned i = 0; i < names; ++i)
    {
        uint8_t *entry = out->raw + (2 + i) * 32;
        entry[0] = 0xC1;
        for (unsigned k = 0; k < 15; ++k)
        {
            unsigned index = i * 15 + k;
            put16(entry + 2 + k * 2, index < (unsigned)units ? new_units[index] : 0);
        }
    }
    seal(out);
    for (unsigned i = 0; i < need; ++i)
    {
        uint8_t *raw;
        fat32_result_t result = walk_entry(&w, start + i, &raw);
        if (result != FAT32_OK)
            return result;
        out->lba[i] = w.lba;
        out->offset[i] = w.offset;
    }
    return write_set(out);
}

typedef struct
{
    stream_t dir;
    set_t owner; /* the folder's own entry set; count 0 for the root */
    char name[FS_NAME_CAPACITY];
    bool present;
} place_t;

static set_t parent_set;
static set_t target_set;

static fat32_result_t prepare(const char *path, place_t *place)
{
    char parent[FS_PATH_CAPACITY];
    fat32_result_t result = fs_split(path, parent, place->name);
    if (result != FAT32_OK)
        return result;
    result = lookup(parent, &parent_set);
    if (result != FAT32_OK)
        return result;
    if (!(parent_set.entry.flags & FS_ENTRY_DIRECTORY))
        return FAT32_NOT_DIRECTORY;
    place->dir = parent_set.data;
    if (!parent_set.count)
        place->dir = root_stream();
    else
        place->dir.size = parent_set.data.size; /* folders: whole clusters */
    place->owner = parent_set;
    scan_t s = {.wanted = place->name, .found = &target_set};
    result = scan(&place->dir, &s);
    place->present = result == FAT32_OK;
    return result == FAT32_NOT_FOUND ? FAT32_OK : result;
}

/* ---- Operations ---- */

static void use(void *state)
{
    x = state;
    if (!upcase_ready)
        upcase_ascii();
    if (x->upcase_sum != upcase_loaded && x->upcase_first)
    {
        /* this volume's table: compressed with runs of unchanged units */
        upcase_ascii();
        stream_t table = {.first = x->upcase_first, .contiguous = false, .size = x->upcase_bytes};
        static uint8_t part[SECTOR];
        uint32_t unit = 0;
        bool run = false;
        for (uint32_t offset = 0; offset < x->upcase_bytes && unit < UPCASE_KEPT; offset += SECTOR)
        {
            uint32_t bytes = x->upcase_bytes - offset < SECTOR ? x->upcase_bytes - offset : SECTOR;
            if (stream_io(&table, offset, part, bytes, false) != FAT32_OK)
            {
                upcase_ascii();
                return;
            }
            for (uint32_t i = 0; i + 1 < bytes && unit < UPCASE_KEPT; i += 2)
            {
                uint16_t value = u16(part + i);
                if (run)
                {
                    unit += value;
                    run = false;
                }
                else if (value == 0xFFFF)
                    run = true;
                else
                    upcase[unit++] = value;
                if (unit >= UPCASE_KEPT)
                    break;
            }
        }
        upcase_loaded = x->upcase_sum;
    }
}

/* Every change ends settled and with the dirty flag cleared again, so a stick pulled out
   between changes is consistent. */
static fat32_result_t finish(fat32_result_t result)
{
    result = settle(result);
    if (x->dirty_marked)
    {
        fat32_result_t cleared = set_volume_flags((uint16_t)(x->volume_flags & ~2u));
        x->dirty_marked = false;
        if (result == FAT32_OK)
            result = cleared;
    }
    return result;
}

static fat32_result_t ex_stat(void *state, const char *path, fs_entry_t *entry)
{
    use(state);
    static set_t f;
    fat32_result_t result = lookup(path, &f);
    if (result == FAT32_OK)
        *entry = f.entry;
    return result;
}

static fat32_result_t ex_list(void *state, const char *path, fs_visit_t visit, void *context)
{
    use(state);
    static set_t f;
    fat32_result_t result = lookup(path, &f);
    if (result != FAT32_OK)
        return result;
    if (!(f.entry.flags & FS_ENTRY_DIRECTORY))
        return FAT32_NOT_DIRECTORY;
    stream_t dir = f.count ? f.data : root_stream();
    scan_t s = {.visit = visit, .context = context};
    return scan(&dir, &s);
}

static fat32_result_t ex_read(void *state, const char *path, uint32_t offset, uint8_t *buffer, uint32_t capacity,
                              uint32_t *count)
{
    use(state);
    static set_t f;
    *count = 0;
    fat32_result_t result = lookup(path, &f);
    if (result != FAT32_OK)
        return result;
    if (f.entry.flags & FS_ENTRY_DIRECTORY)
        return FAT32_IS_DIRECTORY;
    uint32_t size = f.entry.size_high ? 0xFFFFFFFFu : f.entry.size;
    /* bytes past the valid data length read as zeros */
    uint32_t valid = u32(f.raw + 32 + 12) ? 0xFFFFFFFFu : u32(f.raw + 32 + 8);
    if (offset >= size || !capacity)
        return FAT32_OK;
    uint32_t length = size - offset < capacity ? size - offset : capacity;
    uint32_t real = offset >= valid ? 0 : valid - offset < length ? valid - offset : length;
    if (real)
        result = stream_io(&f.data, offset, buffer, real, false);
    if (result == FAT32_OK)
    {
        fs_zero(buffer + real, length - real);
        *count = length;
    }
    return result;
}

static fat32_result_t ex_create(void *state, const char *path)
{
    use(state);
    static place_t place;
    fat32_result_t result = prepare(path, &place);
    if (result != FAT32_OK)
        return finish(result);
    if (place.present)
        return finish(target_set.entry.flags & FS_ENTRY_DIRECTORY ? FAT32_IS_DIRECTORY : FAT32_OK);
    stream_t none = {0};
    uint32_t now = stamp_now();
    static set_t created;
    return finish(add_set(&place.dir, &place.owner, place.name, 0x20, &none, 0, now, now, &created));
}

/* Writes size bytes into a new stream; the tail of the last sector is cleared. */
static fat32_result_t fill(const stream_t *s, const uint8_t *data, uint32_t size)
{
    uint32_t whole = size - size % SECTOR;
    fat32_result_t result = whole ? stream_io(s, 0, (uint8_t *)data, whole, true) : FAT32_OK;
    if (result == FAT32_OK && size % SECTOR)
    {
        uint8_t last[SECTOR];
        fs_zero(last, SECTOR);
        fs_copy(last, data + whole, size % SECTOR);
        result = stream_io(s, whole, last, SECTOR, true);
    }
    return result;
}

static fat32_result_t ex_write(void *state, const char *path, const uint8_t *data, uint32_t size)
{
    use(state);
    static place_t place;
    fat32_result_t result = prepare(path, &place);
    if (result != FAT32_OK)
        return finish(result);
    static set_t existing;
    existing = target_set;
    if (place.present && (existing.entry.flags & FS_ENTRY_DIRECTORY))
        return finish(FAT32_IS_DIRECTORY);
    if (place.present && (u16(existing.raw + 4) & 1))
        return finish(FAT32_PERMISSION);
    stream_t s;
    uint32_t count = (size + x->cluster_bytes - 1) / x->cluster_bytes;
    result = allocate(count, &s);
    s.size = size;
    if (result == FAT32_OK && size)
        result = fill(&s, data, size);
    result = settle(result);
    if (result != FAT32_OK)
    {
        (void)release(&s);
        return finish(result);
    }
    uint32_t now = stamp_now();
    if (place.present)
    {
        static set_t updated;
        updated = existing;
        uint8_t *stream = updated.raw + 32;
        stream[1] = (uint8_t)(1 | (s.contiguous && s.first ? 2 : 0));
        put32(stream + 8, size);
        put32(stream + 12, 0);
        put32(stream + 20, s.first);
        put32(stream + 24, size);
        put32(stream + 28, 0);
        put32(updated.raw + 12, now);
        put32(updated.raw + 16, now);
        seal(&updated);
        result = write_set(&updated);
        if (result == FAT32_OK)
            result = settle(FAT32_OK);
        if (result == FAT32_OK)
            result = release(&existing.data);
        else
            (void)release(&s);
        return finish(result);
    }
    static set_t created;
    result = add_set(&place.dir, &place.owner, place.name, 0x20, &s, size, now, now, &created);
    if (result != FAT32_OK)
        (void)release(&s);
    return finish(result);
}

static fat32_result_t ex_make_directory(void *state, const char *path)
{
    use(state);
    static place_t place;
    fat32_result_t result = prepare(path, &place);
    if (result != FAT32_OK)
        return finish(result);
    if (place.present)
        return finish(FAT32_EXISTS);
    stream_t s;
    result = allocate(1, &s);
    if (result != FAT32_OK)
        return finish(result);
    s.size = x->cluster_bytes;
    meta_forget(cluster_lba(s.first), 1u << x->shift);
    if (!ata_fill_sectors(x->disk, cluster_lba(s.first), 1u << x->shift, zero_block))
        result = FAT32_IO_ERROR;
    result = settle(result);
    uint32_t now = stamp_now();
    static set_t created;
    if (result == FAT32_OK)
        result = add_set(&place.dir, &place.owner, place.name, 0x10, &s, x->cluster_bytes, now, now,
                         &created);
    if (result != FAT32_OK)
        (void)release(&s);
    return finish(result);
}

static fat32_result_t folder_empty(const stream_t *dir)
{
    static walk_t w;
    fs_zero(&w, sizeof(w));
    w.dir = *dir;
    for (uint32_t index = 0;; ++index)
    {
        uint8_t *raw;
        fat32_result_t result = walk_entry(&w, index, &raw);
        if (result == FAT32_NOT_FOUND)
            return FAT32_OK;
        if (result != FAT32_OK)
            return result;
        if (!raw[0])
            return FAT32_OK;
        if (raw[0] == 0x85)
            return FAT32_NOT_EMPTY;
    }
}

static fat32_result_t ex_remove(void *state, const char *path, bool directory)
{
    use(state);
    static set_t f;
    fat32_result_t result = lookup(path, &f);
    if (result != FAT32_OK)
        return finish(result);
    if (!f.count)
        return finish(FAT32_INVALID_NAME);
    bool is_directory = (f.entry.flags & FS_ENTRY_DIRECTORY) != 0;
    if (is_directory != directory)
        return finish(is_directory ? FAT32_IS_DIRECTORY : FAT32_NOT_DIRECTORY);
    if (u16(f.raw + 4) & 1)
        return finish(FAT32_PERMISSION);
    if (directory && (result = folder_empty(&f.data)) != FAT32_OK)
        return finish(result);
    result = settle(delete_set(&f));
    if (result != FAT32_OK)
        return finish(result);
    return finish(release(&f.data));
}

static bool path_inside(const char *path, const char *folder)
{
    while (*path && *folder && (*path | 32) == (*folder | 32))
    {
        ++path;
        ++folder;
    }
    return !*folder && (*path == '/' || !*path);
}

static fat32_result_t ex_move(void *state, const char *source, const char *destination)
{
    use(state);
    static set_t from;
    fat32_result_t result = lookup(source, &from);
    if (result != FAT32_OK)
        return finish(result);
    if (!from.count)
        return finish(FAT32_INVALID_NAME);
    bool directory = (from.entry.flags & FS_ENTRY_DIRECTORY) != 0;
    if (directory && path_inside(destination, source) && !fs_same_name(destination, source))
        return finish(FAT32_INVALID_NAME);
    static place_t place;
    result = prepare(destination, &place);
    if (result != FAT32_OK)
        return finish(result);
    bool same = place.present && target_set.lba[0] == from.lba[0] && target_set.offset[0] == from.offset[0];
    if (place.present && !same)
        return finish(FAT32_EXISTS);
    if (same && fs_same_bytes(target_set.entry.name, place.name))
        return finish(FAT32_OK);
    uint32_t size = u32(from.raw + 32 + 24);
    static set_t created;
    result = add_set(&place.dir, &place.owner, place.name, u16(from.raw + 4), &from.data, size,
                     u32(from.raw + 8), u32(from.raw + 12), &created);
    if (result == FAT32_OK)
    {
        /* the valid data length and flags of the old stream stay */
        fs_copy(created.raw + 32 + 8, from.raw + 32 + 8, 8);
        created.raw[33] = from.raw[33];
        seal(&created);
        result = write_set(&created);
    }
    result = settle(result);
    if (result != FAT32_OK)
        return finish(result);
    /* entries never move when a folder grows, so the old set is where it was */
    return finish(delete_set(&from));
}

static fat32_result_t ex_write_stream(void *state, const char *path, uint32_t size, fs_reader_t read, void *context)
{
    exfat_t *self = state;
    use(self);
    static place_t place;
    fat32_result_t result = prepare(path, &place);
    if (result == FAT32_OK && place.present)
        result = FAT32_EXISTS;
    stream_t s = {0};
    if (result == FAT32_OK)
        result = settle(allocate((size + x->cluster_bytes - 1) / x->cluster_bytes, &s));
    if (result != FAT32_OK)
        return finish(result);
    s.size = size;
    uint8_t *incoming = fs_stream_take();
    use(self);
    uint32_t position = 0;
    while (result == FAT32_OK && position < size)
    {
        uint32_t part = size - position < FS_STREAM_SIZE ? size - position : FS_STREAM_SIZE;
        fat32_unlock();
        result = read(context, position, incoming, part);
        fat32_lock();
        use(self);
        if (result != FAT32_OK)
            break;
        if (part % SECTOR)
        {
            fs_zero(incoming + part, SECTOR - part % SECTOR);
            part += SECTOR - part % SECTOR;
        }
        result = stream_io(&s, position, incoming, part, true);
        position += part;
    }
    fs_stream_give();
    if (result == FAT32_OK)
        result = settle(prepare(path, &place));
    if (result == FAT32_OK && place.present)
        result = FAT32_EXISTS;
    if (result == FAT32_OK)
    {
        uint32_t now = stamp_now();
        static set_t created;
        result = add_set(&place.dir, &place.owner, place.name, 0x20, &s, size, now, now, &created);
    }
    if (result != FAT32_OK)
        (void)release(&s);
    return finish(result);
}

static fat32_result_t ex_set_mode(void *state, const char *path, uint16_t mode)
{
    use(state);
    static set_t f;
    fat32_result_t result = lookup(path, &f);
    if (result != FAT32_OK || !f.count)
        return result == FAT32_OK ? FAT32_INVALID_NAME : result;
    uint16_t attributes = u16(f.raw + 4);
    put16(f.raw + 4, (uint16_t)(mode & 0200 ? attributes & ~1u : attributes | 1u));
    seal(&f);
    return finish(write_set(&f));
}

static fat32_result_t ex_sync(void *state)
{
    use(state);
    fat32_result_t result = settle(FAT32_OK);
    if (result == FAT32_OK && x->dirty_marked)
    {
        result = set_volume_flags((uint16_t)(x->volume_flags & ~2u));
        if (result == FAT32_OK)
            x->dirty_marked = false;
    }
    return result;
}

static bool ex_mount(void *state, unsigned disk, uint32_t start, uint32_t count, bool *read_only, uint8_t *reason)
{
    exfat_t *v = state;
    uint8_t *b = sector;
    if (!fs_read(disk, start, 1, b) || u16(b + 510) != 0xAA55)
        return false;
    static const char name[] = "EXFAT   ";
    for (unsigned i = 0; i < 8; ++i)
        if (b[3 + i] != (uint8_t)name[i])
            return false;
    if (b[108] != 9 || b[109] > 25 - 9 || !b[110] || b[110] > 2)
        return false; /* only 512-byte sectors */
    uint32_t heap = u32(b + 88), clusters = u32(b + 92), shift = b[109];
    if (u32(b + 76) || u32(b + 72) > count || !u32(b + 80) || heap >= count || clusters < 1 ||
        ((uint64_t)clusters << shift) > count - heap)
        return false;
    uint16_t flags = u16(b + 106);
    *v = (exfat_t){.disk = disk,
                   .start = start,
                   .fat_lba = start + u32(b + 80) + ((flags & 1) && b[110] == 2 ? u32(b + 84) : 0),
                   .fat_length = u32(b + 84),
                   .heap_lba = start + heap,
                   .clusters = clusters,
                   .shift = shift,
                   .cluster_bytes = SECTOR << shift,
                   .root = u32(b + 96),
                   .volume_flags = flags,
                   .hint = 2};
    if (!valid_cluster_of(v, v->root))
        return false;
    x = v;
    forget(v);
    /* the bitmap, the up-case table and the label from the root folder */
    stream_t root = root_stream();
    static walk_t w;
    fs_zero(&w, sizeof(w));
    w.dir = root;
    for (uint32_t index = 0; index < 256; ++index)
    {
        uint8_t *raw;
        if (walk_entry(&w, index, &raw) != FAT32_OK || !raw[0])
            break;
        if (raw[0] == 0x81 && !(raw[1] & 1))
        {
            v->bitmap_first = u32(raw + 20);
            v->bitmap_bytes = u32(raw + 24);
        }
        else if (raw[0] == 0x82)
        {
            v->upcase_sum = u32(raw + 4);
            v->upcase_first = u32(raw + 20);
            v->upcase_bytes = u32(raw + 24);
        }
        else if (raw[0] == 0x83 && raw[1] <= 11)
        {
            uint16_t units[11];
            for (unsigned i = 0; i < raw[1]; ++i)
                units[i] = u16(raw + 2 + i * 2);
            (void)fs_utf16_to_utf8(units, raw[1], v->label, sizeof(v->label));
        }
    }
    if (!valid_cluster_of(v, v->bitmap_first) || v->bitmap_bytes < (clusters + 7) / 8)
        return false;
    if (flags & 2)
    {
        /* not unmounted cleanly: read it, but check it elsewhere before writing */
        *read_only = true;
        *reason = FS_READ_ONLY_DIRTY;
    }
    if (!upcase_ready)
        upcase_ascii();
    return true;
}

static void ex_unmount(void *state)
{
    use(state);
    (void)write_back(x);
    (void)fs_flush(x->disk);
    forget(x);
}

static void ex_info(void *state, fs_volume_t *volume)
{
    use(state);
    volume->type = FS_TYPE_EXFAT;
    fs_copy_text(volume->label, x->label, sizeof(volume->label));
    volume->cluster_size = x->cluster_bytes;
    volume->total_kib = x->clusters << x->shift >> 1;
    if (count_free() == FAT32_OK)
        volume->free_kib = x->free << x->shift >> 1;
}

static exfat_t checked;

typedef struct
{
    stream_t dir;
    uint16_t depth;
} pending_t;

#define PENDING 256u
static pending_t pending[PENDING];

static uint32_t check_marks(const stream_t *s, uint32_t *overlaps)
{
    uint32_t count = 0;
    if (!s->first)
        return 0;
    uint32_t clusters = s->root ? x->clusters : (s->size + x->cluster_bytes - 1) / x->cluster_bytes;
    for (uint32_t i = 0; i < clusters; ++i)
    {
        uint32_t c;
        if (stream_cluster(s, i, &c) != FAT32_OK || c == END)
            break;
        if (fs_map_bit(c - 2, true))
            ++*overlaps;
        ++count;
    }
    return count;
}

static fat32_result_t ex_check(unsigned disk, uint32_t start, uint32_t count, bool repair,
                               void (*report)(const char *line), uint32_t *problems)
{
    bool read_only = false;
    uint8_t reason = 0;
    if (!ex_mount(&checked, disk, start, count, &read_only, &reason))
        return FAT32_UNSUPPORTED;
    use(&checked);
    if (!fs_map_take(x->clusters))
    {
        forget(x);
        return FAT32_TOO_LARGE;
    }
    uint32_t overlaps = 0, bad_sets = 0, folders = 0, files = 0;
    stream_t bitmap = bitmap_stream(), table = {.first = x->upcase_first, .size = x->upcase_bytes};
    (void)check_marks(&bitmap, &overlaps);
    (void)check_marks(&table, &overlaps);
    unsigned head = 0, tail = 0;
    pending[tail++] = (pending_t){root_stream(), 0};
    static uint8_t raw[MAX_SET * 32];
    while (head != tail)
    {
        pending_t folder = pending[head];
        head = (head + 1) % PENDING;
        ++folders;
        (void)check_marks(&folder.dir, &overlaps);
        static walk_t w;
        fs_zero(&w, sizeof(w));
        w.dir = folder.dir;
        for (uint32_t index = 0;; ++index)
        {
            uint8_t *e;
            if (walk_entry(&w, index, &e) != FAT32_OK || !e[0])
                break;
            if (e[0] != 0x85)
                continue;
            unsigned n = e[1] + 1u;
            if (n < 3 || n > MAX_SET)
            {
                ++bad_sets;
                continue;
            }
            bool whole = true;
            for (unsigned k = 0; k < n && whole; ++k)
            {
                uint8_t *part;
                whole = walk_entry(&w, index + k, &part) == FAT32_OK;
                if (whole)
                    fs_copy(raw + k * 32, part, 32);
            }
            if (!whole || raw[32] != 0xC0 || set_checksum(raw, n) != u16(raw + 2))
            {
                ++bad_sets;
                continue;
            }
            index += n - 1;
            stream_t s = {.first = u32(raw + 32 + 20), .contiguous = (raw[33] & 2) != 0, .size = u32(raw + 32 + 24)};
            if (s.first && !valid_cluster(s.first))
            {
                ++bad_sets;
                continue;
            }
            if (u16(raw + 4) & 0x10)
            {
                if (folder.depth < 64 && (tail + 1) % PENDING != head)
                {
                    pending[tail] = (pending_t){s, (uint16_t)(folder.depth + 1)};
                    tail = (tail + 1) % PENDING;
                }
            }
            else
            {
                ++files;
                (void)check_marks(&s, &overlaps);
            }
            fat32_pause();
        }
    }
    uint32_t lost = 0, unmarked = 0;
    for (uint32_t c = 2; c - 2 < x->clusters; ++c)
    {
        bool used;
        if (map_get(c, &used) != FAT32_OK)
            break;
        bool in_use = fs_map_bit(c - 2, false);
        if (used && !in_use)
            ++lost;
        else if (!used && in_use)
            ++unmarked;
        if (repair && used != in_use)
        {
            x->dirty_marked = true; /* the flag stays as it is until the end */
            (void)map_set(c, in_use);
        }
    }
    fs_say(report, "Folders: ", 0, folders, true);
    fs_say(report, "Files: ", 0, files, true);
    uint32_t found = 0;
    if (bad_sets)
        fs_say(report, "Damaged entries: ", 0, bad_sets, true), found += bad_sets;
    if (overlaps)
        fs_say(report, "Clusters used twice: ", 0, overlaps, true), found += overlaps;
    if (unmarked)
        fs_say(report, "Clusters in use but marked free: ", repair ? " (marked)" : 0, unmarked, true), found += unmarked;
    if (lost)
        fs_say(report, "Lost clusters: ", repair ? " (freed)" : 0, lost, true), found += lost;
    if (checked.volume_flags & 2)
    {
        fs_say(report, repair ? "The volume was not unmounted cleanly; marked clean." :
                                "The volume was not unmounted cleanly.", 0, 0, false);
        ++found;
    }
    fat32_result_t result = settle(FAT32_OK);
    if (repair && result == FAT32_OK && !bad_sets && !overlaps)
    {
        result = set_volume_flags((uint16_t)(x->volume_flags & ~2u));
        x->dirty_marked = false;
    }
    fs_map_release();
    forget(x);
    *problems = found;
    return result;
}

const fs_driver_t exfat_driver = {
    .type_hint = FS_TYPE_EXFAT,
    .case_sensitive = false,
    .mount = ex_mount,
    .unmount = ex_unmount,
    .info = ex_info,
    .stat = ex_stat,
    .list = ex_list,
    .read = ex_read,
    .create = ex_create,
    .write = ex_write,
    .write_stream = ex_write_stream,
    .make_directory = ex_make_directory,
    .remove = ex_remove,
    .move = ex_move,
    .copy = 0,
    .set_mode = ex_set_mode,
    .sync = ex_sync,
    .check = ex_check,
};
