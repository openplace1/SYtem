#include "fs_driver.h"
#include "ata.h"
#include "scheduler.h"

#include <stddef.h>
#include <stdint.h>

/* FAT12, FAT16 and FAT32 with long names (VFAT). All changes reach the disk in an order that
   never leaves an entry pointing at clusters that are not written yet: the FAT and the drive's
   cache are put on the disk ("settled") before an entry points at new clusters, before
   clusters an entry stopped pointing at are freed, and when a change ends. */

#define EOC 0x0FFFFFFFu
#define BAD 0x0FFFFFF7u
#define SECTOR ATA_SECTOR_SIZE

typedef struct fat
{
    unsigned disk;
    uint32_t start;
    uint32_t total;
    uint8_t bits; /* 12, 16 or 32 */
    uint8_t fat_count;
    bool mirror;
    bool fsinfo_invalidated;
    uint32_t fat_start; /* the FAT that is read */
    uint32_t fat_base;  /* the first FAT */
    uint32_t fat_sectors;
    uint32_t root_lba;     /* FAT12 and FAT16: the fixed root folder */
    uint32_t root_sectors;
    uint32_t root_cluster; /* FAT32 */
    uint32_t data_start;
    uint32_t clusters;
    uint32_t spc;
    uint32_t cluster_bytes;
    uint16_t reserved;
    uint16_t fsinfo;
    uint16_t backup;
    bool free_known;
    uint32_t free;
    uint32_t hint;
    char label[12];
} fat_t;

_Static_assert(sizeof(fat_t) <= FS_STATE_SIZE, "FAT state");

static fat_t *v; /* the volume being worked on */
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

static char upper(char c)
{
    return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
}

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

static bool valid_cluster(uint32_t cluster)
{
    return cluster >= 2 && cluster - 2 < v->clusters;
}

static uint32_t cluster_lba(uint32_t cluster)
{
    return v->data_start + (cluster - 2) * v->spc;
}

/* ---- Caches: FAT sectors and folder sectors of every mounted FAT volume ---- */

#define FAT_SLOTS 128u
static uint8_t fat_cache[FAT_SLOTS][SECTOR];
static uint32_t fat_cached[FAT_SLOTS]; /* sector number inside the FAT plus one; 0: empty */
static fat_t *fat_owner[FAT_SLOTS];
static bool fat_dirty[FAT_SLOTS];

#define META_SLOTS 128u
static uint8_t meta_cache[META_SLOTS][SECTOR];
static uint32_t meta_cached[META_SLOTS]; /* LBA plus one */
static fat_t *meta_owner[META_SLOTS];

/* Where the last read of a file stopped, so reading it piece by piece does not walk its chain
   from the start every time. Any change to the FAT forgets it. */
static struct
{
    fat_t *owner;
    uint32_t first;
    uint32_t index;
    uint32_t cluster;
} cursor;

/* Writes count slots from slot on, which hold neighbouring sectors of one FAT, to every FAT. */
static bool write_slots(unsigned slot, unsigned count)
{
    fat_t *owner = fat_owner[slot];
    uint32_t index = fat_cached[slot] - 1;
    unsigned first = owner->mirror ? 0 : (owner->fat_start - owner->fat_base) / owner->fat_sectors;
    unsigned limit = owner->mirror ? owner->fat_count : first + 1;
    for (unsigned fat = first; fat < limit; ++fat)
        if (!fs_write(owner->disk, owner->fat_base + fat * owner->fat_sectors + index, count, fat_cache[slot]))
            return false;
    for (unsigned i = 0; i < count; ++i)
        fat_dirty[slot + i] = false;
    return true;
}

static bool fat_write_back(fat_t *owner)
{
    bool written = true;
    for (unsigned slot = 0; slot < FAT_SLOTS;)
    {
        if (!fat_dirty[slot] || fat_owner[slot] != owner)
        {
            ++slot;
            continue;
        }
        unsigned count = 1;
        while (slot + count < FAT_SLOTS && fat_dirty[slot + count] && fat_owner[slot + count] == owner &&
               fat_cached[slot + count] == fat_cached[slot] + count)
            ++count;
        written = write_slots(slot, count) && written;
        slot += count;
    }
    return written;
}

static void forget(fat_t *owner)
{
    for (unsigned slot = 0; slot < FAT_SLOTS; ++slot)
        if (fat_owner[slot] == owner)
            fat_cached[slot] = 0, fat_dirty[slot] = false, fat_owner[slot] = 0;
    for (unsigned slot = 0; slot < META_SLOTS; ++slot)
        if (meta_owner[slot] == owner)
            meta_cached[slot] = 0, meta_owner[slot] = 0;
    if (cursor.owner == owner)
        cursor.owner = 0;
}

/* The FAT sector index, through the cache; 0 on a read error. */
static uint8_t *fat_sector(uint32_t index, unsigned *slot_out)
{
    if (index >= v->fat_sectors)
        return 0;
    unsigned slot = (index + (uint32_t)(uintptr_t)v / 64u) % FAT_SLOTS;
    if (fat_cached[slot] != index + 1 || fat_owner[slot] != v)
    {
        if (fat_dirty[slot] && !write_slots(slot, 1))
            return 0;
        fat_cached[slot] = 0;
        if (!fs_read(v->disk, v->fat_start + index, 1, fat_cache[slot]))
            return 0;
        fat_cached[slot] = index + 1;
        fat_owner[slot] = v;
    }
    *slot_out = slot;
    return fat_cache[slot];
}

static bool meta_read(uint32_t lba, uint8_t block[SECTOR])
{
    unsigned slot = lba % META_SLOTS;
    if (meta_cached[slot] != lba + 1 || meta_owner[slot] != v)
    {
        meta_cached[slot] = 0;
        if (!fs_read(v->disk, lba, 1, meta_cache[slot]))
            return false;
        meta_cached[slot] = lba + 1;
        meta_owner[slot] = v;
    }
    fs_copy(block, meta_cache[slot], SECTOR);
    return true;
}

static bool meta_write(uint32_t lba, const uint8_t block[SECTOR])
{
    unsigned slot = lba % META_SLOTS;
    meta_cached[slot] = 0;
    if (!fs_write(v->disk, lba, 1, block))
        return false;
    fs_copy(meta_cache[slot], block, SECTOR);
    meta_cached[slot] = lba + 1;
    meta_owner[slot] = v;
    return true;
}

/* File data may land in clusters a removed folder used, so kept copies of them go. */
static void meta_forget(uint32_t lba, uint32_t count)
{
    for (unsigned slot = 0; slot < META_SLOTS; ++slot)
        if (meta_cached[slot] && meta_owner[slot] == v && meta_cached[slot] - 1 - lba < count)
            meta_cached[slot] = 0;
}

static bool disk_write(uint32_t lba, uint32_t count, const uint8_t *data)
{
    meta_forget(lba, count);
    return fs_write(v->disk, lba, count, data);
}

static bool disk_fill(uint32_t lba, uint32_t count, const uint8_t block[SECTOR])
{
    meta_forget(lba, count);
    return ata_fill_sectors(v->disk, lba, count, block);
}

/* ---- FAT entries ---- */

static fat32_result_t fat_get(uint32_t cluster, uint32_t *value)
{
    if (!valid_cluster(cluster))
        return FAT32_BAD_VOLUME;
    unsigned slot;
    if (v->bits == 32 || v->bits == 16)
    {
        uint32_t offset = cluster * (v->bits / 8);
        const uint8_t *block = fat_sector(offset / SECTOR, &slot);
        if (!block)
            return FAT32_IO_ERROR;
        if (v->bits == 32)
            *value = u32(block + offset % SECTOR) & 0x0FFFFFFF;
        else
        {
            uint32_t raw = u16(block + offset % SECTOR);
            *value = raw >= 0xFFF8 ? EOC : raw == 0xFFF7 ? BAD : raw;
        }
        return FAT32_OK;
    }
    uint32_t offset = cluster + cluster / 2;
    const uint8_t *first = fat_sector(offset / SECTOR, &slot);
    if (!first)
        return FAT32_IO_ERROR;
    uint32_t low = first[offset % SECTOR];
    uint32_t high;
    if (offset % SECTOR == SECTOR - 1)
    {
        const uint8_t *second = fat_sector(offset / SECTOR + 1, &slot);
        if (!second)
            return FAT32_IO_ERROR;
        high = second[0];
    }
    else
        high = first[offset % SECTOR + 1];
    uint32_t raw = low | high << 8;
    raw = cluster & 1 ? raw >> 4 : raw & 0xFFF;
    *value = raw >= 0xFF8 ? EOC : raw == 0xFF7 ? BAD : raw;
    return FAT32_OK;
}

static fat32_result_t invalidate_fsinfo(void);

static void fat_changed(unsigned slot)
{
    fat_dirty[slot] = true;
    cursor.owner = 0;
}

static fat32_result_t fat_set(uint32_t cluster, uint32_t value)
{
    if (!valid_cluster(cluster))
        return FAT32_BAD_VOLUME;
    fat32_result_t result = invalidate_fsinfo();
    if (result != FAT32_OK)
        return result;
    uint32_t old;
    result = fat_get(cluster, &old);
    if (result != FAT32_OK)
        return result;
    if (v->free_known)
    {
        if (!old && value)
            --v->free;
        else if (old && !value)
            ++v->free;
    }
    unsigned slot;
    if (v->bits == 32 || v->bits == 16)
    {
        uint32_t offset = cluster * (v->bits / 8);
        uint8_t *block = fat_sector(offset / SECTOR, &slot);
        if (!block)
            return FAT32_IO_ERROR;
        if (v->bits == 32)
            put32(block + offset % SECTOR, (u32(block + offset % SECTOR) & 0xF0000000) | (value & 0x0FFFFFFF));
        else
            put16(block + offset % SECTOR, (uint16_t)(value == EOC ? 0xFFFF : value == BAD ? 0xFFF7 : value));
        fat_changed(slot);
        return FAT32_OK;
    }
    uint32_t raw = value == EOC ? 0xFFF : value == BAD ? 0xFF7 : value & 0xFFF;
    uint32_t offset = cluster + cluster / 2;
    uint8_t *first = fat_sector(offset / SECTOR, &slot);
    if (!first)
        return FAT32_IO_ERROR;
    uint8_t *low = first + offset % SECTOR;
    if (cluster & 1)
        *low = (uint8_t)((*low & 0x0F) | (raw << 4 & 0xF0));
    else
        *low = (uint8_t)raw;
    fat_changed(slot);
    uint8_t *high;
    if (offset % SECTOR == SECTOR - 1)
    {
        uint8_t *second = fat_sector(offset / SECTOR + 1, &slot);
        if (!second)
            return FAT32_IO_ERROR;
        high = second;
    }
    else
        high = first + offset % SECTOR + 1;
    if (cluster & 1)
        *high = (uint8_t)(raw >> 4);
    else
        *high = (uint8_t)((*high & 0xF0) | (raw >> 8 & 0x0F));
    fat_changed(slot);
    return FAT32_OK;
}

static fat32_result_t next_cluster(uint32_t cluster, uint32_t *next)
{
    fat32_result_t result = fat_get(cluster, next);
    if (result != FAT32_OK)
        return result;
    if (*next < 2 || *next == BAD || (*next < 0x0FFFFFF8 && !valid_cluster(*next)))
        return FAT32_BAD_VOLUME;
    return FAT32_OK;
}

/* How many clusters of the chain from cluster on lie one after another, at most limit;
   *after is the chain's next cluster after them. */
static fat32_result_t run_length(uint32_t cluster, uint32_t limit, uint32_t *length, uint32_t *after)
{
    uint32_t count = 1;
    for (;;)
    {
        uint32_t next;
        fat32_result_t result = next_cluster(cluster, &next);
        if (result != FAT32_OK)
            return result;
        if (count >= limit || next != cluster + 1)
        {
            *length = count;
            *after = next;
            return FAT32_OK;
        }
        cluster = next;
        ++count;
    }
}

static bool flush_fsinfo_copy(uint32_t lba, uint32_t free, uint32_t hint)
{
    uint8_t block[SECTOR];
    if (!fs_read(v->disk, lba, 1, block))
        return false;
    if (u32(block) != 0x41615252 || u32(block + 484) != 0x61417272 || u32(block + 508) != 0xAA550000)
        return true;
    put32(block + 488, free);
    put32(block + 492, hint);
    return fs_write(v->disk, lba, 1, block);
}

static bool write_fsinfo(uint32_t free, uint32_t hint)
{
    if (v->bits != 32 || !v->fsinfo || v->fsinfo == 0xFFFF || v->fsinfo >= v->reserved)
        return true;
    if (!flush_fsinfo_copy(v->start + v->fsinfo, free, hint))
        return false;
    uint32_t backup = (uint32_t)v->backup + v->fsinfo;
    return !v->backup || v->backup == 0xFFFF || backup >= v->reserved ||
           flush_fsinfo_copy(v->start + backup, free, hint);
}

/* The free count in FSInfo stops being right with the first change; it is written again when
   the volume is synced with a known count. */
static fat32_result_t invalidate_fsinfo(void)
{
    if (v->fsinfo_invalidated)
        return FAT32_OK;
    if (!write_fsinfo(0xFFFFFFFF, 0xFFFFFFFF))
        return FAT32_IO_ERROR;
    v->fsinfo_invalidated = true;
    return FAT32_OK;
}

static fat32_result_t settle(fat32_result_t result)
{
    bool written = fat_write_back(v);
    bool flushed = fs_flush(v->disk);
    return result == FAT32_OK && (!written || !flushed) ? FAT32_IO_ERROR : result;
}

static fat32_result_t count_free(void)
{
    if (v->free_known)
        return FAT32_OK;
    uint32_t free = 0;
    for (uint32_t cluster = 2; cluster - 2 < v->clusters; ++cluster)
    {
        if (cluster % 4096 == 0)
            fat32_pause();
        uint32_t value;
        fat32_result_t result = fat_get(cluster, &value);
        if (result != FAT32_OK)
            return result;
        free += !value;
    }
    v->free = free;
    v->free_known = true;
    return FAT32_OK;
}

/* Folders need cleared clusters; file data overwrites its clusters at once. */
static fat32_result_t allocate_cluster(uint32_t *allocated, bool clear)
{
    if (v->hint < 2 || v->hint - 2 >= v->clusters)
        v->hint = 2;
    if (v->free_known && !v->free)
        return FAT32_NO_SPACE;
    for (uint32_t checked = 0; checked < v->clusters; ++checked)
    {
        if (checked % 512 == 511)
            fat32_pause();
        uint32_t cluster = v->hint + checked;
        if (cluster - 2 >= v->clusters)
            cluster -= v->clusters;
        uint32_t value;
        fat32_result_t result = fat_get(cluster, &value);
        if (result != FAT32_OK)
            return result;
        if (value)
            continue;
        result = fat_set(cluster, EOC);
        if (result != FAT32_OK)
            return result;
        if (clear && !disk_fill(cluster_lba(cluster), v->spc, zero_block))
        {
            (void)fat_set(cluster, 0);
            return FAT32_IO_ERROR;
        }
        v->hint = cluster + 1;
        *allocated = cluster;
        return FAT32_OK;
    }
    return FAT32_NO_SPACE;
}

static fat32_result_t free_chain(uint32_t cluster)
{
    if (cluster == 0)
        return FAT32_OK;
    for (uint32_t steps = 0; steps < v->clusters; ++steps)
    {
        fat32_pause();
        uint32_t next;
        fat32_result_t result = fat_get(cluster, &next);
        if (result != FAT32_OK)
            return result;
        result = fat_set(cluster, 0);
        if (result != FAT32_OK)
            return result;
        if (next >= 0x0FFFFFF8)
            return FAT32_OK;
        if (!valid_cluster(next))
            return FAT32_BAD_VOLUME;
        cluster = next;
    }
    return FAT32_BAD_VOLUME;
}

static uint32_t clusters_for(uint32_t size)
{
    return size / v->cluster_bytes + (size % v->cluster_bytes != 0);
}

/* A chain of count clusters that are not cleared; the caller fills them. */
static fat32_result_t allocate_chain(uint32_t count, uint32_t *first)
{
    *first = 0;
    uint32_t last = 0;
    if (v->free_known && count > v->free)
        return FAT32_NO_SPACE;
    for (uint32_t i = 0; i < count; ++i)
    {
        fat32_pause();
        uint32_t cluster;
        fat32_result_t result = allocate_cluster(&cluster, false);
        if (result == FAT32_OK && last)
            result = fat_set(last, cluster);
        if (result != FAT32_OK)
        {
            (void)free_chain(*first);
            if (last != cluster)
                (void)free_chain(cluster);
            *first = 0;
            return result;
        }
        if (!last)
            *first = cluster;
        last = cluster;
    }
    return FAT32_OK;
}

/* ---- Reading data ---- */

#define RUN_SECTORS 64u

static bool read_bytes(uint32_t lba, uint32_t skip, uint8_t *buffer, uint32_t count)
{
    lba += skip / SECTOR;
    skip %= SECTOR;
    if (skip)
    {
        if (!fs_read(v->disk, lba++, 1, sector))
            return false;
        uint32_t part = SECTOR - skip < count ? SECTOR - skip : count;
        fs_copy(buffer, sector + skip, part);
        buffer += part;
        count -= part;
    }
    uint32_t whole = count / SECTOR;
    if (whole && !fs_read(v->disk, lba, whole, buffer))
        return false;
    count %= SECTOR;
    if (!count)
        return true;
    if (!fs_read(v->disk, lba + whole, 1, sector))
        return false;
    fs_copy(buffer + whole * SECTOR, sector, count);
    return true;
}

static fat32_result_t read_chain(uint32_t first, uint32_t offset, uint8_t *buffer, uint32_t count)
{
    uint32_t index = offset / v->cluster_bytes;
    uint32_t cluster = first;
    uint32_t at = 0;
    if (cursor.owner == v && cursor.first == first && cursor.index <= index)
    {
        at = cursor.index;
        cluster = cursor.cluster;
    }
    for (; at < index; ++at)
    {
        if (at % 1024 == 1023)
            fat32_pause();
        uint32_t next;
        fat32_result_t result = next_cluster(cluster, &next);
        if (result != FAT32_OK)
            return result;
        if (next >= 0x0FFFFFF8)
            return FAT32_BAD_VOLUME;
        cluster = next;
    }
    uint32_t skip = offset % v->cluster_bytes;
    uint32_t run_limit = RUN_SECTORS / v->spc ? RUN_SECTORS / v->spc : 1;
    while (count)
    {
        fat32_pause();
        if (!valid_cluster(cluster))
            return FAT32_BAD_VOLUME;
        uint32_t wanted = (skip + count + v->cluster_bytes - 1) / v->cluster_bytes;
        uint32_t length, after;
        fat32_result_t result = run_length(cluster, wanted < run_limit ? wanted : run_limit, &length, &after);
        if (result != FAT32_OK)
            return result;
        uint32_t bytes = length * v->cluster_bytes - skip < count ? length * v->cluster_bytes - skip : count;
        if (!read_bytes(cluster_lba(cluster), skip, buffer, bytes))
            return FAT32_IO_ERROR;
        buffer += bytes;
        count -= bytes;
        skip = 0;
        index += length - 1;
        cursor.owner = v;
        cursor.first = first;
        cursor.index = index;
        cursor.cluster = cluster + length - 1;
        if (count && after >= 0x0FFFFFF8)
            return FAT32_BAD_VOLUME;
        cluster = after;
        ++index;
    }
    return FAT32_OK;
}

/* ---- Folders ---- */

/* A folder is its first cluster; 0 is the fixed root folder of FAT12 and FAT16. */
typedef struct
{
    uint32_t dir;
    uint32_t cluster;
    uint32_t sector; /* inside the cluster, or inside the fixed root */
    uint32_t lba;
    uint32_t steps;
} position_t;

static fat32_result_t dir_start(uint32_t dir, position_t *p)
{
    *p = (position_t){.dir = dir, .cluster = dir};
    if (!dir)
    {
        if (!v->root_sectors)
            return FAT32_BAD_VOLUME;
        p->lba = v->root_lba;
        return FAT32_OK;
    }
    if (!valid_cluster(dir))
        return FAT32_BAD_VOLUME;
    p->lba = cluster_lba(dir);
    return FAT32_OK;
}

/* The next sector of the folder; FAT32_NOT_FOUND after the last. */
static fat32_result_t dir_advance(position_t *p)
{
    if (!p->dir)
    {
        if (++p->sector >= v->root_sectors)
            return FAT32_NOT_FOUND;
        ++p->lba;
        return FAT32_OK;
    }
    if (++p->sector < v->spc)
    {
        ++p->lba;
        return FAT32_OK;
    }
    if (++p->steps >= v->clusters)
        return FAT32_BAD_VOLUME;
    uint32_t next;
    fat32_result_t result = next_cluster(p->cluster, &next);
    if (result != FAT32_OK)
        return result;
    if (next >= 0x0FFFFFF8)
        return FAT32_NOT_FOUND;
    p->cluster = next;
    p->sector = 0;
    p->lba = cluster_lba(next);
    fat32_pause();
    return FAT32_OK;
}

#define MAX_SLOTS 21u /* 20 long-name slots and the short entry */

typedef struct
{
    fs_entry_t entry;
    uint8_t raw[32]; /* the short entry */
    uint32_t first;  /* first cluster; for the root, the root folder */
    uint32_t dir;    /* the folder holding it */
    uint32_t lba[MAX_SLOTS];
    uint16_t offset[MAX_SLOTS];
    unsigned slots; /* the last is the short entry; 0 for the root */
} found_t;

static uint8_t short_checksum(const uint8_t name[11])
{
    uint8_t sum = 0;
    for (unsigned i = 0; i < 11; ++i)
        sum = (uint8_t)(((sum & 1) << 7) + (sum >> 1) + name[i]);
    return sum;
}

static void short_text(const uint8_t *raw, char *text, bool cased)
{
    unsigned length = 0;
    bool lower_base = cased && (raw[12] & 0x08), lower_ext = cased && (raw[12] & 0x10);
    for (unsigned i = 0; i < 8 && raw[i] != ' '; ++i)
    {
        char c = (char)(i == 0 && raw[0] == 0x05 ? 0xE5 : raw[i]);
        text[length++] = lower_base ? lower(c) : c;
    }
    if (raw[8] != ' ')
    {
        text[length++] = '.';
        for (unsigned i = 8; i < 11 && raw[i] != ' '; ++i)
            text[length++] = lower_ext ? lower((char)raw[i]) : (char)raw[i];
    }
    text[length] = '\0';
}

/* Short names may hold bytes of code page 437; those become '_' in the long name shown. */
static void plain_ascii(char *text)
{
    for (; *text; ++text)
        if ((uint8_t)*text >= 0x80)
            *text = '_';
}

static uint32_t fat_time(uint16_t date, uint16_t time)
{
    if (!date)
        return 0;
    return fs_time_from_parts((uint16_t)(1980 + (date >> 9)), (uint8_t)(date >> 5 & 15), (uint8_t)(date & 31),
                              (uint8_t)(time >> 11), (uint8_t)(time >> 5 & 63), (uint8_t)((time & 31) * 2));
}

static void stamp(uint8_t raw[32], bool created)
{
    uint32_t now = fs_now();
    if (!now)
        return;
    uint16_t year;
    uint8_t month, day, hour, minute, second;
    fs_time_parts(now, &year, &month, &day, &hour, &minute, &second);
    if (year < 1980)
        return;
    uint16_t date = (uint16_t)((year - 1980) << 9 | month << 5 | day);
    uint16_t time = (uint16_t)(hour << 11 | minute << 5 | second / 2);
    put16(raw + 22, time);
    put16(raw + 24, date);
    put16(raw + 18, date);
    if (created)
    {
        raw[13] = 0;
        put16(raw + 14, time);
        put16(raw + 16, date);
    }
}

static uint32_t entry_cluster(const uint8_t *raw)
{
    uint32_t cluster = u16(raw + 26);
    if (v->bits == 32)
        cluster |= (uint32_t)u16(raw + 20) << 16;
    return cluster;
}

static void set_entry_cluster(uint8_t *raw, uint32_t cluster)
{
    put16(raw + 26, (uint16_t)cluster);
    put16(raw + 20, v->bits == 32 ? (uint16_t)(cluster >> 16) : 0);
}

static void describe(const uint8_t *raw, const char *long_name, fs_entry_t *entry)
{
    fs_zero(entry, sizeof(*entry));
    short_text(raw, entry->alias, false);
    if (long_name)
        fs_copy_text(entry->name, long_name, FS_NAME_CAPACITY);
    else
    {
        short_text(raw, entry->name, true);
        plain_ascii(entry->name);
    }
    uint8_t attributes = raw[11];
    entry->flags = (attributes & 0x10 ? FS_ENTRY_DIRECTORY : 0) | (attributes & 1 ? FS_ENTRY_READ_ONLY : 0) |
                   (attributes & 2 ? FS_ENTRY_HIDDEN : 0) | (attributes & 4 ? FS_ENTRY_SYSTEM : 0);
    entry->mode = attributes & 0x10 ? 0755 : attributes & 1 ? 0444 : 0644;
    entry->size = attributes & 0x10 ? 0 : u32(raw + 28);
    entry->id = entry_cluster(raw);
    entry->modified = fat_time(u16(raw + 24), u16(raw + 22));
}

typedef struct
{
    const char *wanted;     /* the name looked for, or 0 to visit every entry */
    found_t *found;
    fs_visit_t visit;
    void *context;
} scan_t;

static uint16_t lfn_units[MAX_SLOTS * 13 + 1];
static char lfn_text[FS_NAME_CAPACITY];

static fat32_result_t scan(uint32_t dir, scan_t *s)
{
    position_t p;
    fat32_result_t result = dir_start(dir, &p);
    if (result != FAT32_OK)
        return result;
    static fs_entry_t entry;
    static uint32_t lfn_lba[MAX_SLOTS];
    static uint16_t lfn_offset[MAX_SLOTS];
    unsigned lfn_count = 0, lfn_expected = 0;
    uint8_t lfn_sum = 0;
    for (;;)
    {
        uint8_t block[SECTOR];
        if (!meta_read(p.lba, block))
            return FAT32_IO_ERROR;
        for (unsigned offset = 0; offset < SECTOR; offset += 32)
        {
            const uint8_t *raw = block + offset;
            if (raw[0] == 0)
                return s->wanted ? FAT32_NOT_FOUND : FAT32_OK;
            if (raw[0] == 0xE5)
            {
                lfn_expected = 0;
                continue;
            }
            if (raw[11] == 0x0F)
            {
                unsigned order = raw[0] & 0x1F;
                if (raw[0] & 0x40)
                {
                    if (!order || order > 20)
                    {
                        lfn_expected = 0;
                        continue;
                    }
                    lfn_count = order;
                    lfn_sum = raw[13];
                    for (unsigned i = 0; i < sizeof(lfn_units) / 2; ++i)
                        lfn_units[i] = 0xFFFF;
                }
                else if (!lfn_expected || order != lfn_expected || raw[13] != lfn_sum)
                {
                    lfn_expected = 0;
                    continue;
                }
                static const uint8_t places[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};
                for (unsigned i = 0; i < 13; ++i)
                    lfn_units[(order - 1) * 13 + i] = u16(raw + places[i]);
                unsigned index = lfn_count - order;
                lfn_lba[index] = p.lba;
                lfn_offset[index] = (uint16_t)offset;
                lfn_expected = order - 1;
                if (!lfn_expected)
                    lfn_expected = 0xFF; /* complete: the short entry comes next */
                continue;
            }
            bool has_long = lfn_expected == 0xFF && short_checksum(raw) == lfn_sum;
            lfn_expected = 0;
            if (raw[11] & 0x08)
                continue; /* the volume label */
            const char *long_name = 0;
            if (has_long)
            {
                unsigned units = 0;
                while (units < lfn_count * 13 && lfn_units[units] && lfn_units[units] != 0xFFFF)
                    ++units;
                if (fs_utf16_to_utf8(lfn_units, units, lfn_text, sizeof(lfn_text)))
                    long_name = lfn_text;
                else
                    has_long = false;
            }
            describe(raw, long_name, &entry);
            if (fs_same_bytes(entry.alias, ".") || fs_same_bytes(entry.alias, ".."))
                continue;
            if (s->wanted)
            {
                if (!fs_same_name(entry.name, s->wanted) && !fs_same_name(entry.alias, s->wanted))
                    continue;
                found_t *f = s->found;
                f->entry = entry;
                fs_copy(f->raw, raw, 32);
                f->first = entry_cluster(raw);
                f->dir = dir;
                f->slots = 0;
                if (has_long)
                    for (unsigned i = 0; i < lfn_count; ++i)
                    {
                        f->lba[f->slots] = lfn_lba[i];
                        f->offset[f->slots++] = lfn_offset[i];
                    }
                f->lba[f->slots] = p.lba;
                f->offset[f->slots++] = (uint16_t)offset;
                return FAT32_OK;
            }
            if (s->visit && !s->visit(s->context, &entry))
                return FAT32_OK;
        }
        result = dir_advance(&p);
        if (result == FAT32_NOT_FOUND)
            return s->wanted ? FAT32_NOT_FOUND : FAT32_OK;
        if (result != FAT32_OK)
            return result;
    }
}

static uint32_t root_dir(void)
{
    return v->bits == 32 ? v->root_cluster : 0;
}

static fat32_result_t lookup(const char *path, found_t *found)
{
    fs_zero(found, sizeof(*found));
    found->first = root_dir();
    found->entry.flags = FS_ENTRY_DIRECTORY;
    found->entry.name[0] = '/';
    found->entry.mode = 0755;
    char name[FS_NAME_CAPACITY];
    while (fs_next_component(&path, name))
    {
        if (!(found->entry.flags & FS_ENTRY_DIRECTORY))
            return FAT32_NOT_DIRECTORY;
        uint32_t dir = found->first;
        if (v->bits == 32 && !dir)
            dir = v->root_cluster;
        scan_t s = {.wanted = name, .found = found};
        fat32_result_t result = scan(dir, &s);
        if (result != FAT32_OK)
            return result;
        if ((found->entry.flags & FS_ENTRY_DIRECTORY) && !found->first)
            found->first = root_dir(); /* ".." of a child of the root */
    }
    return FAT32_OK;
}

/* ---- Writing folder entries ---- */

static fat32_result_t write_slot(uint32_t lba, uint16_t offset, const uint8_t raw[32])
{
    uint8_t block[SECTOR];
    if (!meta_read(lba, block))
        return FAT32_IO_ERROR;
    fs_copy(block + offset, raw, 32);
    return meta_write(lba, block) ? FAT32_OK : FAT32_IO_ERROR;
}

static fat32_result_t delete_slots(const found_t *f)
{
    for (unsigned i = 0; i < f->slots; ++i)
    {
        uint8_t block[SECTOR];
        if (!meta_read(f->lba[i], block))
            return FAT32_IO_ERROR;
        block[f->offset[i]] = 0xE5;
        if (!meta_write(f->lba[i], block))
            return FAT32_IO_ERROR;
    }
    return FAT32_OK;
}

static bool short_char(char c)
{
    c = upper(c);
    return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '$' ||
           c == '~' || c == '!' || c == '#' || c == '%' || c == '&' || c == '\'' || c == '(' ||
           c == ')' || c == '@' || c == '^' || c == '`' || c == '{' || c == '}';
}

/* The 8.3 form of a name that fits it with letters of one case in each part; case gets the
   flags of lower-case parts. */
static bool fits_short(const char *name, uint8_t raw[11], uint8_t *case_flags)
{
    for (unsigned i = 0; i < 11; ++i)
        raw[i] = ' ';
    unsigned base = 0, extension = 0;
    bool dot = false;
    bool upper_seen[2] = {false, false}, lower_seen[2] = {false, false};
    if (!*name || *name == '.')
        return false;
    for (const char *p = name; *p; ++p)
    {
        char c = *p;
        if (c == '.')
        {
            if (dot || !p[1])
                return false;
            dot = true;
            continue;
        }
        if (!short_char(c))
            return false;
        unsigned part = dot;
        if (c >= 'a' && c <= 'z')
            lower_seen[part] = true;
        if (c >= 'A' && c <= 'Z')
            upper_seen[part] = true;
        if (dot)
        {
            if (extension == 3)
                return false;
            raw[8 + extension++] = (uint8_t)upper(c);
        }
        else
        {
            if (base == 8)
                return false;
            raw[base++] = (uint8_t)upper(c);
        }
    }
    if (!base || (upper_seen[0] && lower_seen[0]) || (upper_seen[1] && lower_seen[1]))
        return false;
    *case_flags = (uint8_t)((lower_seen[0] ? 0x08 : 0) | (lower_seen[1] ? 0x10 : 0));
    if (raw[0] == 0xE5)
        raw[0] = 0x05;
    return true;
}

static found_t probe;

static bool short_taken(uint32_t dir, const uint8_t raw[11])
{
    char text[13];
    uint8_t copy[32];
    fs_zero(copy, sizeof(copy));
    fs_copy(copy, raw, 11);
    short_text(copy, text, false);
    scan_t s = {.wanted = text, .found = &probe};
    return scan(dir, &s) != FAT32_NOT_FOUND;
}

/* A short name ~N for a long name, unique in the folder. */
static fat32_result_t generate_short(uint32_t dir, const char *name, uint8_t raw[11])
{
    char base[9], extension[4];
    unsigned base_length = 0, extension_length = 0;
    const char *dot = 0;
    for (const char *p = name; *p; ++p)
        if (*p == '.')
            dot = p;
    if (dot == name)
        dot = 0;
    for (const char *p = name; *p && p != dot && base_length < 8; ++p)
    {
        if (*p == ' ' || *p == '.')
            continue;
        base[base_length++] = short_char(*p) ? upper(*p) : '_';
    }
    if (!base_length)
        base[base_length++] = '_';
    if (dot)
        for (const char *p = dot + 1; *p && extension_length < 3; ++p)
            if (*p != ' ' && *p != '.')
                extension[extension_length++] = short_char(*p) ? upper(*p) : '_';
    for (uint32_t n = 1; n < 1000000; ++n)
    {
        char digits[8];
        unsigned count = 0;
        for (uint32_t x = n; x; x /= 10)
            digits[count++] = (char)('0' + x % 10);
        unsigned keep = 8 - 1 - count;
        if (keep > base_length)
            keep = base_length;
        for (unsigned i = 0; i < 11; ++i)
            raw[i] = ' ';
        unsigned at = 0;
        for (unsigned i = 0; i < keep; ++i)
            raw[at++] = (uint8_t)base[i];
        raw[at++] = '~';
        while (count)
            raw[at++] = (uint8_t)digits[--count];
        for (unsigned i = 0; i < extension_length; ++i)
            raw[8 + i] = (uint8_t)extension[i];
        if (!short_taken(dir, raw))
            return FAT32_OK;
    }
    return FAT32_EXISTS;
}

/* Adds a new cleared cluster after the last one of a folder chain. */
static fat32_result_t extend_dir(position_t *p)
{
    if (!p->dir)
        return FAT32_NO_SPACE;
    uint32_t cluster;
    fat32_result_t result = allocate_cluster(&cluster, true);
    if (result != FAT32_OK)
        return result;
    result = fat_set(p->cluster, cluster);
    if (result != FAT32_OK)
    {
        (void)free_chain(cluster);
        return result;
    }
    p->cluster = cluster;
    p->sector = 0;
    p->lba = cluster_lba(cluster);
    return FAT32_OK;
}

static uint16_t name_units[MAX_SLOTS * 13];

/* Puts an entry named name into folder dir: raw holds everything but the name. */
static fat32_result_t add_named(uint32_t dir, const char *name, uint8_t raw[32], found_t *created)
{
    uint8_t case_flags = 0;
    unsigned long_slots = 0;
    int units = 0;
    if (fits_short(name, raw, &case_flags))
        raw[12] = case_flags;
    else
    {
        units = fs_utf8_to_utf16(name, name_units, 255);
        if (units <= 0)
            return FAT32_INVALID_NAME;
        long_slots = ((unsigned)units + 12) / 13;
        raw[12] = 0;
        fat32_result_t result = generate_short(dir, name, raw);
        if (result != FAT32_OK)
            return result;
    }
    unsigned need = long_slots + 1;
    uint32_t lba[MAX_SLOTS];
    uint16_t at[MAX_SLOTS];
    unsigned run = 0;
    position_t p;
    fat32_result_t result = dir_start(dir, &p);
    if (result != FAT32_OK)
        return result;
    while (run < need)
    {
        uint8_t block[SECTOR];
        if (!meta_read(p.lba, block))
            return FAT32_IO_ERROR;
        for (unsigned offset = 0; offset < SECTOR && run < need; offset += 32)
        {
            if (block[offset] == 0 || block[offset] == 0xE5)
            {
                lba[run] = p.lba;
                at[run++] = (uint16_t)offset;
            }
            else
                run = 0;
        }
        if (run >= need)
            break;
        result = dir_advance(&p);
        if (result == FAT32_NOT_FOUND)
            result = extend_dir(&p);
        if (result != FAT32_OK)
            return result;
    }
    uint8_t sum = short_checksum(raw);
    for (unsigned i = 0; i < long_slots; ++i)
    {
        unsigned order = long_slots - i;
        uint8_t slot[32];
        fs_zero(slot, sizeof(slot));
        slot[0] = (uint8_t)(order | (i == 0 ? 0x40 : 0));
        slot[11] = 0x0F;
        slot[13] = sum;
        static const uint8_t places[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};
        for (unsigned k = 0; k < 13; ++k)
        {
            unsigned index = (order - 1) * 13 + k;
            uint16_t unit = index < (unsigned)units ? name_units[index] : index == (unsigned)units ? 0 : 0xFFFF;
            put16(slot + places[k], unit);
        }
        result = write_slot(lba[i], at[i], slot);
        if (result != FAT32_OK)
            return result;
    }
    result = write_slot(lba[long_slots], at[long_slots], raw);
    if (result != FAT32_OK)
        return result;
    if (created)
    {
        fs_zero(created, sizeof(*created));
        fs_copy(created->raw, raw, 32);
        created->dir = dir;
        created->first = entry_cluster(raw);
        for (unsigned i = 0; i < need; ++i)
        {
            created->lba[i] = lba[i];
            created->offset[i] = at[i];
        }
        created->slots = need;
    }
    return FAT32_OK;
}

static void new_entry(uint8_t raw[32], bool directory, uint32_t cluster, uint32_t size)
{
    fs_zero(raw, 32);
    raw[11] = directory ? 0x10 : 0x20;
    set_entry_cluster(raw, cluster);
    put32(raw + 28, size);
    stamp(raw, true);
}

static found_t target_found;
static found_t parent_found;

typedef struct
{
    uint32_t dir;
    char name[FS_NAME_CAPACITY];
    bool present;
} place_t;

/* The folder a new entry goes to and whether the name is there already (target_found). */
static fat32_result_t prepare(const char *path, place_t *place)
{
    char parent[FS_PATH_CAPACITY];
    fat32_result_t result = fs_split(path, parent, place->name);
    if (result != FAT32_OK)
        return result;
    result = lookup(parent, &parent_found);
    if (result != FAT32_OK)
        return result;
    if (!(parent_found.entry.flags & FS_ENTRY_DIRECTORY))
        return FAT32_NOT_DIRECTORY;
    place->dir = parent_found.first;
    scan_t s = {.wanted = place->name, .found = &target_found};
    result = scan(place->dir, &s);
    place->present = result == FAT32_OK;
    return result == FAT32_NOT_FOUND ? FAT32_OK : result;
}

/* ---- File data ---- */

static fat32_result_t fill_chain(uint32_t cluster, const uint8_t *data, uint32_t size)
{
    uint32_t position = 0;
    while (position < size)
    {
        fat32_pause();
        uint32_t length, after;
        fat32_result_t result = run_length(cluster, clusters_for(size - position), &length, &after);
        if (result != FAT32_OK)
            return result;
        uint32_t lba = cluster_lba(cluster);
        uint32_t sectors = length * v->spc;
        uint32_t room = sectors * SECTOR;
        uint32_t bytes = size - position < room ? size - position : room;
        uint32_t written = bytes / SECTOR;
        if (written && !disk_write(lba, written, data + position))
            return FAT32_IO_ERROR;
        if (bytes % SECTOR)
        {
            uint8_t block[SECTOR];
            fs_zero(block, SECTOR);
            fs_copy(block, data + position + written * SECTOR, bytes % SECTOR);
            if (!disk_write(lba + written, 1, block))
                return FAT32_IO_ERROR;
            ++written;
        }
        if (written < sectors && !disk_fill(lba + written, sectors - written, zero_block))
            return FAT32_IO_ERROR;
        position += bytes;
        cluster = after;
    }
    return FAT32_OK;
}

static fat32_result_t chain_from_buffer(const uint8_t *data, uint32_t size, uint32_t *first)
{
    *first = 0;
    if (size && !data)
        return FAT32_BAD_VOLUME;
    fat32_result_t result = allocate_chain(clusters_for(size), first);
    if (result == FAT32_OK && size)
        result = fill_chain(*first, data, size);
    if (result != FAT32_OK)
    {
        (void)free_chain(*first);
        *first = 0;
    }
    return result;
}

/* Copies pass through here a few clusters at a time; it holds one cluster of any volume. */
static uint8_t stage[64 * 1024];

static fat32_result_t stage_clusters(uint32_t *cluster, uint32_t count, bool write)
{
    uint32_t done = 0;
    while (done < count)
    {
        if (!valid_cluster(*cluster))
            return FAT32_BAD_VOLUME;
        uint32_t length, after;
        fat32_result_t result = run_length(*cluster, count - done, &length, &after);
        if (result != FAT32_OK)
            return result;
        uint32_t lba = cluster_lba(*cluster);
        uint32_t sectors = length * v->spc;
        uint8_t *at = stage + done * v->cluster_bytes;
        if (write ? !disk_write(lba, sectors, at) : !fs_read(v->disk, lba, sectors, at))
            return FAT32_IO_ERROR;
        done += length;
        *cluster = after;
    }
    return FAT32_OK;
}

static fat32_result_t chain_from_chain(uint32_t from, uint32_t size, uint32_t *first)
{
    *first = 0;
    if (!size)
        return FAT32_OK;
    if (v->cluster_bytes > sizeof(stage))
        return FAT32_UNSUPPORTED;
    fat32_result_t result = allocate_chain(clusters_for(size), first);
    uint32_t to = *first;
    uint32_t position = 0;
    while (result == FAT32_OK && position < size)
    {
        fat32_pause();
        uint32_t count = clusters_for(size - position);
        if (count > sizeof(stage) / v->cluster_bytes)
            count = sizeof(stage) / v->cluster_bytes;
        result = stage_clusters(&from, count, false);
        if (result != FAT32_OK)
            break;
        uint32_t bytes = size - position < count * v->cluster_bytes ? size - position : count * v->cluster_bytes;
        fs_zero(stage + bytes, count * v->cluster_bytes - bytes);
        result = stage_clusters(&to, count, true);
        position += bytes;
    }
    if (result != FAT32_OK)
    {
        (void)free_chain(*first);
        *first = 0;
    }
    return result;
}

/* ---- Operations ---- */

static void use(void *state)
{
    v = state;
}

static fat32_result_t finish(fat32_result_t result)
{
    return settle(result);
}

static fat32_result_t fat_stat(void *state, const char *path, fs_entry_t *entry)
{
    use(state);
    static found_t f;
    fat32_result_t result = lookup(path, &f);
    if (result == FAT32_OK)
        *entry = f.entry;
    return result;
}

static fat32_result_t fat_list(void *state, const char *path, fs_visit_t visit, void *context)
{
    use(state);
    static found_t f;
    fat32_result_t result = lookup(path, &f);
    if (result != FAT32_OK)
        return result;
    if (!(f.entry.flags & FS_ENTRY_DIRECTORY))
        return FAT32_NOT_DIRECTORY;
    scan_t s = {.visit = visit, .context = context};
    return scan(f.first, &s);
}

static fat32_result_t fat_read(void *state, const char *path, uint32_t offset, uint8_t *buffer,
                               uint32_t capacity, uint32_t *count)
{
    use(state);
    static found_t f;
    *count = 0;
    fat32_result_t result = lookup(path, &f);
    if (result != FAT32_OK)
        return result;
    if (f.entry.flags & FS_ENTRY_DIRECTORY)
        return FAT32_IS_DIRECTORY;
    if (offset >= f.entry.size || !capacity)
        return FAT32_OK;
    uint32_t length = f.entry.size - offset < capacity ? f.entry.size - offset : capacity;
    result = read_chain(f.first, offset, buffer, length);
    if (result == FAT32_OK)
        *count = length;
    return result;
}

static fat32_result_t fat_create(void *state, const char *path)
{
    use(state);
    place_t place;
    fat32_result_t result = prepare(path, &place);
    if (result != FAT32_OK)
        return finish(result);
    if (place.present)
        return finish(target_found.entry.flags & FS_ENTRY_DIRECTORY ? FAT32_IS_DIRECTORY : FAT32_OK);
    uint8_t raw[32];
    new_entry(raw, false, 0, 0);
    return finish(add_named(place.dir, place.name, raw, 0));
}

static fat32_result_t fat_write(void *state, const char *path, const uint8_t *data, uint32_t size)
{
    use(state);
    static place_t place;
    fat32_result_t result = prepare(path, &place);
    if (result != FAT32_OK)
        return finish(result);
    static found_t existing;
    existing = target_found;
    if (place.present && (existing.entry.flags & FS_ENTRY_DIRECTORY))
        return finish(FAT32_IS_DIRECTORY);
    if (place.present && (existing.raw[11] & 1))
        return finish(FAT32_PERMISSION);
    uint32_t first;
    result = settle(chain_from_buffer(data, size, &first));
    if (result != FAT32_OK)
        return finish(result);
    uint8_t raw[32];
    if (place.present)
    {
        fs_copy(raw, existing.raw, 32);
        stamp(raw, false);
    }
    else
        new_entry(raw, false, 0, 0);
    set_entry_cluster(raw, first);
    put32(raw + 28, size);
    result = place.present ? write_slot(existing.lba[existing.slots - 1], existing.offset[existing.slots - 1], raw)
                           : add_named(place.dir, place.name, raw, 0);
    if (result != FAT32_OK)
    {
        (void)free_chain(first);
        return finish(result);
    }
    if (!place.present)
        return finish(FAT32_OK);
    result = settle(FAT32_OK);
    return finish(result == FAT32_OK ? free_chain(existing.first) : result);
}

static fat32_result_t fat_make_directory(void *state, const char *path)
{
    use(state);
    place_t place;
    fat32_result_t result = prepare(path, &place);
    if (result != FAT32_OK)
        return finish(result);
    if (place.present)
        return finish(FAT32_EXISTS);
    uint32_t cluster;
    result = allocate_cluster(&cluster, true);
    if (result != FAT32_OK)
        return finish(result);
    uint8_t block[SECTOR];
    fs_zero(block, SECTOR);
    new_entry(block, true, cluster, 0);
    fs_copy(block, ".          ", 11);
    new_entry(block + 32, true, place.dir == root_dir() ? 0 : place.dir, 0);
    fs_copy(block + 32, "..         ", 11);
    if (!meta_write(cluster_lba(cluster), block))
    {
        (void)free_chain(cluster);
        return finish(FAT32_IO_ERROR);
    }
    result = settle(FAT32_OK);
    if (result == FAT32_OK)
    {
        uint8_t raw[32];
        new_entry(raw, true, cluster, 0);
        result = add_named(place.dir, place.name, raw, 0);
    }
    if (result != FAT32_OK)
        (void)free_chain(cluster);
    return finish(result);
}

static fat32_result_t directory_empty(uint32_t dir)
{
    position_t p;
    fat32_result_t result = dir_start(dir, &p);
    if (result != FAT32_OK)
        return result;
    for (;;)
    {
        uint8_t block[SECTOR];
        if (!meta_read(p.lba, block))
            return FAT32_IO_ERROR;
        for (unsigned offset = 0; offset < SECTOR; offset += 32)
        {
            const uint8_t *raw = block + offset;
            if (raw[0] == 0)
                return FAT32_OK;
            if (raw[0] == 0xE5 || raw[11] == 0x0F || (raw[11] & 0x08))
                continue;
            if (raw[0] == '.' && (raw[1] == ' ' || (raw[1] == '.' && raw[2] == ' ')))
                continue;
            return FAT32_NOT_EMPTY;
        }
        result = dir_advance(&p);
        if (result == FAT32_NOT_FOUND)
            return FAT32_OK;
        if (result != FAT32_OK)
            return result;
    }
}

static fat32_result_t fat_remove(void *state, const char *path, bool directory)
{
    use(state);
    static found_t f;
    fat32_result_t result = lookup(path, &f);
    if (result != FAT32_OK)
        return finish(result);
    if (!f.slots)
        return finish(FAT32_INVALID_NAME);
    bool is_directory = (f.entry.flags & FS_ENTRY_DIRECTORY) != 0;
    if (is_directory != directory)
        return finish(is_directory ? FAT32_IS_DIRECTORY : FAT32_NOT_DIRECTORY);
    if (f.raw[11] & 1)
        return finish(FAT32_PERMISSION);
    if (directory)
    {
        result = directory_empty(f.first);
        if (result != FAT32_OK)
            return finish(result);
    }
    result = settle(delete_slots(&f));
    if (result != FAT32_OK)
        return finish(result);
    return finish(free_chain(f.first));
}

static fat32_result_t fat_copy(void *state, const char *source, const char *destination)
{
    use(state);
    static found_t from;
    fat32_result_t result = lookup(source, &from);
    if (result != FAT32_OK)
        return finish(result);
    if (from.entry.flags & FS_ENTRY_DIRECTORY)
        return finish(FAT32_IS_DIRECTORY);
    place_t place;
    result = prepare(destination, &place);
    if (result == FAT32_OK && place.present)
        result = FAT32_EXISTS;
    if (result != FAT32_OK)
        return finish(result);
    uint32_t first;
    result = settle(chain_from_chain(from.first, from.entry.size, &first));
    if (result != FAT32_OK)
        return finish(result);
    uint8_t raw[32];
    new_entry(raw, false, first, from.entry.size);
    raw[11] = (uint8_t)(from.raw[11] & ~1u);
    put16(raw + 22, u16(from.raw + 22));
    put16(raw + 24, u16(from.raw + 24));
    result = add_named(place.dir, place.name, raw, 0);
    if (result != FAT32_OK)
        (void)free_chain(first);
    return finish(result);
}

static bool path_inside(const char *path, const char *directory)
{
    while (*path && *directory && upper(*path) == upper(*directory))
    {
        ++path;
        ++directory;
    }
    return !*directory && (*path == '/' || *path == '\0');
}

static fat32_result_t fat_move(void *state, const char *source, const char *destination)
{
    use(state);
    static found_t from;
    fat32_result_t result = lookup(source, &from);
    if (result != FAT32_OK)
        return finish(result);
    if (!from.slots)
        return finish(FAT32_INVALID_NAME);
    bool directory = (from.entry.flags & FS_ENTRY_DIRECTORY) != 0;
    if (directory && path_inside(destination, source) && !fs_same_name(destination, source))
        return finish(FAT32_INVALID_NAME);
    static place_t place;
    result = prepare(destination, &place);
    if (result != FAT32_OK)
        return finish(result);
    /* A new spelling of the same name is a rename of the entry itself. */
    bool same = place.present && target_found.dir == from.dir &&
                target_found.lba[target_found.slots - 1] == from.lba[from.slots - 1] &&
                target_found.offset[target_found.slots - 1] == from.offset[from.slots - 1];
    if (place.present && !same)
        return finish(FAT32_EXISTS);
    if (same && fs_same_bytes(target_found.entry.name, place.name))
        return finish(FAT32_OK);
    uint8_t raw[32];
    fs_copy(raw, from.raw, 32);
    /* The new entry is written before the old one goes, also for a new spelling in place. */
    static found_t created;
    result = settle(add_named(place.dir, place.name, raw, &created));
    if (result != FAT32_OK)
        return finish(result);
    if (directory && place.dir != from.dir)
    {
        uint8_t block[SECTOR];
        uint32_t lba = cluster_lba(from.first);
        if (!valid_cluster(from.first) || !meta_read(lba, block))
            result = FAT32_IO_ERROR;
        else
        {
            set_entry_cluster(block + 32, place.dir == root_dir() ? 0 : place.dir);
            result = meta_write(lba, block) ? FAT32_OK : FAT32_IO_ERROR;
        }
    }
    if (result == FAT32_OK)
        result = delete_slots(&from);
    else
        (void)delete_slots(&created);
    return finish(result);
}

static fat32_result_t fat_write_stream(void *state, const char *path, uint32_t size, fs_reader_t read,
                                       void *context)
{
    fat_t *self = state;
    use(self);
    if (self->cluster_bytes > sizeof(stage))
        return finish(FAT32_UNSUPPORTED);
    place_t place;
    fat32_result_t result = prepare(path, &place);
    if (result == FAT32_OK && place.present)
        result = FAT32_EXISTS;
    uint32_t first = 0;
    if (result == FAT32_OK)
        result = settle(allocate_chain(clusters_for(size), &first));
    if (result != FAT32_OK)
        return finish(result);
    uint8_t *incoming = fs_stream_take();
    use(self);
    uint32_t to = first;
    uint32_t position = 0;
    while (result == FAT32_OK && position < size)
    {
        uint32_t count = clusters_for(size - position);
        if (count > FS_STREAM_SIZE / self->cluster_bytes)
            count = FS_STREAM_SIZE / self->cluster_bytes;
        uint32_t bytes = size - position < count * self->cluster_bytes ? size - position : count * self->cluster_bytes;
        /* The volumes are free while the part arrives. */
        fat32_unlock();
        result = read(context, position, incoming, bytes);
        fat32_lock();
        use(self);
        if (result != FAT32_OK)
            break;
        fs_copy(stage, incoming, bytes);
        fs_zero(stage + bytes, count * self->cluster_bytes - bytes);
        result = stage_clusters(&to, count, true);
        position += bytes;
    }
    fs_stream_give();
    if (result == FAT32_OK)
    {
        /* The folder may have changed meanwhile. */
        result = prepare(path, &place);
        if (result == FAT32_OK && place.present)
            result = FAT32_EXISTS;
    }
    if (result == FAT32_OK)
        result = settle(FAT32_OK);
    if (result == FAT32_OK)
    {
        uint8_t raw[32];
        new_entry(raw, false, first, size);
        result = add_named(place.dir, place.name, raw, 0);
    }
    if (result != FAT32_OK)
        (void)free_chain(first);
    return finish(result);
}

static fat32_result_t fat_set_mode(void *state, const char *path, uint16_t mode)
{
    use(state);
    static found_t f;
    fat32_result_t result = lookup(path, &f);
    if (result != FAT32_OK)
        return result;
    if (!f.slots)
        return FAT32_INVALID_NAME;
    if (mode & 0200)
        f.raw[11] &= (uint8_t)~1u;
    else
        f.raw[11] |= 1;
    return finish(write_slot(f.lba[f.slots - 1], f.offset[f.slots - 1], f.raw));
}

static fat32_result_t fat_sync(void *state)
{
    use(state);
    fat32_result_t result = settle(FAT32_OK);
    if (result == FAT32_OK && v->bits == 32 && v->free_known && v->fsinfo_invalidated)
    {
        if (write_fsinfo(v->free, v->hint))
            v->fsinfo_invalidated = false;
        result = fs_flush(v->disk) ? FAT32_OK : FAT32_IO_ERROR;
    }
    return result;
}

/* ---- Mounting ---- */

static bool fat_mount(void *state, unsigned disk, uint32_t start, uint32_t count, bool *read_only, uint8_t *reason)
{
    (void)read_only, (void)reason;
    fat_t *f = state;
    uint8_t *b = sector;
    if (!fs_read(disk, start, 1, b) || u16(b + 510) != 0xAA55 || u16(b + 11) != SECTOR ||
        (b[0] != 0xEB && b[0] != 0xE9))
        return false;
    uint32_t spc = b[13];
    uint32_t reserved = u16(b + 14);
    uint32_t fats = b[16];
    uint32_t root_entries = u16(b + 17);
    uint32_t total = u16(b + 19) ? u16(b + 19) : u32(b + 32);
    uint32_t fat_size = u16(b + 22) ? u16(b + 22) : u32(b + 36);
    if (!spc || spc > 128 || (spc & (spc - 1)) || !reserved || !fats || fats > 4 || !fat_size || !total ||
        total > count)
        return false;
    uint32_t root_sectors = (root_entries * 32 + SECTOR - 1) / SECTOR;
    uint64_t overhead = (uint64_t)reserved + (uint64_t)fats * fat_size + root_sectors;
    if (overhead >= total)
        return false;
    uint32_t clusters = (total - (uint32_t)overhead) / spc;
    uint8_t bits = clusters < 4085 ? 12 : clusters < 65525 ? 16 : 32;
    if (bits == 32 && (root_entries || u16(b + 22) || u16(b + 42)))
        return false;
    if (bits != 32 && !root_entries)
        return false;
    if (clusters > 0x0FFFFFF5u || (uint64_t)(clusters + 2) * bits > (uint64_t)fat_size * SECTOR * 8)
        return false;
    uint32_t root_cluster = bits == 32 ? u32(b + 44) : 0;
    if (bits == 32 && (root_cluster < 2 || root_cluster - 2 >= clusters))
        return false;
    uint16_t flags = bits == 32 ? u16(b + 40) : 0;
    unsigned active = (flags & 0x80) ? flags & 0x0F : 0;
    if (active >= fats)
        return false;
    *f = (fat_t){.disk = disk,
                 .start = start,
                 .total = total,
                 .bits = bits,
                 .fat_count = (uint8_t)fats,
                 .mirror = (flags & 0x80) == 0,
                 .fat_start = start + reserved + active * fat_size,
                 .fat_base = start + reserved,
                 .fat_sectors = fat_size,
                 .root_lba = start + reserved + fats * fat_size,
                 .root_sectors = root_sectors,
                 .root_cluster = root_cluster,
                 .data_start = start + (uint32_t)overhead,
                 .clusters = clusters,
                 .spc = spc,
                 .cluster_bytes = spc * SECTOR,
                 .reserved = (uint16_t)reserved,
                 .fsinfo = bits == 32 ? u16(b + 48) : 0,
                 .backup = bits == 32 ? u16(b + 50) : 0,
                 .hint = 2};
    unsigned label_at = bits == 32 ? 71 : 43;
    if (b[label_at - 5] == 0x29)
    {
        fs_copy(f->label, b + label_at, 11);
        unsigned length = 11;
        while (length && f->label[length - 1] == ' ')
            --length;
        f->label[length] = '\0';
        if (fs_same_bytes(f->label, "NO NAME"))
            f->label[0] = '\0';
    }
    use(f);
    forget(f);
    /* The label in the root folder wins, as in other systems. */
    position_t p;
    uint8_t block[SECTOR];
    if (dir_start(root_dir(), &p) == FAT32_OK && meta_read(p.lba, block))
        for (unsigned offset = 0; offset < SECTOR && block[offset]; offset += 32)
            if (block[offset] != 0xE5 && block[offset + 11] != 0x0F && (block[offset + 11] & 0x08))
            {
                fs_copy(f->label, block + offset, 11);
                unsigned length = 11;
                while (length && f->label[length - 1] == ' ')
                    --length;
                f->label[length] = '\0';
                break;
            }
    return true;
}

static void fat_unmount(void *state)
{
    use(state);
    (void)fat_write_back(v);
    (void)fs_flush(v->disk);
    forget(v);
}

static uint32_t kib(uint32_t clusters)
{
    return v->cluster_bytes >= 1024 ? clusters * (v->cluster_bytes / 1024u) : clusters / (1024u / v->cluster_bytes);
}

static void fat_info(void *state, fs_volume_t *volume)
{
    use(state);
    volume->type = v->bits == 12 ? FS_TYPE_FAT12 : v->bits == 16 ? FS_TYPE_FAT16 : FS_TYPE_FAT32;
    fs_copy_text(volume->label, v->label, sizeof(volume->label));
    volume->cluster_size = v->cluster_bytes;
    volume->total_kib = kib(v->clusters);
    if (count_free() == FAT32_OK)
        volume->free_kib = kib(v->free);
}

fat32_result_t fat_check(unsigned disk, uint32_t start, uint32_t count, bool repair,
                         void (*report)(const char *line), uint32_t *problems);

const fs_driver_t fat_driver = {
    .type_hint = FS_TYPE_FAT32,
    .case_sensitive = false,
    .mount = fat_mount,
    .unmount = fat_unmount,
    .info = fat_info,
    .stat = fat_stat,
    .list = fat_list,
    .read = fat_read,
    .create = fat_create,
    .write = fat_write,
    .write_stream = fat_write_stream,
    .make_directory = fat_make_directory,
    .remove = fat_remove,
    .move = fat_move,
    .copy = fat_copy,
    .set_mode = fat_set_mode,
    .sync = fat_sync,
    .check = fat_check,
};

/* ---- Checking ---- */

/* fat_check: walks every folder from the root, marks the clusters each chain uses and reports
   chains that cross each other or run out of the volume, files whose size does not fit their
   chain, and clusters no entry reaches. With repair, lost clusters are freed and broken chains
   are cut where they break. */
static fat_t checked;
static uint32_t check_problems;
static void (*check_report)(const char *line);
static bool check_repair;

static void say(const char *a, const char *b)
{
    char line[160];
    unsigned at = 0;
    for (const char *p = a; *p && at < sizeof(line) - 1; ++p)
        line[at++] = *p;
    for (const char *p = b; p && *p && at < sizeof(line) - 1; ++p)
        line[at++] = *p;
    line[at] = '\0';
    if (check_report)
        check_report(line);
}

static bool mark(uint32_t cluster)
{
    uint32_t index = cluster - 2;
    return !fs_map_bit(index, true);
}

/* Marks the chain; returns its length in clusters and cuts it when broken. */
static uint32_t walk_chain(uint32_t first, const char *path)
{
    uint32_t length = 0, cluster = first, previous = 0;
    while (valid_cluster(cluster))
    {
        if (!mark(cluster))
        {
            ++check_problems;
            say("Clusters used twice: ", path);
            if (check_repair && previous)
                (void)fat_set(previous, EOC);
            return length;
        }
        ++length;
        uint32_t next;
        if (fat_get(cluster, &next) != FAT32_OK)
            return length;
        if (next >= 0x0FFFFFF8)
            return length;
        if (!valid_cluster(next))
        {
            ++check_problems;
            say("Broken chain: ", path);
            if (check_repair)
                (void)fat_set(cluster, EOC);
            return length;
        }
        previous = cluster;
        cluster = next;
        if ((length & 1023) == 0)
            fat32_pause();
    }
    return length;
}

static char check_path[FS_PATH_CAPACITY];

#define CHECK_DEPTH 24u
static uint8_t check_blocks[CHECK_DEPTH][SECTOR];

static void check_folder(uint32_t dir, unsigned depth)
{
    if (depth >= CHECK_DEPTH)
        return;
    position_t p;
    if (dir_start(dir, &p) != FAT32_OK)
        return;
    unsigned path_length = fs_length(check_path);
    uint8_t *block = check_blocks[depth];
    for (;;)
    {
        if (!meta_read(p.lba, block))
            return;
        for (unsigned offset = 0; offset < SECTOR; offset += 32)
        {
            uint8_t *raw = block + offset;
            if (raw[0] == 0)
                return;
            if (raw[0] == 0xE5 || raw[11] == 0x0F || (raw[11] & 0x08))
                continue;
            if (raw[0] == '.' && (raw[1] == ' ' || raw[1] == '.'))
                continue;
            char name[13];
            short_text(raw, name, false);
            unsigned length = fs_length(name);
            if (path_length + 1 + length < sizeof(check_path))
            {
                check_path[path_length] = '/';
                fs_copy(check_path + path_length + 1, name, length + 1);
            }
            uint32_t first = entry_cluster(raw);
            uint32_t chain = first ? walk_chain(first, check_path) : 0;
            if (raw[11] & 0x10)
            {
                if (valid_cluster(first))
                {
                    check_folder(first, depth + 1);
                    (void)meta_read(p.lba, block);
                }
            }
            else
            {
                uint32_t size = u32(raw + 28);
                uint32_t need = clusters_for(size);
                if (chain != need)
                {
                    ++check_problems;
                    say("Size does not fit the chain: ", check_path);
                    if (check_repair)
                    {
                        uint32_t fixed = chain * v->cluster_bytes < size ? chain * v->cluster_bytes : size;
                        put32(raw + 28, fixed);
                        if (!chain)
                            set_entry_cluster(raw, 0);
                        (void)meta_write(p.lba, block);
                    }
                }
            }
            check_path[path_length] = '\0';
        }
        if (dir_advance(&p) != FAT32_OK)
            return;
    }
}

fat32_result_t fat_check(unsigned disk, uint32_t start, uint32_t count, bool repair,
                         void (*report)(const char *line), uint32_t *problems)
{
    bool read_only = false;
    uint8_t reason = 0;
    if (!fat_mount(&checked, disk, start, count, &read_only, &reason))
        return FAT32_UNSUPPORTED;
    if (!fs_map_take(checked.clusters))
    {
        fat_unmount(&checked);
        return FAT32_TOO_LARGE;
    }
    check_problems = 0;
    check_report = report;
    check_repair = repair;
    check_path[0] = '\0';
    use(&checked);
    if (checked.bits == 32)
        (void)walk_chain(checked.root_cluster, "/");
    check_folder(root_dir(), 0);
    uint32_t lost = 0;
    for (uint32_t cluster = 2; cluster - 2 < checked.clusters; ++cluster)
    {
        uint32_t index = cluster - 2;
        if (fs_map_bit(index, false))
            continue;
        uint32_t value;
        if (fat_get(cluster, &value) != FAT32_OK)
            break;
        if (value && value != BAD)
        {
            ++lost;
            if (repair)
                (void)fat_set(cluster, 0);
        }
    }
    if (lost)
    {
        ++check_problems;
        char number[12];
        unsigned at = 11;
        number[at] = '\0';
        uint32_t x = lost;
        do
            number[--at] = (char)('0' + x % 10);
        while (x /= 10);
        say("Lost clusters: ", number + at);
    }
    if (repair)
        (void)invalidate_fsinfo();
    fat32_result_t result = settle(FAT32_OK);
    fat_unmount(&checked);
    fs_map_release();
    *problems = check_problems;
    return result;
}
