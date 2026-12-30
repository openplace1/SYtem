#include "mkfs.h"

/* Freestanding: no C library. */

#define SECTOR 512u

static uint8_t block[SECTOR];
static uint8_t zeros[64 * SECTOR];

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

static uint32_t length(const char *text)
{
    uint32_t n = 0;
    while (text && text[n])
        ++n;
    return n;
}

static bool put(const mkfs_options_t *o, uint32_t lba, uint32_t count, const void *data)
{
    return o->write(o->context, lba, count, data);
}

static bool clear(const mkfs_options_t *o, uint32_t lba, uint32_t count)
{
    while (count)
    {
        uint32_t part = count < sizeof(zeros) / SECTOR ? count : sizeof(zeros) / SECTOR;
        if (!put(o, lba, part, zeros))
            return false;
        lba += part;
        count -= part;
    }
    return true;
}

const char *mkfs_error_text(mkfs_result_t result)
{
    switch (result)
    {
    case MKFS_OK:
        return "Formatted.";
    case MKFS_TOO_SMALL:
        return "The volume is too small for this file system.";
    case MKFS_TOO_LARGE:
        return "The volume is too large for this file system.";
    case MKFS_WRITE_ERROR:
        return "Writing to the disk failed.";
    default:
        return "This file system cannot be made with these options.";
    }
}

/* A label in upper case, padded with spaces to 11 bytes */
static void fat_label(const char *label, uint8_t out[11])
{
    for (unsigned i = 0; i < 11; ++i)
        out[i] = ' ';
    if (!label || !*label)
    {
        copy(out, "NO NAME    ", 11);
        return;
    }
    for (unsigned i = 0; i < 11 && label[i]; ++i)
    {
        char c = label[i];
        if (c >= 'a' && c <= 'z')
            c = (char)(c - 32);
        out[i] = (uint8_t)((uint8_t)c < 32 || c == '*' || c == '?' || c == '/' || c == '\\' ? '_' : c);
    }
}

/* Boot code of a volume nobody should boot: prints a line and waits for a key. */
static const uint8_t no_boot_code[] = {
    0x0E, 0x1F, 0xBE, 0x00, 0x00, /* push cs; pop ds; mov si, message (patched) */
    0xAC, 0x22, 0xC0, 0x74, 0x0B, 0x56, 0xB4, 0x0E, 0xBB, 0x07, 0x00, 0xCD, 0x10, 0x5E, 0xEB, 0xF0,
    0x32, 0xE4, 0xCD, 0x16, 0xCD, 0x19, 0xEB, 0xFE};
static const char no_boot_message[] = "This is not a bootable volume. Press a key to try again.\r\n";

static void boot_code(uint8_t *sector, unsigned at)
{
    copy(sector + at, no_boot_code, sizeof(no_boot_code));
    unsigned message = at + sizeof(no_boot_code);
    put16(sector + at + 3, 0x7C00 + message);
    copy(sector + message, no_boot_message, sizeof(no_boot_message));
    /* the jump at the start goes to the code */
    sector[0] = 0xEB;
    sector[1] = (uint8_t)(at - 2);
    sector[2] = 0x90;
}

static uint16_t fat_date(uint32_t now)
{
    /* days since 1970 to a date, for the label entry */
    uint32_t days = now / 86400u;
    unsigned year = 1970;
    for (;;)
    {
        unsigned in_year = (year % 4 == 0 && (year % 100 || year % 400 == 0)) ? 366 : 365;
        if (days < in_year)
            break;
        days -= in_year;
        ++year;
    }
    static const uint16_t months[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    unsigned month = 0;
    for (; month < 12; ++month)
    {
        unsigned in_month = months[month] + (month == 1 && year % 4 == 0 && (year % 100 || year % 400 == 0));
        if (days < in_month)
            break;
        days -= in_month;
    }
    if (year < 1980)
        return 0x21; /* 1980-01-01 */
    return (uint16_t)((year - 1980) << 9 | (month + 1) << 5 | (days + 1));
}

static mkfs_result_t make_fat(int bits, const mkfs_options_t *o)
{
    uint32_t total = o->sectors;
    if (total < 64)
        return MKFS_TOO_SMALL;
    if (bits == MKFS_FAT_AUTO)
        bits = total < 16u * 2048u ? 12 : total < 512u * 2048u ? 16 : 32;
    uint32_t reserved = bits == 32 ? 32 : 1;
    uint32_t root_entries = bits == 32 ? 0 : bits == 12 && total <= 2880 ? 224 : 512;
    uint32_t root_sectors = root_entries * 32 / SECTOR;
    uint32_t fats = 2;
    uint32_t spc = o->cluster_size / SECTOR;
    if (spc && (spc & (spc - 1)))
        return MKFS_BAD_OPTION;
    if (!spc)
    {
        if (bits == 32)
            spc = total <= 260u * 2048u ? 1 : total <= 8u * 1024u * 2048u ? 8 : total <= 16u * 1024u * 2048u ? 16
                  : total <= 32u * 1024u * 2048u                         ? 32 : 64;
        else
            spc = 1;
    }
    uint32_t fat_size = 0, clusters = 0;
    for (;; spc *= 2)
    {
        if (spc > 128)
            return bits == 32 ? MKFS_TOO_SMALL : MKFS_TOO_LARGE;
        fat_size = 1;
        for (unsigned round = 0; round < 32; ++round)
        {
            uint32_t overhead = reserved + fats * fat_size + root_sectors;
            if (overhead >= total)
                return MKFS_TOO_SMALL;
            clusters = (total - overhead) / spc;
            uint32_t need = (uint32_t)(((uint64_t)(clusters + 2) * (uint32_t)bits + 8 * SECTOR - 1) / (8 * SECTOR));
            if (need <= fat_size)
                break;
            fat_size = need;
        }
        if (bits == 12 && clusters >= 4085)
            continue;
        if (bits == 16 && clusters >= 65525)
            continue;
        break;
    }
    if ((bits == 16 && clusters < 4085) || (bits == 32 && clusters < 65525) || clusters < 1)
        return MKFS_TOO_SMALL;
    if (bits == 32 && clusters > 0x0FFFFFF5u)
        return MKFS_TOO_LARGE;

    uint8_t label[11];
    fat_label(o->label, label);
    zero(block, SECTOR);
    copy(block + 3, "SYTEM   ", 8);
    put16(block + 11, SECTOR);
    block[13] = (uint8_t)spc;
    put16(block + 14, reserved);
    block[16] = (uint8_t)fats;
    put16(block + 17, root_entries);
    put16(block + 19, total < 65536 && bits != 32 ? total : 0);
    block[21] = total == 2880 ? 0xF0 : 0xF8;
    put16(block + 22, bits == 32 ? 0 : fat_size);
    put16(block + 24, total == 2880 ? 18 : 63);
    put16(block + 26, total == 2880 ? 2 : 255);
    put32(block + 28, o->hidden);
    put32(block + 32, total < 65536 && bits != 32 ? 0 : total);
    unsigned ext = 36;
    if (bits == 32)
    {
        put32(block + 36, fat_size);
        put16(block + 40, 0);
        put16(block + 42, 0);
        put32(block + 44, 2);
        put16(block + 48, 1);
        put16(block + 50, 6);
        ext = 64;
    }
    block[ext] = total == 2880 ? 0x00 : 0x80;
    block[ext + 2] = 0x29;
    put32(block + ext + 3, o->serial);
    copy(block + ext + 7, label, 11);
    copy(block + ext + 18, bits == 12 ? "FAT12   " : bits == 16 ? "FAT16   " : "FAT32   ", 8);
    boot_code(block, ext + 26);
    block[510] = 0x55;
    block[511] = 0xAA;
    static uint8_t boot[SECTOR];
    copy(boot, block, SECTOR);

    /* everything before the data area, cleared */
    uint32_t data_start = reserved + fats * fat_size + root_sectors;
    if (!clear(o, 0, data_start + (bits == 32 ? spc : 0)))
        return MKFS_WRITE_ERROR;
    if (!put(o, 0, 1, boot))
        return MKFS_WRITE_ERROR;
    if (bits == 32)
    {
        zero(block, SECTOR);
        put32(block, 0x41615252);
        put32(block + 484, 0x61417272);
        put32(block + 488, clusters - 1);
        put32(block + 492, 3);
        put32(block + 508, 0xAA550000);
        if (!put(o, 1, 1, block) || !put(o, 6, 1, boot) || !put(o, 7, 1, block))
            return MKFS_WRITE_ERROR;
        zero(block, SECTOR);
        put32(block + 508, 0xAA550000);
        if (!put(o, 2, 1, block) || !put(o, 8, 1, block))
            return MKFS_WRITE_ERROR;
    }
    /* the first FAT sector of each FAT */
    zero(block, SECTOR);
    uint8_t media = total == 2880 ? 0xF0 : 0xF8;
    if (bits == 12)
    {
        block[0] = media;
        block[1] = 0xFF;
        block[2] = 0xFF;
    }
    else if (bits == 16)
    {
        put16(block, 0xFF00u | media);
        put16(block + 2, 0xFFFF);
    }
    else
    {
        put32(block, 0x0FFFFF00u | media);
        put32(block + 4, 0x0FFFFFFF);
        put32(block + 8, 0x0FFFFFFF); /* the root folder, cluster 2 */
    }
    for (uint32_t f = 0; f < fats; ++f)
        if (!put(o, reserved + f * fat_size, 1, block))
            return MKFS_WRITE_ERROR;
    /* the label in the root folder */
    if (o->label && *o->label)
    {
        zero(block, SECTOR);
        copy(block, label, 11);
        block[11] = 0x08;
        uint16_t date = fat_date(o->now);
        put16(block + 22, 0);
        put16(block + 24, date);
        uint32_t root_lba = bits == 32 ? data_start : reserved + fats * fat_size;
        if (!put(o, root_lba, 1, block))
            return MKFS_WRITE_ERROR;
    }
    return MKFS_OK;
}

/* ---- exFAT ---- */

static uint32_t boot_sum(uint32_t sum, const uint8_t *sector, bool first)
{
    for (unsigned i = 0; i < SECTOR; ++i)
    {
        if (first && (i == 106 || i == 107 || i == 112))
            continue;
        sum = ((sum & 1) ? 0x80000000u : 0) + (sum >> 1) + sector[i];
    }
    return sum;
}

/* The up-case table: Latin, Greek and Cyrillic letters, then a run of unchanged units. */
static uint16_t upcase_of(uint32_t c)
{
    if (c >= 'a' && c <= 'z')
        return (uint16_t)(c - 32);
    if ((c >= 0xE0 && c <= 0xFE && c != 0xF7))
        return (uint16_t)(c - 32);
    if (c == 0xFF)
        return 0x178;
    if (c >= 0x100 && c <= 0x17F)
    {
        if (c == 0x131)
            return 'I';
        if (c == 0x17F)
            return 'S';
        if (c == 0x130 || c == 0x138 || c == 0x149)
            return (uint16_t)c;
        bool odd_lower = (c >= 0x100 && c <= 0x137) || (c >= 0x14A && c <= 0x177);
        if (odd_lower)
            return (uint16_t)(c & 1 ? c - 1 : c);
        if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E))
            return (uint16_t)(c & 1 ? c : c - 1);
        return (uint16_t)c;
    }
    if (c >= 0x3B1 && c <= 0x3C9 && c != 0x3C2)
        return (uint16_t)(c - 32);
    if (c >= 0x430 && c <= 0x44F)
        return (uint16_t)(c - 32);
    if (c >= 0x450 && c <= 0x45F)
        return (uint16_t)(c - 80);
    return (uint16_t)c;
}

#define UPCASE_EXPLICIT 0x500u

/* Writes the table into out (bytes), returns its length */
static uint32_t upcase_table(uint8_t *out)
{
    uint32_t at = 0;
    for (uint32_t c = 0; c < UPCASE_EXPLICIT; ++c, at += 2)
        put16(out + at, upcase_of(c));
    put16(out + at, 0xFFFF);
    put16(out + at + 2, 0x10000 - UPCASE_EXPLICIT);
    return at + 4;
}

static uint32_t table_sum(const uint8_t *data, uint32_t count)
{
    uint32_t sum = 0;
    for (uint32_t i = 0; i < count; ++i)
        sum = ((sum & 1) ? 0x80000000u : 0) + (sum >> 1) + data[i];
    return sum;
}

static mkfs_result_t make_exfat(const mkfs_options_t *o)
{
    uint32_t total = o->sectors;
    if (total < 4096)
        return MKFS_TOO_SMALL;
    uint32_t cluster = o->cluster_size;
    if (!cluster)
        cluster = total <= 256u * 2048u ? 4096u : total <= 32u * 1024u * 2048u ? 32768u : 131072u;
    if (cluster < SECTOR || (cluster & (cluster - 1)) || cluster > 32u * 1024u * 1024u)
        return MKFS_BAD_OPTION;
    uint32_t spc = cluster / SECTOR;
    unsigned shift = 0;
    while ((1u << shift) < spc)
        ++shift;
    uint32_t fat_offset = 128;
    uint32_t clusters = (total - fat_offset) / spc;
    uint32_t fat_length = 0, heap = 0;
    for (unsigned round = 0; round < 8; ++round)
    {
        fat_length = ((clusters + 2) * 4 + SECTOR - 1) / SECTOR;
        heap = fat_offset + fat_length;
        heap = (heap + spc - 1) / spc * spc; /* aligned to clusters */
        if (heap >= total)
            return MKFS_TOO_SMALL;
        uint32_t fit = (total - heap) / spc;
        if (fit == clusters)
            break;
        clusters = fit;
    }
    if (clusters < 8)
        return MKFS_TOO_SMALL;
    uint32_t bitmap_bytes = (clusters + 7) / 8;
    uint32_t bitmap_clusters = (bitmap_bytes + cluster - 1) / cluster;
    static uint8_t upcase[UPCASE_EXPLICIT * 2 + 4];
    uint32_t upcase_bytes = upcase_table(upcase);
    uint32_t upcase_clusters = (upcase_bytes + cluster - 1) / cluster;
    uint32_t upcase_first = 2 + bitmap_clusters;
    uint32_t root = upcase_first + upcase_clusters;
    uint32_t used = root - 2 + 1;
    if (used >= clusters)
        return MKFS_TOO_SMALL;

    /* the boot region: boot sector, 8 extended boot sectors, OEM, reserved, checksum */
    static uint8_t region[12 * SECTOR];
    zero(region, sizeof(region));
    uint8_t *b = region;
    copy(b + 3, "EXFAT   ", 8);
    put32(b + 64, o->hidden);
    put32(b + 72, total);
    put32(b + 80, fat_offset);
    put32(b + 84, fat_length);
    put32(b + 88, heap);
    put32(b + 92, clusters);
    put32(b + 96, root);
    put32(b + 100, o->serial);
    put16(b + 104, 0x0100);
    put16(b + 106, 0);
    b[108] = 9;
    b[109] = (uint8_t)shift;
    b[110] = 1;
    b[111] = 0x80;
    b[112] = (uint8_t)(used * 100 / clusters);
    boot_code(b, 120);
    b[0] = 0xEB;
    b[1] = 0x76;
    b[2] = 0x90;
    b[510] = 0x55;
    b[511] = 0xAA;
    for (unsigned s = 1; s <= 8; ++s)
        put32(region + s * SECTOR + 508, 0xAA550000);
    uint32_t sum = 0;
    for (unsigned s = 0; s < 11; ++s)
        sum = boot_sum(sum, region + s * SECTOR, s == 0);
    for (unsigned i = 0; i < SECTOR; i += 4)
        put32(region + 11 * SECTOR + i, sum);
    if (!clear(o, 0, fat_offset) || !put(o, 0, 12, region) || !put(o, 12, 12, region))
        return MKFS_WRITE_ERROR;

    /* the FAT: media, end, then the chains of the bitmap, the up-case table and the root */
    if (!clear(o, fat_offset, fat_length))
        return MKFS_WRITE_ERROR;
    uint32_t chain_end = root; /* FAT entries 0..root */
    for (uint32_t index = 0; index <= chain_end; index += 128)
    {
        zero(block, SECTOR);
        for (uint32_t e = index; e < index + 128 && e <= chain_end; ++e)
        {
            uint32_t value;
            if (e == 0)
                value = 0xFFFFFFF8u;
            else if (e == 1)
                value = 0xFFFFFFFFu;
            else if (e < upcase_first)
                value = e + 1 == upcase_first ? 0xFFFFFFFFu : e + 1;
            else if (e < root)
                value = e + 1 == root ? 0xFFFFFFFFu : e + 1;
            else
                value = 0xFFFFFFFFu;
            put32(block + (e - index) * 4, value);
        }
        if (!put(o, fat_offset + index / 128, 1, block))
            return MKFS_WRITE_ERROR;
    }

    /* the bitmap: the first used clusters set */
    uint32_t bitmap_sectors = bitmap_clusters * spc;
    if (!clear(o, heap, bitmap_sectors))
        return MKFS_WRITE_ERROR;
    for (uint32_t s = 0; s * SECTOR * 8 < used; ++s)
    {
        zero(block, SECTOR);
        for (uint32_t bit = s * SECTOR * 8; bit < used && bit < (s + 1) * SECTOR * 8; ++bit)
            block[bit / 8 % SECTOR] |= (uint8_t)(1u << (bit % 8));
        if (!put(o, heap + s, 1, block))
            return MKFS_WRITE_ERROR;
    }
    /* the up-case table */
    uint32_t upcase_lba = heap + (upcase_first - 2) * spc;
    if (!clear(o, upcase_lba, upcase_clusters * spc))
        return MKFS_WRITE_ERROR;
    for (uint32_t at = 0; at < upcase_bytes; at += SECTOR)
    {
        zero(block, SECTOR);
        copy(block, upcase + at, upcase_bytes - at < SECTOR ? upcase_bytes - at : SECTOR);
        if (!put(o, upcase_lba + at / SECTOR, 1, block))
            return MKFS_WRITE_ERROR;
    }
    /* the root folder: label, bitmap, up-case table */
    uint32_t root_lba = heap + (root - 2) * spc;
    if (!clear(o, root_lba, spc))
        return MKFS_WRITE_ERROR;
    zero(block, SECTOR);
    uint8_t *e = block;
    e[0] = 0x83;
    uint32_t label_length = length(o->label);
    if (label_length > 11)
        label_length = 11;
    e[1] = (uint8_t)label_length;
    for (uint32_t i = 0; i < label_length; ++i)
        put16(e + 2 + i * 2, (uint8_t)o->label[i]);
    if (!label_length)
        e[0] = 0x03;
    e += 32;
    e[0] = 0x81;
    put32(e + 20, 2);
    put32(e + 24, bitmap_bytes);
    e += 32;
    e[0] = 0x82;
    put32(e + 4, table_sum(upcase, upcase_bytes));
    put32(e + 20, upcase_first);
    put32(e + 24, upcase_bytes);
    if (!put(o, root_lba, 1, block))
        return MKFS_WRITE_ERROR;
    return MKFS_OK;
}

mkfs_result_t mkfs_ext4(const mkfs_options_t *o);

mkfs_result_t mkfs_format(int kind, const mkfs_options_t *o)
{
    if (!o || !o->write || !o->sectors)
        return MKFS_BAD_OPTION;
    if (kind == MKFS_FAT12 || kind == MKFS_FAT16 || kind == MKFS_FAT32 || kind == MKFS_FAT_AUTO)
        return make_fat(kind, o);
    if (kind == MKFS_EXFAT)
        return make_exfat(o);
    if (kind == MKFS_EXT4)
        return mkfs_ext4(o);
    return MKFS_BAD_OPTION;
}
