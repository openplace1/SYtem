#include "bios_core.h"
#include "flip.h"

static uint16_t u16(const uint8_t *p)
{
    return (uint16_t)(p[0] | p[1] << 8);
}

static uint32_t u32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t u64(const uint8_t *p)
{
    return (uint64_t)u32(p) | (uint64_t)u32(p + 4) << 32;
}

/* ------------------------------------------------------------------ E820 */

static uint32_t type_of(uint32_t type)
{
    return type == 1 || type == 3 || type == 4 || type == 5 ? type : 2;
}

/* where entries overlap: RAM loses to everything, reserved wins over the rest */
static unsigned strictness(uint32_t type)
{
    return type == 1 ? 1 : type == 3 ? 2 : type == 4 ? 3 : type == 5 ? 4 : 5;
}

#define E820_LIMIT 128

uint32_t syboot_e820_map(const syboot_e820_t *entries, uint32_t count, multiboot_region_t *out, uint32_t capacity)
{
    if (count > E820_LIMIT)
        count = E820_LIMIT;
    /* the edges of all entries, sorted; between two edges one type holds */
    static uint64_t edges[2 * E820_LIMIT];
    uint32_t n = 0;
    for (uint32_t i = 0; i < count; ++i)
    {
        if (!entries[i].length || entries[i].base + entries[i].length < entries[i].base)
            continue;
        edges[n++] = entries[i].base;
        edges[n++] = entries[i].base + entries[i].length;
    }
    for (uint32_t i = 1; i < n; ++i)
        for (uint32_t j = i; j > 0 && edges[j - 1] > edges[j]; --j)
        {
            uint64_t t = edges[j - 1];
            edges[j - 1] = edges[j];
            edges[j] = t;
        }
    uint32_t written = 0;
    for (uint32_t i = 0; i + 1 < n; ++i)
    {
        uint64_t from = edges[i], to = edges[i + 1];
        if (from == to)
            continue;
        uint32_t type = 0;
        for (uint32_t k = 0; k < count; ++k)
        {
            const syboot_e820_t *e = &entries[k];
            if (e->length && e->base <= from && e->base + e->length >= to &&
                (!type || strictness(type_of(e->type)) > strictness(type)))
                type = type_of(e->type);
        }
        if (!type)
            continue; /* a hole */
        if (written && out[written - 1].type == type && out[written - 1].address + out[written - 1].length == from)
        {
            out[written - 1].length += to - from;
            continue;
        }
        if (written == capacity)
            break;
        out[written++] = (multiboot_region_t){.size = 20, .address = from, .length = to - from, .type = type};
    }
    return written;
}

/* ------------------------------------------------------------------ partitions */

static const uint8_t esp_guid[16] = {0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11,
                                     0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B};
static const uint8_t data_guid[16] = {0xA2, 0xA0, 0xD0, 0xEB, 0xE5, 0xB9, 0x33, 0x44,
                                      0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7};

static bool same16(const uint8_t *a, const uint8_t *b)
{
    for (int i = 0; i < 16; ++i)
        if (a[i] != b[i])
            return false;
    return true;
}

uint32_t syboot_partitions(syboot_read_t read, void *context, syboot_partition_t *out, uint32_t capacity)
{
    static uint8_t sector[512];
    if (!read(context, 0, 1, sector) || sector[510] != 0x55 || sector[511] != 0xAA)
        return 0;
    bool gpt = false;
    for (int i = 0; i < 4; ++i)
        gpt = gpt || sector[446 + i * 16 + 4] == 0xEE;
    uint32_t found = 0;
    if (!gpt)
    {
        for (int i = 0; i < 4 && found < capacity; ++i)
        {
            const uint8_t *e = sector + 446 + i * 16;
            uint8_t type = e[4];
            if ((type == 0x0B || type == 0x0C || type == 0x06 || type == 0x0E || type == 0xEF) && u32(e + 8) && u32(e + 12))
                out[found++] = (syboot_partition_t){u32(e + 8), u32(e + 12)};
        }
        return found;
    }
    static uint8_t header[512];
    if (!read(context, 1, 1, header) || u64(header) != 0x5452415020494645ull) /* "EFI PART" */
        return 0;
    uint64_t entries = u64(header + 72);
    uint32_t count = u32(header + 80), size = u32(header + 84);
    if (size < 128 || size > 512 || 512 % size || count > 1024)
        return 0;
    uint32_t per_sector = 512 / size;
    for (uint32_t i = 0; i < count && found < capacity; ++i)
    {
        if (i % per_sector == 0 && !read(context, entries + i / per_sector, 1, sector))
            break;
        const uint8_t *e = sector + (i % per_sector) * size;
        uint64_t first = u64(e + 32), last = u64(e + 40);
        if ((same16(e, esp_guid) || same16(e, data_guid)) && first && last >= first)
            out[found++] = (syboot_partition_t){first, last - first + 1};
    }
    return found;
}

/* ------------------------------------------------------------------ FAT32 */

bool syboot_fat_open(syboot_fat_t *fat, syboot_read_t read, void *context, uint64_t start)
{
    *fat = (syboot_fat_t){.read = read, .context = context, .start = start, .fat_cached = ~0ull};
    uint8_t *b = fat->sector;
    if (!read(context, start, 1, b) || b[510] != 0x55 || b[511] != 0xAA)
        return false;
    uint32_t sector_bytes = u16(b + 11), cluster = b[13], reserved = u16(b + 14), fats = b[16];
    uint32_t root_entries = u16(b + 17), fat16_size = u16(b + 22), fat_size = u32(b + 36);
    uint32_t total = u16(b + 19) ? u16(b + 19) : u32(b + 32);
    if (sector_bytes != 512 || !cluster || (cluster & (cluster - 1)) || cluster > 128 || !reserved || !fats ||
        fats > 2 || root_entries || fat16_size || !fat_size)
        return false; /* FAT32 only */
    uint64_t data = (uint64_t)reserved + (uint64_t)fats * fat_size;
    if (total <= data)
        return false;
    fat->cluster_sectors = cluster;
    fat->fat = start + reserved;
    fat->data = start + data;
    fat->root = u32(b + 44);
    uint32_t clusters = (uint32_t)(total - data) / cluster; /* total fits 32 bits, so this does */
    if (clusters > 0x0FFFFFF0u || (uint64_t)fat_size * 128u < (uint64_t)clusters + 2u)
        return false;
    fat->clusters = clusters + 2u;
    return fat->root >= 2 && fat->root < fat->clusters;
}

/* The cluster after c, 0 at the end or when it is broken */
static uint32_t next_cluster(syboot_fat_t *fat, uint32_t c)
{
    uint64_t sector = fat->fat + c / 128u;
    if (sector != fat->fat_cached)
    {
        if (!fat->read(fat->context, sector, 1, fat->fat_sector))
            return 0;
        fat->fat_cached = sector;
    }
    uint32_t next = u32(fat->fat_sector + (c % 128u) * 4u) & 0x0FFFFFFFu;
    return next >= 2 && next < fat->clusters ? next : 0;
}

static uint64_t cluster_sector(const syboot_fat_t *fat, uint32_t c)
{
    return fat->data + (uint64_t)(c - 2u) * fat->cluster_sectors;
}

static char upper(char c)
{
    return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
}

/* "kernel.elf" as the 11 bytes of a directory entry; false when it is no 8.3 name */
static bool short_name(const char *name, unsigned length, uint8_t out[11])
{
    for (int i = 0; i < 11; ++i)
        out[i] = ' ';
    unsigned i = 0, k = 0;
    for (; i < length && name[i] != '.'; ++i)
        if (k == 8)
            return false;
        else
            out[k++] = (uint8_t)upper(name[i]);
    if (!k)
        return false;
    if (i < length)
    {
        ++i;
        for (k = 8; i < length; ++i)
            if (k == 11 || name[i] == '.')
                return false;
            else
                out[k++] = (uint8_t)upper(name[i]);
    }
    return true;
}

/* The entry named name in the folder that starts at cluster */
static bool find_in(syboot_fat_t *fat, uint32_t cluster, const uint8_t name[11], syboot_file_t *file)
{
    for (unsigned clusters = 0; cluster && clusters < 65536u; ++clusters, cluster = next_cluster(fat, cluster))
        for (uint32_t s = 0; s < fat->cluster_sectors; ++s)
        {
            if (!fat->read(fat->context, cluster_sector(fat, cluster) + s, 1, fat->sector))
                return false;
            for (unsigned e = 0; e < 16; ++e)
            {
                const uint8_t *d = fat->sector + e * 32u;
                if (d[0] == 0)
                    return false;
                if (d[0] == 0xE5 || d[11] == 0x0F || (d[11] & 0x08))
                    continue;
                bool same = true;
                for (int i = 0; i < 11 && same; ++i)
                    same = d[i] == name[i];
                if (!same)
                    continue;
                file->cluster = (uint32_t)u16(d + 20) << 16 | u16(d + 26);
                file->size = u32(d + 28);
                file->directory = (d[11] & 0x10) != 0;
                return true;
            }
        }
    return false;
}

bool syboot_fat_find(syboot_fat_t *fat, const char *path, syboot_file_t *file)
{
    *file = (syboot_file_t){.cluster = fat->root, .directory = true};
    for (const char *p = path; *p;)
    {
        while (*p == '\\' || *p == '/')
            ++p;
        if (!*p)
            break;
        unsigned length = 0;
        while (p[length] && p[length] != '\\' && p[length] != '/')
            ++length;
        uint8_t name[11];
        if (!file->directory || !short_name(p, length, name) || !find_in(fat, file->cluster, name, file))
            return false;
        if (file->directory && !file->cluster)
            file->cluster = fat->root; /* ".." of a folder in the root */
        p += length;
    }
    return !file->directory || file->cluster;
}

bool syboot_fat_read(syboot_fat_t *fat, const syboot_file_t *file, uint32_t offset, uint32_t size, void *out)
{
    if (file->directory || offset > file->size || size > file->size - offset)
        return false;
    uint8_t *to = out;
    uint32_t cluster_bytes = fat->cluster_sectors * 512u;
    uint32_t cluster = file->cluster, at = 0; /* at: the file offset where cluster starts */
    while (size && cluster && at + cluster_bytes <= offset)
    {
        cluster = next_cluster(fat, cluster);
        at += cluster_bytes;
    }
    while (size)
    {
        if (!cluster)
            return false;
        uint32_t inside = offset - at;
        if (inside % 512u == 0 && size >= 512u)
        {
            /* whole sectors straight into out, over clusters that follow each other */
            uint32_t sectors = (cluster_bytes - inside) / 512u, run_end = cluster;
            uint64_t first = cluster_sector(fat, cluster) + inside / 512u;
            while (sectors * 512u < size && sectors < 32768u)
            {
                uint32_t next = next_cluster(fat, run_end);
                if (next != run_end + 1u)
                    break;
                run_end = next;
                sectors += fat->cluster_sectors;
            }
            if (sectors * 512u > size)
                sectors = size / 512u;
            if (!fat->read(fat->context, first, sectors, to))
                return false;
            to += sectors * 512u;
            offset += sectors * 512u;
            size -= sectors * 512u;
        }
        else
        {
            if (!fat->read(fat->context, cluster_sector(fat, cluster) + inside / 512u, 1, fat->sector))
                return false;
            uint32_t from = inside % 512u, part = 512u - from < size ? 512u - from : size;
            for (uint32_t i = 0; i < part; ++i)
                to[i] = fat->sector[from + i];
            to += part;
            offset += part;
            size -= part;
        }
        while (size && cluster && at + cluster_bytes <= offset)
        {
            cluster = next_cluster(fat, cluster);
            at += cluster_bytes;
        }
    }
    return true;
}

/* ------------------------------------------------------------------ VBE */

bool syboot_edid_size(const uint8_t edid[128], uint32_t *width, uint32_t *height)
{
    static const uint8_t magic[8] = {0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0};
    uint8_t sum = 0;
    for (int i = 0; i < 128; ++i)
        sum = (uint8_t)(sum + edid[i]);
    for (int i = 0; i < 8; ++i)
        if (edid[i] != magic[i])
            return false;
    const uint8_t *t = edid + 54;
    if (sum || (!t[0] && !t[1]))
        return false;
    *width = (uint32_t)t[2] | (uint32_t)(t[4] >> 4) << 8;
    *height = (uint32_t)t[5] | (uint32_t)(t[7] >> 4) << 8;
    return *width && *height;
}

/* ------------------------------------------------------------------ the Video BIOS Table */

static bool plausible(uint32_t width, uint32_t height)
{
    return width >= 320 && width <= 8192 && height >= 200 && height <= 8192;
}

bool syboot_vbt_panel(const uint8_t *rom, uint32_t size, uint32_t *width, uint32_t *height)
{
    static const char vbt_sign[4] = {'$', 'V', 'B', 'T'};
    static const char bdb_sign[16] = {'B', 'I', 'O', 'S', '_', 'D', 'A', 'T', 'A', '_', 'B', 'L', 'O', 'C', 'K', ' '};
    for (uint32_t at = 0; at + 48 <= size; ++at)
    {
        bool same = true;
        for (int i = 0; i < 4 && same; ++i)
            same = rom[at + i] == (uint8_t)vbt_sign[i];
        if (!same)
            continue;
        const uint8_t *vbt = rom + at;
        uint32_t vbt_size = u16(vbt + 24), bdb_at = u32(vbt + 28);
        if (vbt_size > size - at || bdb_at + 22 > vbt_size)
            continue;
        const uint8_t *bdb = vbt + bdb_at;
        for (int i = 0; i < 16 && same; ++i)
            same = bdb[i] == (uint8_t)bdb_sign[i];
        uint32_t header = u16(bdb + 18), bdb_size = u16(bdb + 20);
        if (!same || header < 22 || bdb_size > vbt_size - bdb_at || header >= bdb_size)
            continue;
        /* the blocks: id, 16-bit size, data */
        const uint8_t *options = 0, *pointers = 0, *data = 0;
        uint32_t pointers_size = 0, data_size = 0, data_at = 0;
        for (uint32_t b = header; b + 3 <= bdb_size;)
        {
            uint32_t id = bdb[b], length = u16(bdb + b + 1);
            if (b + 3 + length > bdb_size)
                break;
            if (id == 40 && length >= 1)
                options = bdb + b + 3;
            else if (id == 41)
                pointers = bdb + b + 3, pointers_size = length;
            else if (id == 42)
                data = bdb + b + 3, data_size = length, data_at = b + 3;
            b += 3 + length;
        }
        if (!options || !pointers || !data)
            continue;
        uint32_t type = options[0];
        if (type >= 16 || type >= pointers[0] || 1 + (type + 1) * 9 > pointers_size)
            continue;
        const uint8_t *entry = pointers + 1 + type * 9;
        /* offsets count from the BIOS_DATA_BLOCK; some tables count from block 42's data */
        uint32_t fp = u16(entry), dvo = u16(entry + 3);
        if (fp >= data_at)
            fp -= data_at, dvo = dvo >= data_at ? dvo - data_at : dvo;
        if (dvo + 18 <= data_size)
        {
            const uint8_t *t = data + dvo;
            uint32_t w = (uint32_t)t[2] | (uint32_t)(t[4] >> 4) << 8, h = (uint32_t)t[5] | (uint32_t)(t[7] >> 4) << 8;
            if ((t[0] || t[1]) && plausible(w, h))
            {
                *width = w, *height = h;
                return true;
            }
        }
        if (fp + 4 <= data_size && plausible(u16(data + fp), u16(data + fp + 2)))
        {
            *width = u16(data + fp), *height = u16(data + fp + 2);
            return true;
        }
    }
    return false;
}

const char *syboot_native_plan(const gpu_pipe_t *pipe, uint32_t framebuffer, uint32_t aperture, const uint32_t *gtt,
                               uint32_t entries, const multiboot_region_t *regions, uint32_t region_count,
                               gpu_plan_t *plan)
{
    if (!pipe->active || !pipe->plane)
        return "the pipe is off";
    if (framebuffer < aperture || (pipe->surface & ~0xFFFu) != framebuffer - aperture)
        return "the pipe does not show the VBE framebuffer";
    if (!pipe->fitted || (pipe->source_width == pipe->width && pipe->source_height == pipe->height))
        return "nothing is scaled";
    uint32_t offset = framebuffer - aperture;
    if (!gpu_native_plan(pipe, 4096, offset, plan))
        return "no plan for the pipe's size";
    uint32_t pages = (plan->stride * plan->height + 4095u) / 4096u;
    uint64_t memory = 0;
    if (offset / 4096u + pages > entries || !flip_gtt_linear(gtt + offset / 4096u, pages, &memory))
        return "the GTT does not map graphics memory behind the framebuffer";
    uint64_t end = memory + (uint64_t)pages * 4096u;
    for (uint32_t i = 0; i < region_count; ++i)
        if (regions[i].type == 1 && regions[i].address < end && regions[i].address + regions[i].length > memory)
            return "the memory behind the framebuffer is RAM";
    return 0;
}

int syboot_vbe_pick(const syboot_vbe_mode_t *modes, uint32_t count, uint32_t want_width, uint32_t want_height)
{
    const uint32_t sizes[3][2] = {{want_width, want_height}, {1024, 768}, {800, 600}};
    for (int s = 0; s < 3; ++s)
        for (uint32_t i = 0; i < count; ++i)
        {
            const syboot_vbe_mode_t *m = &modes[i];
            /* supported, colour, graphics, linear framebuffer */
            bool usable = (m->attributes & 0x99u) == 0x99u && m->bpp == 32 && m->memory_model == 6 && m->framebuffer &&
                          m->pitch >= m->width * 4u;
            if (usable && sizes[s][0] && m->width == sizes[s][0] && m->height == sizes[s][1])
                return (int)i;
        }
    return -1;
}
