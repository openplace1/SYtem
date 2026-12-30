#include "mkfs.h"

/* ext4 without a journal: extents, metadata checksums, 256-byte inodes, sparse superblock
   copies, folder indexes allowed. Every group has its own bitmaps and inode table; all bitmaps
   are written, inode tables after group 0 are left for Linux to clear later (their unused
   inodes are counted as unused, so nothing reads them). */

#define SECTOR 512u
#define MAX_BLOCK 4096u
#define INODE_SIZE 256u
#define FIRST_INODE 11u

static uint8_t block[MAX_BLOCK];
static uint8_t sb[1024];
static uint8_t gdt[MAX_BLOCK];
static uint8_t zeros[16 * MAX_BLOCK];

static void zero(void *target, uint32_t count)
{
    uint8_t *to = target;
    for (uint32_t i = 0; i < count; ++i)
        to[i] = 0;
}

static void copy(void *target, const void *source, uint32_t count)
{
    uint8_t *to = target;
    const uint8_t *from = source;
    for (uint32_t i = 0; i < count; ++i)
        to[i] = from[i];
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

static uint32_t crc32c(uint32_t crc, const void *data, uint32_t size)
{
    static uint32_t table[256];
    if (!table[1])
        for (uint32_t i = 0; i < 256; ++i)
        {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k)
                c = c & 1 ? (c >> 1) ^ 0x82F63B78u : c >> 1;
            table[i] = c;
        }
    const uint8_t *bytes = data;
    for (uint32_t i = 0; i < size; ++i)
        crc = table[(crc ^ bytes[i]) & 0xFF] ^ (crc >> 8);
    return crc;
}

static uint32_t crc_u32(uint32_t crc, uint32_t value)
{
    uint8_t b[4];
    put32(b, value);
    return crc32c(crc, b, 4);
}

typedef struct
{
    const mkfs_options_t *o;
    uint32_t bs, spb, blocks, first_data, bpg, ipg, groups, gdt_blocks, table_blocks, seed;
} layout_t;

static layout_t L;

static bool put_blocks(uint32_t first, uint32_t count, const void *data)
{
    return L.o->write(L.o->context, first * L.spb, count * L.spb, data);
}

static bool clear_blocks(uint32_t first, uint32_t count)
{
    uint32_t per = sizeof(zeros) / L.bs;
    while (count)
    {
        uint32_t part = count < per ? count : per;
        if (!put_blocks(first, part, zeros))
            return false;
        first += part;
        count -= part;
    }
    return true;
}

static bool power_of(uint32_t value, uint32_t base)
{
    while (value > 1 && value % base == 0)
        value /= base;
    return value == 1;
}

static bool has_super(uint32_t group)
{
    return group <= 1 || ((group & 1) && (power_of(group, 3) || power_of(group, 5) || power_of(group, 7)));
}

static uint32_t group_first(uint32_t group)
{
    return L.first_data + group * L.bpg;
}

static uint32_t group_size(uint32_t group)
{
    return group + 1 < L.groups ? L.bpg : L.blocks - group_first(group);
}

/* where a group's block bitmap, inode bitmap and inode table start */
static uint32_t group_meta(uint32_t group)
{
    return group_first(group) + (has_super(group) ? 1 + L.gdt_blocks : 0);
}

static void set_bits(uint8_t *bitmap, uint32_t first, uint32_t count)
{
    for (uint32_t i = first; i < first + count; ++i)
        bitmap[i / 8] = (uint8_t)(bitmap[i / 8] | 1u << (i % 8));
}

static uint32_t inode_seed(uint32_t number, uint32_t generation)
{
    return crc_u32(crc_u32(L.seed, number), generation);
}

static void seal_inode(uint8_t *inode, uint32_t number)
{
    put16(inode + 0x7C, 0);
    put16(inode + 0x82, 0);
    uint32_t c = crc32c(inode_seed(number, 0), inode, INODE_SIZE);
    put16(inode + 0x7C, c & 0xFFFF);
    put16(inode + 0x82, c >> 16);
}

static void dir_tail(uint8_t *data, uint32_t number)
{
    uint8_t *t = data + L.bs - 12;
    put32(t, 0);
    put16(t + 4, 12);
    t[6] = 0;
    t[7] = 0xDE;
    put32(t + 8, crc32c(inode_seed(number, 0), data, L.bs - 12));
}

static void dir_entry(uint8_t *e, uint32_t inode, uint32_t length, const char *name)
{
    uint32_t n = 0;
    while (name[n])
        ++n;
    put32(e, inode);
    put16(e + 4, length);
    e[6] = (uint8_t)n;
    e[7] = 2;
    copy(e + 8, name, n);
}

static void dir_inode(uint8_t *inode, uint16_t mode, uint16_t links, uint32_t data_block, uint32_t now)
{
    zero(inode, INODE_SIZE);
    put16(inode, mode);
    put32(inode + 0x04, L.bs);
    put32(inode + 0x08, now);
    put32(inode + 0x0C, now);
    put32(inode + 0x10, now);
    put16(inode + 0x1A, links);
    put32(inode + 0x1C, L.spb);
    put32(inode + 0x20, 0x80000); /* extents */
    uint8_t *h = inode + 0x28;
    put16(h, 0xF30A);
    put16(h + 2, 1);
    put16(h + 4, 4);
    put32(h + 12, 0);
    put16(h + 16, 1);
    put32(h + 20, data_block);
    put16(inode + 0x80, 32);
    put32(inode + 0x90, now);
}

mkfs_result_t mkfs_ext4(const mkfs_options_t *o)
{
    zero(&L, sizeof(L));
    L.o = o;
    L.bs = o->cluster_size ? o->cluster_size : o->sectors < 2u * 65536u ? 1024u : 4096u;
    if (L.bs != 1024 && L.bs != 2048 && L.bs != 4096)
        return MKFS_BAD_OPTION;
    L.spb = L.bs / SECTOR;
    L.blocks = o->sectors / L.spb;
    L.first_data = L.bs == 1024 ? 1 : 0;
    L.bpg = L.bs * 8;
    if (L.blocks < 512)
        return MKFS_TOO_SMALL;
    /* one inode per 16 KiB, a whole number of inode table blocks per group */
    uint32_t inodes_per_block = L.bs / INODE_SIZE;
    for (;;)
    {
        L.groups = (L.blocks - L.first_data + L.bpg - 1) / L.bpg;
        uint32_t bytes_per_group = L.bpg * L.bs;
        L.ipg = bytes_per_group / 16384u;
        if (L.ipg < 16)
            L.ipg = 16;
        L.ipg = (L.ipg + inodes_per_block - 1) / inodes_per_block * inodes_per_block;
        L.ipg = (L.ipg + 7) / 8 * 8;
        if (L.ipg > L.bs * 8)
            L.ipg = L.bs * 8;
        L.table_blocks = L.ipg * INODE_SIZE / L.bs;
        L.gdt_blocks = (L.groups * 32 + L.bs - 1) / L.bs;
        /* the last group must hold its own metadata and some room */
        uint32_t last = L.groups - 1;
        uint32_t need = (has_super(last) ? 1 + L.gdt_blocks : 0) + 2 + L.table_blocks + 64;
        if (group_size(last) >= need)
            break;
        if (L.groups == 1)
            return MKFS_TOO_SMALL;
        L.blocks = group_first(last);
    }
    if ((uint64_t)L.groups * L.ipg > 0xFFFFFFFFull)
        return MKFS_TOO_LARGE;

    uint32_t now = o->now;
    uint8_t uuid[16];
    uint32_t mix = o->serial ^ now ^ 0x9E3779B9u;
    for (unsigned i = 0; i < 16; ++i)
    {
        mix = mix * 1103515245u + 12345u + i;
        uuid[i] = (uint8_t)(mix >> 16);
    }
    uuid[6] = (uint8_t)((uuid[6] & 0x0F) | 0x40);
    uuid[8] = (uint8_t)((uuid[8] & 0x3F) | 0x80);
    L.seed = crc32c(0xFFFFFFFFu, uuid, 16);

    /* group 0: the root folder and lost+found right after the inode table */
    uint32_t root_block = group_meta(0) + 2 + L.table_blocks;
    uint32_t found_block = root_block + 1;

    /* descriptors and bitmaps */
    uint32_t free_blocks = 0;
    for (uint32_t g = 0; g < L.groups; ++g)
    {
        uint32_t meta = group_meta(g);
        uint32_t used = meta - group_first(g) + 2 + L.table_blocks + (g == 0 ? 2 : 0);
        uint32_t size = group_size(g);
        /* block bitmap */
        zero(block, L.bs);
        set_bits(block, 0, used);
        set_bits(block, size, L.bs * 8 - size);
        uint32_t block_csum = crc32c(L.seed, block, L.bpg / 8);
        if (!put_blocks(meta, 1, block))
            return MKFS_WRITE_ERROR;
        /* inode bitmap */
        zero(block, L.bs);
        if (g == 0)
            set_bits(block, 0, FIRST_INODE);
        set_bits(block, L.ipg, L.bs * 8 - L.ipg);
        uint32_t inode_csum = crc32c(L.seed, block, L.ipg / 8);
        if (!put_blocks(meta + 1, 1, block))
            return MKFS_WRITE_ERROR;
        /* the descriptor */
        uint8_t d[32];
        zero(d, 32);
        put32(d, meta);
        put32(d + 4, meta + 1);
        put32(d + 8, meta + 2);
        put16(d + 0x0C, size - used);
        put16(d + 0x0E, L.ipg - (g == 0 ? FIRST_INODE : 0));
        put16(d + 0x10, g == 0 ? 2 : 0);
        put16(d + 0x12, g == 0 ? 4 : 0); /* group 0's inode table is cleared */
        put16(d + 0x18, block_csum & 0xFFFF);
        put16(d + 0x1A, inode_csum & 0xFFFF);
        put16(d + 0x1C, L.ipg - (g == 0 ? FIRST_INODE : 0));
        static const uint8_t zero_field[2];
        uint32_t c = crc_u32(L.seed, g);
        c = crc32c(c, d, 0x1E);
        c = crc32c(c, zero_field, 2);
        put16(d + 0x1E, c & 0xFFFF);
        free_blocks += size - used;
        /* descriptors go into gdt, one block at a time, written to every copy when full */
        uint32_t per = L.bs / 32;
        copy(gdt + g % per * 32, d, 32);
        if (g % per == per - 1 || g + 1 == L.groups)
        {
            uint32_t index = g / per;
            for (uint32_t s = 0; s < L.groups; ++s)
                if (has_super(s) && !put_blocks(group_first(s) + 1 + index, 1, gdt))
                    return MKFS_WRITE_ERROR;
            zero(gdt, L.bs);
        }
    }

    /* group 0's inode table, cleared, with the root folder (2) and lost+found (11) */
    uint32_t table = group_meta(0) + 2;
    if (!clear_blocks(table, L.table_blocks))
        return MKFS_WRITE_ERROR;
    zero(block, L.bs);
    /* inodes 1 to 16 lie in the first table blocks */
    static uint8_t inodes[16 * INODE_SIZE];
    zero(inodes, sizeof(inodes));
    uint8_t *root = inodes + (2 - 1) * INODE_SIZE;
    dir_inode(root, 0x4000 | 0755, 3, root_block, now);
    seal_inode(root, 2);
    uint8_t *found = inodes + (FIRST_INODE - 1) * INODE_SIZE;
    dir_inode(found, 0x4000 | 0700, 2, found_block, now);
    seal_inode(found, FIRST_INODE);
    /* the reserved inodes carry checksums too */
    for (uint32_t n = 1; n <= 10; ++n)
        if (n != 2)
        {
            uint8_t *inode = inodes + (n - 1) * INODE_SIZE;
            put16(inode + 0x80, 32);
            seal_inode(inode, n);
        }
    uint32_t inode_blocks = (16 * INODE_SIZE + L.bs - 1) / L.bs;
    if (inode_blocks > L.table_blocks)
        inode_blocks = L.table_blocks;
    if (!put_blocks(table, inode_blocks, inodes))
        return MKFS_WRITE_ERROR;

    /* folder blocks */
    zero(block, L.bs);
    dir_entry(block, 2, 12, ".");
    dir_entry(block + 12, 2, 20, "..");
    dir_entry(block + 32, FIRST_INODE, L.bs - 32 - 12, "lost+found");
    dir_tail(block, 2);
    if (!put_blocks(root_block, 1, block))
        return MKFS_WRITE_ERROR;
    zero(block, L.bs);
    dir_entry(block, FIRST_INODE, 12, ".");
    dir_entry(block + 12, 2, L.bs - 12 - 12, "..");
    dir_tail(block, FIRST_INODE);
    if (!put_blocks(found_block, 1, block))
        return MKFS_WRITE_ERROR;

    /* the superblock and its copies */
    zero(sb, sizeof(sb));
    put32(sb + 0x00, L.groups * L.ipg);
    put32(sb + 0x04, L.blocks);
    put32(sb + 0x0C, free_blocks);
    put32(sb + 0x10, L.groups * L.ipg - FIRST_INODE);
    put32(sb + 0x14, L.first_data);
    put32(sb + 0x18, L.bs == 1024 ? 0 : L.bs == 2048 ? 1 : 2);
    put32(sb + 0x1C, L.bs == 1024 ? 0 : L.bs == 2048 ? 1 : 2);
    put32(sb + 0x20, L.bpg);
    put32(sb + 0x24, L.bpg);
    put32(sb + 0x28, L.ipg);
    put32(sb + 0x30, now);
    put16(sb + 0x36, 0xFFFF);
    put16(sb + 0x38, 0xEF53);
    put16(sb + 0x3A, 1);
    put16(sb + 0x3C, 1);
    put32(sb + 0x40, now);
    put32(sb + 0x4C, 1);
    put32(sb + 0x54, FIRST_INODE);
    put16(sb + 0x58, INODE_SIZE);
    put32(sb + 0x5C, 0x20 | 0x8);           /* dir_index, ext_attr */
    put32(sb + 0x60, 0x2 | 0x40);           /* filetype, extents */
    put32(sb + 0x64, 0x1 | 0x2 | 0x8 | 0x20 | 0x40 | 0x400); /* sparse_super, large_file, huge_file,
                                                                dir_nlink, extra_isize, metadata_csum */
    copy(sb + 0x68, uuid, 16);
    for (unsigned i = 0; i < 16 && o->label && o->label[i]; ++i)
        sb[0x78 + i] = (uint8_t)o->label[i];
    for (unsigned i = 0; i < 16; ++i)
        sb[0xEC + i] = uuid[15 - i] ^ 0x5A;
    sb[0xFC] = 1; /* half MD4 */
    put32(sb + 0x100, 0x0C); /* user_xattr, acl */
    put32(sb + 0x108, now);
    put16(sb + 0x15C, 32);
    put16(sb + 0x15E, 32);
    put32(sb + 0x160, 1); /* signed folder hash */
    sb[0x175] = 1;        /* crc32c */
    for (uint32_t g = 0; g < L.groups; ++g)
    {
        if (!has_super(g))
            continue;
        put16(sb + 0x5A, g);
        put32(sb + 0x3FC, crc32c(0xFFFFFFFFu, sb, 0x3FC));
        zero(block, L.bs);
        if (g == 0)
        {
            /* the first 1024 bytes stay for a boot sector; the superblock follows them */
            if (L.bs == 1024)
            {
                if (!put_blocks(0, 1, block))
                    return MKFS_WRITE_ERROR;
                copy(block, sb, 1024);
                if (!put_blocks(1, 1, block))
                    return MKFS_WRITE_ERROR;
            }
            else
            {
                copy(block + 1024, sb, 1024);
                if (!put_blocks(0, 1, block))
                    return MKFS_WRITE_ERROR;
            }
        }
        else
        {
            copy(block, sb, 1024);
            if (!put_blocks(group_first(g), 1, block))
                return MKFS_WRITE_ERROR;
        }
    }
    return MKFS_OK;
}
