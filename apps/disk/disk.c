#include "disk/disk.h"

void out(const char *text)
{
    app_api->print(text);
}

void out_number(uint32_t value)
{
    char digits[12];
    unsigned count = 0;
    do
        digits[count++] = (char)('0' + value % 10u);
    while (value /= 10u);
    while (count)
        app_api->putc(digits[--count]);
}

void out_size(uint32_t sectors)
{
    uint32_t mib = sectors / 2048u;
    if (mib < 10240u)
    {
        if (!mib)
        {
            out_number(sectors / 2u);
            out(" KiB");
            return;
        }
        out_number(mib);
        out(" MiB");
        return;
    }
    out_number(mib / 1024u);
    app_api->putc('.');
    out_number(mib % 1024u * 10u / 1024u);
    out(" GiB");
}

bool parse_number(const char *text, uint32_t *value)
{
    uint32_t result = 0;
    if (!text || !*text)
        return false;
    for (; *text; ++text)
    {
        if (*text < '0' || *text > '9' || result > 400000000u)
            return false;
        result = result * 10u + (uint32_t)(*text - '0');
    }
    *value = result;
    return true;
}

bool same_word(const char *a, const char *b)
{
    for (; *a && *b; ++a, ++b)
    {
        char x = *a >= 'A' && *a <= 'Z' ? (char)(*a + 32) : *a;
        char y = *b >= 'A' && *b <= 'Z' ? (char)(*b + 32) : *b;
        if (x != y)
            return false;
    }
    return !*a && !*b;
}

unsigned split_words(char *line, unsigned capacity, char **words, unsigned limit)
{
    const char *source = app_api->command_line ? app_api->command_line : "";
    unsigned length = 0;
    while (source[length] && length + 1 < capacity)
    {
        line[length] = source[length];
        ++length;
    }
    line[length] = '\0';
    unsigned count = 0;
    for (char *c = line; *c;)
    {
        while (*c == ' ' || *c == '\t')
            *c++ = '\0';
        if (!*c)
            break;
        bool quoted = *c == '"';
        if (quoted)
            ++c;
        if (count < limit)
            words[count] = c;
        ++count;
        while (*c && (quoted ? *c != '"' : (*c != ' ' && *c != '\t')))
            ++c;
        if (quoted && *c == '"')
            *c++ = '\0';
    }
    return count < limit ? count : limit;
}

bool disk_read(unsigned disk, uint32_t lba, uint32_t count, void *buffer)
{
    uint8_t *at = buffer;
    while (count)
    {
        uint32_t part = count < 128 ? count : 128;
        disk_io_t io = {.disk = disk, .lba = lba, .count = part, .write = 0, .buffer = at};
        if (!sys_disk_io(&io))
            return false;
        at += part * 512u;
        lba += part;
        count -= part;
    }
    return true;
}

bool disk_write(unsigned disk, uint32_t lba, uint32_t count, const void *buffer)
{
    const uint8_t *at = buffer;
    while (count)
    {
        uint32_t part = count < 128 ? count : 128;
        disk_io_t io = {.disk = disk, .lba = lba, .count = part, .write = 1, .buffer = (void *)at};
        if (!sys_disk_io(&io))
            return false;
        at += part * 512u;
        lba += part;
        count -= part;
    }
    return true;
}

/* ---- Partition tables ---- */

static uint16_t get16(const uint8_t *b)
{
    return (uint16_t)(b[0] | b[1] << 8);
}

static uint32_t get32(const uint8_t *b)
{
    return (uint32_t)get16(b) | (uint32_t)get16(b + 2) << 16;
}

static void set16(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)v;
    b[1] = (uint8_t)(v >> 8);
}

static void set32(uint8_t *b, uint32_t v)
{
    set16(b, v);
    set16(b + 2, v >> 16);
}

static void set64(uint8_t *b, uint32_t v)
{
    set32(b, v);
    set32(b + 4, 0);
}

static void fill(void *target, uint8_t value, uint32_t count)
{
    uint8_t *to = target;
    while (count--)
        *to++ = value;
}

static void move(void *target, const void *source, uint32_t count)
{
    uint8_t *to = target;
    const uint8_t *from = source;
    while (count--)
        *to++ = *from++;
}

static bool same_bytes(const uint8_t *a, const uint8_t *b, uint32_t count)
{
    while (count--)
        if (*a++ != *b++)
            return false;
    return true;
}

static uint32_t crc32(const void *data, uint32_t size)
{
    static uint32_t table[256];
    if (!table[1])
        for (uint32_t i = 0; i < 256; ++i)
        {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k)
                c = c & 1 ? (c >> 1) ^ 0xEDB88320u : c >> 1;
            table[i] = c;
        }
    uint32_t crc = 0xFFFFFFFFu;
    const uint8_t *bytes = data;
    for (uint32_t i = 0; i < size; ++i)
        crc = table[(crc ^ bytes[i]) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

/* GUIDs as stored: the first three fields little-endian */
static const uint8_t guid_efi[16] = {0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11,
                                     0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B};
static const uint8_t guid_basic[16] = {0xA2, 0xA0, 0xD0, 0xEB, 0xE5, 0xB9, 0x33, 0x44,
                                       0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7};
static const uint8_t guid_linux[16] = {0xAF, 0x3D, 0xC6, 0x0F, 0x83, 0x84, 0x72, 0x47,
                                       0x8E, 0x79, 0x3D, 0x69, 0xD8, 0x47, 0x7D, 0xE4};
static const uint8_t guid_bios[16] = {0x48, 0x61, 0x68, 0x21, 0x49, 0x64, 0x6F, 0x6E,
                                      0x74, 0x4E, 0x65, 0x65, 0x64, 0x45, 0x46, 0x49};

static uint8_t kind_of_type(uint8_t type)
{
    switch (type)
    {
    case 0x0B:
    case 0x0C:
        return PART_FAT32;
    case 0x07:
        return PART_EXFAT;
    case 0x83:
        return PART_LINUX;
    case 0xEF:
        return PART_EFI;
    case 0x04:
    case 0x06:
    case 0x0E:
    case 0x01:
        return PART_FAT16;
    default:
        return PART_OTHER;
    }
}

static uint8_t type_of_kind(uint8_t kind)
{
    switch (kind)
    {
    case PART_FAT32:
        return 0x0C;
    case PART_EXFAT:
        return 0x07;
    case PART_LINUX:
        return 0x83;
    case PART_EFI:
        return 0xEF;
    case PART_FAT16:
        return 0x0E;
    case PART_BIOS_BOOT:
        return 0xEE;
    case PART_DATA:
        return 0x07;
    default:
        return 0xDA;
    }
}

static const uint8_t *guid_of_kind(uint8_t kind)
{
    switch (kind)
    {
    case PART_EFI:
        return guid_efi;
    case PART_LINUX:
        return guid_linux;
    case PART_BIOS_BOOT:
        return guid_bios;
    default:
        return guid_basic;
    }
}

static void random_guid(uint8_t guid[16])
{
    static uint32_t mix = 0x6D2B79F5u;
    if (!app_api->random || !app_api->random(guid, 16))
        for (unsigned i = 0; i < 16; ++i)
        {
            mix = mix * 1103515245u + 12345u + app_api->milliseconds();
            guid[i] = (uint8_t)(mix >> 16);
        }
    guid[7] = (uint8_t)((guid[7] & 0x0F) | 0x40);
    guid[8] = (uint8_t)((guid[8] & 0x3F) | 0x80);
}

static uint8_t sector[512];
static uint8_t entries[128 * 128];

static void add_part(disk_table_t *table, const disk_part_t *part)
{
    if (table->count < DISK_MAX_PARTITIONS)
        table->parts[table->count++] = *part;
}

bool disk_read_table(unsigned disk, disk_table_t *table)
{
    fill(table, 0, sizeof(*table));
    table->disk = disk;
    disk_info_t info;
    if (!sys_disk_info(disk, &info) || !info.present)
        return false;
    table->sectors = info.sectors;
    if (!disk_read(disk, 0, 1, sector))
        return false;
    if (sector[510] != 0x55 || sector[511] != 0xAA)
        return true;
    table->signature = get32(sector + 440);
    /* a FAT or exFAT boot sector instead of a table: the whole disk is one volume */
    if ((sector[0] == 0xEB || sector[0] == 0xE9) && (get16(sector + 11) == 512) &&
        (sector[13] || same_bytes(sector + 3, (const uint8_t *)"EXFAT   ", 8)))
        return true;
    table->table = true; /* an MBR, maybe without partitions yet */
    bool protective = false;
    for (unsigned i = 0; i < 4; ++i)
        if (sector[446 + i * 16 + 4] == 0xEE)
            protective = true;
    if (protective && disk_read(disk, 1, 1, sector) && same_bytes(sector, (const uint8_t *)"EFI PART", 8))
    {
        table->gpt = true;
        table->table = true;
        move(table->disk_guid, sector + 56, 16);
        uint32_t first = get32(sector + 72), count = get32(sector + 80), size = get32(sector + 84);
        if (size < 128 || size > 512 || (size & (size - 1)) || count > 4096)
            return false;
        uint32_t per = 512 / size;
        for (uint32_t n = 0; n < count && n < DISK_MAX_PARTITIONS; n += per)
        {
            if (!disk_read(disk, first + n / per, 1, sector))
                return false;
            for (uint32_t k = 0; k < per; ++k)
            {
                const uint8_t *e = sector + k * size;
                static const uint8_t none[16];
                if (same_bytes(e, none, 16))
                    continue;
                disk_part_t p;
                fill(&p, 0, sizeof(p));
                p.number = n + k + 1;
                move(p.guid_type, e, 16);
                move(p.guid, e + 16, 16);
                p.start = get32(e + 32);
                p.sectors = get32(e + 40) - p.start + 1;
                p.kind = same_bytes(e, guid_efi, 16)     ? PART_EFI
                         : same_bytes(e, guid_linux, 16) ? PART_LINUX
                         : same_bytes(e, guid_bios, 16)  ? PART_BIOS_BOOT
                         : same_bytes(e, guid_basic, 16) ? PART_DATA
                                                         : PART_OTHER;
                p.type = type_of_kind(p.kind);
                add_part(table, &p);
            }
        }
        return true;
    }
    if (!disk_read(disk, 0, 1, sector))
        return false;
    uint32_t extended = 0;
    for (unsigned i = 0; i < 4; ++i)
    {
        const uint8_t *e = sector + 446 + i * 16;
        if (!e[4] || !get32(e + 12))
            continue;
        disk_part_t p;
        fill(&p, 0, sizeof(p));
        p.number = i + 1;
        p.type = e[4];
        p.kind = kind_of_type(e[4]);
        p.active = e[0] == 0x80;
        p.start = get32(e + 8);
        p.sectors = get32(e + 12);
        add_part(table, &p);
        table->table = true;
        if (e[4] == 0x05 || e[4] == 0x0F || e[4] == 0x85)
            extended = p.start;
    }
    /* logical partitions: the chain of extended boot records */
    uint32_t ebr = extended;
    for (unsigned number = 5; extended && ebr && number < 64; ++number)
    {
        if (!disk_read(disk, ebr, 1, sector) || sector[510] != 0x55 || sector[511] != 0xAA)
            break;
        const uint8_t *e = sector + 446;
        if (e[4] && get32(e + 12))
        {
            disk_part_t p;
            fill(&p, 0, sizeof(p));
            p.number = number;
            p.type = e[4];
            p.kind = kind_of_type(e[4]);
            p.start = ebr + get32(e + 8);
            p.sectors = get32(e + 12);
            add_part(table, &p);
        }
        uint32_t next = get32(e + 16 + 8);
        ebr = e[16 + 4] ? extended + next : 0;
    }
    return true;
}

void disk_new_table(disk_table_t *table, unsigned disk, uint32_t sectors, bool gpt)
{
    fill(table, 0, sizeof(*table));
    table->disk = disk;
    table->sectors = sectors;
    table->gpt = gpt;
    table->table = true;
    random_guid(table->disk_guid);
    uint8_t s[4];
    random_guid(entries);
    move(s, entries, 4);
    table->signature = get32(s);
}

static uint32_t last_usable(const disk_table_t *table)
{
    return table->gpt ? table->sectors - 34 : table->sectors - 1;
}

static bool write_gpt(disk_table_t *table)
{
    uint32_t last = table->sectors - 1;
    fill(entries, 0, sizeof(entries));
    for (unsigned i = 0; i < table->count; ++i)
    {
        disk_part_t *p = &table->parts[i];
        if (!p->number || p->number > 128)
            continue;
        uint8_t *e = entries + (p->number - 1) * 128;
        static const uint8_t none[16];
        if (same_bytes(p->guid_type, none, 16))
            move(p->guid_type, guid_of_kind(p->kind), 16);
        if (same_bytes(p->guid, none, 16))
            random_guid(p->guid);
        move(e, p->guid_type, 16);
        move(e + 16, p->guid, 16);
        set64(e + 32, p->start);
        set64(e + 40, p->start + p->sectors - 1);
        const char *name = disk_kind_name(p->kind);
        for (unsigned k = 0; name[k] && k < 36; ++k)
            set16(e + 56 + k * 2, (uint8_t)name[k]);
    }
    uint32_t entries_crc = crc32(entries, sizeof(entries));
    static uint8_t header[512];
    for (int copy = 0; copy < 2; ++copy)
    {
        fill(header, 0, sizeof(header));
        move(header, "EFI PART", 8);
        set32(header + 8, 0x00010000u);
        set32(header + 12, 92);
        set64(header + 24, copy ? last : 1);
        set64(header + 32, copy ? 1 : last);
        set64(header + 40, 34);
        set64(header + 48, last - 33);
        move(header + 56, table->disk_guid, 16);
        set64(header + 72, copy ? last - 32 : 2);
        set32(header + 80, 128);
        set32(header + 84, 128);
        set32(header + 88, entries_crc);
        set32(header + 16, crc32(header, 92));
        if (!disk_write(table->disk, copy ? last - 32 : 2, 32, entries) ||
            !disk_write(table->disk, copy ? last : 1, 1, header))
            return false;
    }
    /* the protective MBR keeps the boot code */
    if (!disk_read(table->disk, 0, 1, sector))
        return false;
    fill(sector + 446, 0, 64);
    uint8_t *e = sector + 446;
    e[1] = 0;
    e[2] = 2;
    e[4] = 0xEE;
    e[5] = 0xFF;
    e[6] = 0xFF;
    e[7] = 0xFF;
    set32(e + 8, 1);
    set32(e + 12, last);
    sector[510] = 0x55;
    sector[511] = 0xAA;
    return disk_write(table->disk, 0, 1, sector);
}

bool disk_write_table(disk_table_t *table)
{
    if (table->gpt)
        return write_gpt(table);
    if (!disk_read(table->disk, 0, 1, sector))
        return false;
    /* a disk that held a GPT loses its header copies, so nothing finds the old table */
    bool had_gpt = false;
    for (unsigned i = 0; i < 4; ++i)
        if (sector[446 + i * 16 + 4] == 0xEE)
            had_gpt = true;
    fill(sector + 446, 0, 64);
    if (!get32(sector + 440))
        set32(sector + 440, table->signature);
    for (unsigned i = 0; i < table->count; ++i)
    {
        disk_part_t *p = &table->parts[i];
        if (p->number < 1 || p->number > 4)
            continue;
        uint8_t *e = sector + 446 + (p->number - 1) * 16;
        e[0] = p->active ? 0x80 : 0;
        e[1] = 0xFE;
        e[2] = 0xFF;
        e[3] = 0xFF;
        e[4] = p->type ? p->type : type_of_kind(p->kind);
        e[5] = 0xFE;
        e[6] = 0xFF;
        e[7] = 0xFF;
        set32(e + 8, p->start);
        set32(e + 12, p->sectors);
    }
    sector[510] = 0x55;
    sector[511] = 0xAA;
    if (!disk_write(table->disk, 0, 1, sector))
        return false;
    if (had_gpt)
    {
        static uint8_t blank[512];
        (void)disk_write(table->disk, 1, 1, blank);
        (void)disk_write(table->disk, table->sectors - 1, 1, blank);
    }
    return true;
}

bool disk_add_partition(disk_table_t *table, uint32_t sectors, uint8_t kind, disk_part_t *added)
{
    unsigned limit = table->gpt ? 128 : 4;
    unsigned number = 0;
    for (unsigned n = 1; n <= limit && !number; ++n)
    {
        bool used = false;
        for (unsigned i = 0; i < table->count; ++i)
            used |= table->parts[i].number == n;
        if (!used)
            number = n;
    }
    if (!number || table->count >= DISK_MAX_PARTITIONS || kind == PART_OTHER)
        return false;
    if (kind == PART_BIOS_BOOT && !table->gpt)
        return false;
    /* free areas between the partitions, aligned to 1 MiB */
    uint32_t best_start = 0, best_size = 0;
    uint32_t end = last_usable(table) + 1;
    for (uint32_t start = DISK_ALIGN; start < end;)
    {
        /* the next partition at or after start */
        uint32_t next = end, after = start;
        bool inside = false;
        for (unsigned i = 0; i < table->count; ++i)
        {
            const disk_part_t *p = &table->parts[i];
            if (p->number > 4 && !table->gpt)
                continue; /* logical: inside the extended one */
            if (start >= p->start && start < p->start + p->sectors)
            {
                inside = true;
                if (p->start + p->sectors > after)
                    after = p->start + p->sectors;
            }
            else if (p->start >= start && p->start < next)
                next = p->start;
        }
        if (inside)
        {
            start = (after + DISK_ALIGN - 1) / DISK_ALIGN * DISK_ALIGN;
            continue;
        }
        uint32_t size = next - start;
        if (sectors ? size >= sectors && !best_size : size > best_size)
        {
            best_start = start;
            best_size = size;
        }
        start = next == end ? end : next;
    }
    if (!best_size || (sectors && best_size < sectors) || best_size < DISK_ALIGN / 2)
        return false;
    disk_part_t p;
    fill(&p, 0, sizeof(p));
    p.number = number;
    p.kind = kind;
    p.type = type_of_kind(kind);
    p.start = best_start;
    p.sectors = sectors ? sectors : best_size;
    if (table->gpt)
    {
        move(p.guid_type, guid_of_kind(kind), 16);
        random_guid(p.guid);
    }
    add_part(table, &p);
    *added = p;
    return true;
}

bool disk_remove_partition(disk_table_t *table, unsigned number)
{
    for (unsigned i = 0; i < table->count; ++i)
        if (table->parts[i].number == number)
        {
            table->parts[i] = table->parts[--table->count];
            return true;
        }
    return false;
}

const char *disk_kind_name(uint8_t kind)
{
    switch (kind)
    {
    case PART_FAT32:
        return "FAT32";
    case PART_EXFAT:
        return "exFAT/NTFS";
    case PART_LINUX:
        return "Linux";
    case PART_EFI:
        return "EFI system";
    case PART_BIOS_BOOT:
        return "BIOS boot";
    case PART_FAT16:
        return "FAT16";
    case PART_DATA:
        return "basic data";
    default:
        return "other";
    }
}

bool disk_kind_parse(const char *text, uint8_t *kind)
{
    static const struct
    {
        const char *name;
        uint8_t kind;
    } names[] = {{"fat32", PART_FAT32}, {"fat", PART_FAT32},    {"exfat", PART_EXFAT}, {"ntfs", PART_EXFAT},
                 {"linux", PART_LINUX}, {"ext4", PART_LINUX},   {"efi", PART_EFI},     {"esp", PART_EFI},
                 {"bios", PART_BIOS_BOOT}, {"fat16", PART_FAT16}, {"fat12", PART_FAT16}};
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); ++i)
        if (same_word(text, names[i].name))
        {
            *kind = names[i].kind;
            return true;
        }
    return false;
}

char disk_volume_letter(unsigned disk, unsigned partition, fs_volume_t *volume)
{
    fs_volume_t v;
    for (unsigned i = 0; vfs_volume(i, &v); ++i)
        if (v.disk == disk && v.partition == partition)
        {
            if (volume)
                *volume = v;
            return v.letter;
        }
    return 0;
}

bool disk_letter_place(const char *text, unsigned *disk, unsigned *partition, char *letter)
{
    if (*text == '/')
        ++text;
    char want = *text >= 'a' && *text <= 'z' ? (char)(*text - 32) : *text;
    if (!want || (text[1] && !(text[1] == ':' && !text[2])))
        return false;
    fs_volume_t v;
    for (unsigned i = 0; vfs_volume(i, &v); ++i)
        if (v.letter == want)
        {
            *disk = v.disk;
            *partition = v.partition;
            *letter = v.letter;
            return true;
        }
    return false;
}

bool disk_mkfs_kind(const char *text, int *kind)
{
    static const struct
    {
        const char *name;
        int kind;
    } names[] = {{"fat12", MKFS_FAT12}, {"fat16", MKFS_FAT16}, {"fat32", MKFS_FAT32},
                 {"fat", MKFS_FAT_AUTO}, {"exfat", MKFS_EXFAT}, {"ext4", MKFS_EXT4}};
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); ++i)
        if (same_word(text, names[i].name))
        {
            *kind = names[i].kind;
            return true;
        }
    return false;
}

typedef struct
{
    unsigned disk;
    uint32_t start;
    uint32_t written;
    uint32_t total;
    uint32_t shown;
} format_context_t;

static bool format_write(void *context, uint32_t lba, uint32_t count, const void *data)
{
    format_context_t *c = context;
    c->written += count;
    return disk_write(c->disk, c->start + lba, count, data);
}

static uint32_t unix_now(void)
{
    rtc_time_t t;
    if (!app_api->rtc_read || !app_api->rtc_read(&t))
        return 0;
    static const uint16_t before[12] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
    uint32_t year = t.year;
    if (year < 1970 || t.month < 1 || t.month > 12)
        return 0;
    uint32_t days = (year - 1970) * 365u + (year - 1969) / 4u + before[t.month - 1] + t.day - 1;
    if (t.month > 2 && year % 4 == 0)
        ++days;
    return days * 86400u + t.hour * 3600u + t.minute * 60u + t.second;
}

mkfs_result_t disk_format(unsigned disk, uint32_t start, uint32_t sectors, int kind, const char *label)
{
    format_context_t context = {.disk = disk, .start = start, .total = sectors};
    uint32_t serial = 0;
    if (!app_api->random || !app_api->random(&serial, sizeof(serial)))
        serial = app_api->milliseconds() * 2654435761u;
    mkfs_options_t options = {.sectors = sectors,
                              .hidden = start,
                              .serial = serial,
                              .now = unix_now(),
                              .label = label,
                              .write = format_write,
                              .context = &context};
    return mkfs_format(kind, &options);
}

const char *fs_type_name(uint8_t type)
{
    static const char *names[] = {"none", "FAT12", "FAT16", "FAT32", "exFAT", "ext2", "ext3", "ext4"};
    return type < sizeof(names) / sizeof(names[0]) ? names[type] : "?";
}
