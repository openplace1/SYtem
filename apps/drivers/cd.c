#include "runtime.h"

/* The CD driver: ROLE=CD in DRIVERS.CFG, without ports or IRQ. It reads ISO 9660 discs in an
   ATAPI drive for the /CD folder. The kernel keeps the disk controller and sends the drive
   only the SCSI packets that read (DRIVER_DEVICE_CD_PACKET); this driver knows the file
   system. The kernel passes it the requests of programs for paths in /CD one at a time
   (KERNEL_MSG_CD), and it answers with DRIVER_PUBLISH_CD.

   Names are the long ones of a Joliet volume descriptor when the disc has one (in UTF-8),
   else those of the primary one. The old calls get 8.3 aliases such as LONGFI~1.TXT,
   numbered in the order of the folder; paths may use either, in any case. */

#define SECTOR 2048u
#define CACHE_SECTORS 32u
#define READ_SECTORS 32u /* the most one READ(10) asks for: 64 KiB */
#define CHECK_MS 1000u   /* how often the drive is asked whether the disc changed */
#define PATH_DEPTH 32u   /* ISO 9660 allows eight levels of folders, Joliet discs more */

typedef struct
{
    uint32_t extent; /* first sector */
    uint32_t size;   /* bytes */
    bool directory;
    char name[13];                    /* the 8.3 alias */
    char long_name[FS_NAME_CAPACITY]; /* UTF-8 */
} record_t;

static uint32_t drive;
static bool mounted;
static bool no_disc;
static uint32_t checked_ms;
static bool ever_checked;
static record_t root;
static bool joliet; /* names are UCS-2 of a Joliet volume descriptor */

static uint32_t cache_lba[CACHE_SECTORS];
static uint32_t cache_used[CACHE_SECTORS];
static bool cache_valid[CACHE_SECTORS];
static uint8_t cache[CACHE_SECTORS][SECTOR];
static uint32_t cache_clock;

static uint8_t span[(READ_SECTORS + 1) * SECTOR];
static struct
{
    driver_cd_answer_t header;
    uint8_t data[DRIVER_CD_DATA_LIMIT];
} answer;

/* The drive */

static uint32_t sense_key;  /* of the last command that failed, from REQUEST SENSE */
static uint32_t sense_code; /* ASC << 8 | ASCQ */

static bool packet(const uint8_t command[12], void *buffer, uint32_t size, uint32_t *count)
{
    driver_cd_packet_t request = {
        .drive = drive, .buffer = (uint32_t)(uintptr_t)buffer, .size = size};
    for (unsigned i = 0; i < 12; ++i)
        request.packet[i] = command[i];
    uint32_t result[4];
    if (app_api->driver_device(DRIVER_DEVICE_CD_PACKET, (uint32_t)(uintptr_t)&request, 0, result) !=
        0)
        return false;
    if (count)
        *count = result[0];
    if (!result[1])
        return true;
    /* What went wrong; a failing REQUEST SENSE leaves only the error register's key. */
    sense_key = (result[1] >> 4) & 15u;
    sense_code = 0;
    uint8_t sense[18] = {0};
    uint8_t ask[12] = {0x03, 0, 0, 0, sizeof(sense), 0};
    request = (driver_cd_packet_t){
        .drive = drive, .buffer = (uint32_t)(uintptr_t)sense, .size = sizeof(sense)};
    for (unsigned i = 0; i < 12; ++i)
        request.packet[i] = ask[i];
    if (app_api->driver_device(DRIVER_DEVICE_CD_PACKET, (uint32_t)(uintptr_t)&request, 0, result) ==
            0 &&
        !result[1] && result[0] >= 14)
    {
        sense_key = sense[2] & 15u;
        sense_code = (uint32_t)sense[12] << 8 | sense[13];
    }
    return false;
}

static bool read_sectors(uint32_t lba, uint32_t count, void *buffer)
{
    uint8_t command[12] = {
        0x28,         0, (uint8_t)(lba >> 24),  (uint8_t)(lba >> 16), (uint8_t)(lba >> 8),
        (uint8_t)lba, 0, (uint8_t)(count >> 8), (uint8_t)count};
    uint32_t got = 0;
    for (unsigned attempt = 0; attempt < 3; ++attempt)
        if (packet(command, buffer, count * SECTOR, &got) && got == count * SECTOR)
            return true;
    return false;
}

static void forget(void)
{
    mounted = false;
    for (unsigned i = 0; i < CACHE_SECTORS; ++i)
        cache_valid[i] = false;
}

/* Asks the drive whether a disc is in and whether it changed since the last time. */
static void check_disc(void)
{
    uint32_t now = app_api->milliseconds();
    if (ever_checked && now - checked_ms < CHECK_MS)
        return;
    ever_checked = true;
    checked_ms = now;
    static const uint8_t ready[12] = {0x00};
    for (unsigned attempt = 0; attempt < 3; ++attempt)
    {
        if (packet(ready, 0, 0, 0))
        {
            no_disc = false;
            return;
        }
        if (sense_key == 6) /* UNIT ATTENTION: a new disc, or the drive was reset */
        {
            forget();
            continue;
        }
        break;
    }
    /* NOT READY: no disc (ASC 3A), or it is still spinning up */
    forget();
    no_disc = true;
}

static const uint8_t *sector(uint32_t lba)
{
    unsigned oldest = 0;
    for (unsigned i = 0; i < CACHE_SECTORS; ++i)
    {
        if (cache_valid[i] && cache_lba[i] == lba)
        {
            cache_used[i] = ++cache_clock;
            return cache[i];
        }
        if (!cache_valid[i] || cache_used[i] < cache_used[oldest])
            oldest = i;
    }
    if (!read_sectors(lba, 1, cache[oldest]))
        return 0;
    cache_lba[oldest] = lba;
    cache_valid[oldest] = true;
    cache_used[oldest] = ++cache_clock;
    return cache[oldest];
}

/* ISO 9660 */

static uint32_t le32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 | (uint32_t)bytes[2] << 16 |
           (uint32_t)bytes[3] << 24;
}

static bool mount(void)
{
    if (mounted)
        return true;
    /* The kernel notes the size for the list of devices. */
    static const uint8_t capacity[12] = {0x25};
    uint8_t size[8];
    (void)packet(capacity, size, sizeof(size), 0);
    /* the primary volume descriptor, or a Joliet one (escape %/@, %/C or %/E) after it */
    bool found = false;
    for (uint32_t lba = 16; lba < 64; ++lba)
    {
        const uint8_t *descriptor = sector(lba);
        if (!descriptor || descriptor[1] != 'C' || descriptor[2] != 'D' || descriptor[3] != '0' ||
            descriptor[4] != '0' || descriptor[5] != '1' || descriptor[0] == 255)
            break;
        bool names = descriptor[0] == 2 && descriptor[88] == 0x25 && descriptor[89] == 0x2F &&
                     (descriptor[90] == 0x40 || descriptor[90] == 0x43 || descriptor[90] == 0x45);
        if ((descriptor[0] != 1 || found) && !names)
            continue;
        if ((descriptor[128] | descriptor[129] << 8) != SECTOR)
            continue;
        const uint8_t *record = descriptor + 156;
        root = (record_t){.extent = le32(record + 2), .size = le32(record + 10), .directory = true};
        found = true;
        joliet = names;
        if (names)
            break;
    }
    mounted = found;
    return found;
}

static char upper(char c)
{
    return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
}

static bool short_char(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '$' ||
           c == '~' || c == '!' || c == '#' || c == '%' || c == '&' || c == '@' || c == '(' ||
           c == ')';
}

/* The name of an entry: its own when it is 8.3, otherwise an alias with ~number. */
static void entry_name(const uint8_t *identifier, uint32_t length, bool directory,
                       uint32_t *aliases, char name[13])
{
    char text[32];
    uint32_t used = 0;
    for (uint32_t i = 0; i < length && identifier[i] != ';' && used < sizeof(text) - 1; ++i)
        text[used++] = upper((char)identifier[i]);
    while (used && text[used - 1] == '.')
        --used;
    text[used] = '\0';
    int dot = -1;
    bool plain = used > 0;
    for (uint32_t i = 0; i < used; ++i)
        if (text[i] == '.')
        {
            if (dot >= 0 || directory)
                plain = false;
            dot = (int)i;
        }
        else if (!short_char(text[i]))
            plain = false;
    uint32_t base = dot >= 0 ? (uint32_t)dot : used;
    uint32_t extension = dot >= 0 ? used - (uint32_t)dot - 1 : 0;
    if (plain && base >= 1 && base <= 8 && extension <= 3)
    {
        for (uint32_t i = 0; i <= used; ++i)
            name[i] = text[i];
        return;
    }
    uint32_t number = ++*aliases;
    char digits[8];
    uint32_t count = 0;
    do
        digits[count++] = (char)('0' + number % 10);
    while ((number /= 10) && count < 6);
    uint32_t keep = 7 - count;
    uint32_t at = 0;
    uint32_t last_dot = dot >= 0 ? (uint32_t)dot : used;
    for (uint32_t i = used; i-- > 0;)
        if (text[i] == '.')
        {
            last_dot = i;
            break;
        }
    for (uint32_t i = 0; i < last_dot && at < keep; ++i)
        if (short_char(text[i]))
            name[at++] = text[i];
    if (!at)
        name[at++] = '_';
    name[at++] = '~';
    while (count)
        name[at++] = digits[--count];
    if (last_dot < used && !directory)
    {
        uint32_t start = at;
        name[at++] = '.';
        for (uint32_t i = last_dot + 1; i < used && at - start <= 3; ++i)
            if (short_char(text[i]))
                name[at++] = text[i];
        if (at == start + 1)
            --at;
    }
    name[at] = '\0';
}

/* The long name of an entry in UTF-8: UCS-2 (with surrogate pairs) on Joliet discs, the
   bytes of the identifier else; without the version ";1" and dots at its end. */
static void long_name(const uint8_t *identifier, uint32_t length, char name[FS_NAME_CAPACITY])
{
    uint32_t used = 0;
    for (uint32_t i = 0; i < length;)
    {
        uint32_t c;
        if (joliet)
        {
            if (i + 1 >= length)
                break;
            c = (uint32_t)identifier[i] << 8 | identifier[i + 1];
            i += 2;
            if (c >= 0xD800 && c <= 0xDBFF && i + 1 < length)
            {
                uint32_t low = (uint32_t)identifier[i] << 8 | identifier[i + 1];
                if (low >= 0xDC00 && low <= 0xDFFF)
                {
                    c = 0x10000 + ((c - 0xD800) << 10) + (low - 0xDC00);
                    i += 2;
                }
            }
            if (c >= 0xD800 && c <= 0xDFFF)
                c = '_';
        }
        else
            c = identifier[i++];
        if (c == ';')
            break;
        if (c < 0x20 || c == '/' || c == 0x7F || (!joliet && c >= 0x80))
            c = '_';
        uint32_t bytes = c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
        if (used + bytes >= FS_NAME_CAPACITY)
            break;
        if (bytes == 1)
            name[used++] = (char)c;
        else
        {
            static const uint8_t lead[5] = {0, 0, 0xC0, 0xE0, 0xF0};
            name[used++] = (char)(lead[bytes] | (c >> (6 * (bytes - 1))));
            for (uint32_t k = bytes - 1; k-- > 0;)
                name[used++] = (char)(0x80 | ((c >> (6 * k)) & 0x3F));
        }
    }
    while (used && name[used - 1] == '.')
        --used;
    name[used] = '\0';
}

/* Goes through the entries of a folder; visit returns false to stop. */
static bool walk(const record_t *folder, bool (*visit)(const record_t *entry, void *context),
                 void *context, bool *failed)
{
    uint32_t aliases = 0;
    *failed = false;
    for (uint32_t offset = 0; offset < folder->size; offset += SECTOR)
    {
        const uint8_t *data = sector(folder->extent + offset / SECTOR);
        if (!data)
        {
            *failed = true;
            return false;
        }
        for (uint32_t at = 0; at + 34 <= SECTOR && data[at];)
        {
            uint32_t length = data[at];
            uint32_t name_length = data[at + 32];
            if (length < 34 || at + length > SECTOR || 33 + name_length > length)
                break;
            const uint8_t *identifier = data + at + 33;
            bool special = name_length == 1 && (identifier[0] == 0 || identifier[0] == 1);
            bool hidden = (data[at + 25] & 1u) != 0;
            if (!special && !hidden)
            {
                static record_t entry;
                entry = (record_t){.extent = le32(data + at + 2),
                                   .size = le32(data + at + 10),
                                   .directory = (data[at + 25] & 2u) != 0};
                long_name(identifier, name_length, entry.long_name);
                /* the alias comes from the long name, other characters than ASCII as _ */
                uint8_t ascii[32];
                uint32_t count = 0;
                for (uint32_t i = 0; entry.long_name[i] && count < sizeof(ascii); ++i)
                    if (((uint8_t)entry.long_name[i] & 0xC0) != 0x80)
                        ascii[count++] = (uint8_t)entry.long_name[i] < 0x80 ? (uint8_t)entry.long_name[i] : '_';
                entry_name(ascii, count, entry.directory, &aliases, entry.name);
                if (!visit(&entry, context))
                    return false;
            }
            at += length;
        }
    }
    return true;
}

typedef struct
{
    const char *name;
    record_t found;
    bool hit;
} search_t;

static bool same_name(const char *a, const char *b)
{
    while (*a && upper(*a) == upper(*b))
    {
        ++a;
        ++b;
    }
    return !*a && !*b;
}

static bool match(const record_t *entry, void *context)
{
    search_t *search = context;
    if (!same_name(entry->name, search->name) && !same_name(entry->long_name, search->name))
        return true;
    search->found = *entry;
    search->hit = true;
    return false;
}

/* The entry a path names; "/" is the root folder. */
static uint32_t find(const char *path, record_t *entry)
{
    *entry = root;
    char part[FS_NAME_CAPACITY];
    unsigned depth = 0;
    while (*path)
    {
        while (*path == '/')
            ++path;
        if (!*path)
            break;
        unsigned length = 0;
        while (path[length] && path[length] != '/')
        {
            if (length + 1 >= sizeof(part))
                return FAT32_NOT_FOUND;
            part[length] = path[length];
            ++length;
        }
        part[length] = '\0';
        path += length;
        if (!entry->directory || ++depth > PATH_DEPTH)
            return FAT32_NOT_FOUND;
        static search_t search;
        search = (search_t){.name = part};
        bool failed;
        (void)walk(entry, match, &search, &failed);
        if (failed)
            return FAT32_IO_ERROR;
        if (!search.hit)
            return FAT32_NOT_FOUND;
        *entry = search.found;
    }
    return FAT32_OK;
}

/* Requests */

static fat32_entry_t to_entry(const record_t *record)
{
    fat32_entry_t entry = {.cluster = record->extent,
                           .size = record->directory ? 0 : record->size,
                           .directory = record->directory};
    for (unsigned i = 0; i < sizeof(entry.name); ++i)
        entry.name[i] = record->name[i];
    return entry;
}

static fs_entry_t to_long_entry(const record_t *record)
{
    fs_entry_t entry = {.flags = (uint8_t)((record->directory ? FS_ENTRY_DIRECTORY : 0) | FS_ENTRY_READ_ONLY),
                        .mode = record->directory ? 0555 : 0444,
                        .size = record->directory ? 0 : record->size,
                        .id = record->extent};
    for (unsigned i = 0; i < sizeof(entry.alias); ++i)
        entry.alias[i] = record->name[i];
    for (unsigned i = 0; i < sizeof(entry.name) && record->long_name[i]; ++i)
        entry.name[i] = record->long_name[i];
    if (!entry.name[0])
        for (unsigned i = 0; i < sizeof(entry.alias); ++i)
            entry.name[i] = record->name[i];
    return entry;
}

typedef struct
{
    uint32_t skip;
    uint32_t limit;
    uint32_t count;
    bool long_entries;
    void *out;
} listing_t;

static bool add(const record_t *record, void *context)
{
    listing_t *listing = context;
    if (listing->skip)
    {
        --listing->skip;
        return true;
    }
    if (listing->count >= listing->limit)
        return false;
    if (listing->long_entries)
        ((fs_entry_t *)listing->out)[listing->count++] = to_long_entry(record);
    else
        ((fat32_entry_t *)listing->out)[listing->count++] = to_entry(record);
    return true;
}

static uint32_t read_file(const record_t *file, uint32_t offset, uint32_t capacity, uint32_t *count)
{
    *count = 0;
    if (offset >= file->size)
        return FAT32_OK;
    if (capacity > file->size - offset)
        capacity = file->size - offset;
    while (*count < capacity)
    {
        uint32_t position = offset + *count;
        uint32_t first = position / SECTOR;
        uint32_t skip = position % SECTOR;
        uint32_t want = capacity - *count;
        uint32_t sectors = (skip + want + SECTOR - 1) / SECTOR;
        if (sectors > READ_SECTORS)
            sectors = READ_SECTORS;
        if (!read_sectors(file->extent + first, sectors, span))
            return FAT32_IO_ERROR;
        uint32_t part = sectors * SECTOR - skip;
        if (part > want)
            part = want;
        for (uint32_t i = 0; i < part; ++i)
            answer.data[*count + i] = span[skip + i];
        *count += part;
    }
    return FAT32_OK;
}

static uint32_t serve(const kernel_cd_t *request, uint32_t *count)
{
    *count = 0;
    check_disc();
    bool root_only = request->path[0] == '/' && !request->path[1];
    if (no_disc || !mount())
    {
        /* /CD stays an empty folder without a disc */
        if (!root_only)
            return FAT32_NOT_FOUND;
        if (request->request == DRIVER_CD_STAT)
        {
            fat32_entry_t entry = {.name = "CD", .directory = true};
            *(fat32_entry_t *)answer.data = entry;
            *count = 1;
        }
        if (request->request == DRIVER_CD_STAT_LONG)
        {
            *(fs_entry_t *)answer.data = to_long_entry(&(record_t){.directory = true, .name = "CD", .long_name = "CD"});
            *count = 1;
        }
        return request->request == DRIVER_CD_READ ? FAT32_IS_DIRECTORY : FAT32_OK;
    }
    static record_t entry;
    uint32_t result = find(request->path, &entry);
    if (result != FAT32_OK)
        return result;
    if (root_only)
    {
        entry.name[0] = entry.long_name[0] = 'C';
        entry.name[1] = entry.long_name[1] = 'D';
        entry.name[2] = entry.long_name[2] = '\0';
    }
    switch (request->request)
    {
    case DRIVER_CD_STAT:
        *(fat32_entry_t *)answer.data = to_entry(&entry);
        *count = 1;
        return FAT32_OK;
    case DRIVER_CD_STAT_LONG:
        *(fs_entry_t *)answer.data = to_long_entry(&entry);
        *count = 1;
        return FAT32_OK;
    case DRIVER_CD_LIST:
    case DRIVER_CD_LIST_LONG:
    {
        if (!entry.directory)
            return FAT32_NOT_DIRECTORY;
        bool long_entries = request->request == DRIVER_CD_LIST_LONG;
        uint32_t most = DRIVER_CD_DATA_LIMIT / (long_entries ? sizeof(fs_entry_t) : sizeof(fat32_entry_t));
        listing_t listing = {.skip = request->offset,
                             .limit = request->capacity < most ? request->capacity : most,
                             .long_entries = long_entries,
                             .out = answer.data};
        bool failed;
        (void)walk(&entry, add, &listing, &failed);
        if (failed)
            return FAT32_IO_ERROR;
        *count = listing.count;
        return FAT32_OK;
    }
    case DRIVER_CD_READ:
        if (entry.directory)
            return FAT32_IS_DIRECTORY;
        if (request->capacity > DRIVER_CD_DATA_LIMIT)
            return FAT32_TOO_LARGE;
        return read_file(&entry, request->offset, request->capacity, count);
    default:
        return FAT32_UNSUPPORTED;
    }
}

int main(void)
{
    uint32_t result[4];
    if (app_api->driver_device(DRIVER_DEVICE_CD_INFO, 0, 0, result) != 0)
    {
        app_api->print("CD: this driver needs ROLE=CD in DRIVERS.CFG.\n");
        return 1;
    }
    uint32_t drives = result[0];
    if (!drives)
    {
        app_api->print("CD: no CD drive.\n");
        return 0;
    }
    while (!(drives & (1u << drive)))
        ++drive;
    /* A disc already in is read now, so the list of devices shows its size. */
    check_disc();
    if (!no_disc)
        (void)mount();
    for (;;)
    {
        static uint8_t message[MSG_SIZE_LIMIT];
        uint32_t sender = 0;
        int32_t size = app_api->msg_receive(message, sizeof(message), &sender, MSG_WAIT);
        const kernel_cd_t *request = (const kernel_cd_t *)message;
        if (size != (int32_t)sizeof(kernel_cd_t) || sender || request->type != KERNEL_MSG_CD)
            continue;
        uint32_t count = 0;
        answer.header.result = serve(request, &count);
        answer.header.count = answer.header.result == FAT32_OK ? count : 0;
        uint32_t each = request->request == DRIVER_CD_READ ? 1u
                        : request->request == DRIVER_CD_STAT_LONG || request->request == DRIVER_CD_LIST_LONG
                            ? sizeof(fs_entry_t)
                            : sizeof(fat32_entry_t);
        uint32_t bytes = answer.header.count * each;
        (void)app_api->driver_publish(DRIVER_PUBLISH_CD, &answer, sizeof(answer.header) + bytes);
    }
}
