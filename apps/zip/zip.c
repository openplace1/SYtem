#include "runtime.h"
#include "lib/heap.h"
#include "lib/inflate.h"
#include "shell/shell_internal.h"

/* zip ARCHIVE.ZIP PATH... packs files and folders (with everything in them) into a ZIP
   archive; unzip ARCHIVE.ZIP [FOLDER] unpacks one, unzip -l ARCHIVE.ZIP lists it. The same
   source gives both programs (UNZIP is defined for the second). Names are UTF-8 (flag 11),
   files are compressed with DEFLATE (fixed Huffman codes and LZ77 matches) or stored when
   that is not smaller. An archive, and every file in it, is at most 8 MiB. */

#define LIMIT (8u * 1024u * 1024u)
#define MAX_ENTRIES 4096u
#define NAME_MAX 256u

static void print_number(uint32_t value)
{
    char digits[12];
    unsigned n = 0;
    do
        digits[n++] = (char)('0' + value % 10);
    while (value /= 10);
    while (n)
        app_api->putc(digits[--n]);
}

static void say(const char *a, const char *b)
{
    app_api->print(a);
    if (b)
        app_api->print(b);
    app_api->putc('\n');
}

static uint32_t length(const char *text)
{
    uint32_t n = 0;
    while (text[n])
        ++n;
    return n;
}

static void copy(char *to, const char *from, uint32_t capacity)
{
    uint32_t i = 0;
    for (; from[i] && i + 1 < capacity; ++i)
        to[i] = from[i];
    to[i] = '\0';
}

__attribute__((unused)) static void put16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

__attribute__((unused)) static void put32(uint8_t *p, uint32_t v)
{
    put16(p, v);
    put16(p + 2, v >> 16);
}

static uint32_t get16(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8;
}

__attribute__((unused)) static uint32_t get32(const uint8_t *p)
{
    return get16(p) | get16(p + 2) << 16;
}

/* A whole file into memory from the heap; 0 when it cannot be read */
static uint8_t *read_whole(const char *path, uint32_t *size)
{
    fs_entry_t entry;
    if (app_api->stat_long(path, &entry) != FAT32_OK || (entry.flags & FS_ENTRY_DIRECTORY) ||
        entry.size_high || entry.size > LIMIT)
        return 0;
    uint8_t *data = heap_alloc(entry.size + 1);
    if (!data)
        return 0;
    uint32_t at = 0;
    while (at < entry.size)
    {
        uint32_t got = 0, want = entry.size - at < 65536 ? entry.size - at : 65536;
        if (app_api->read_at(path, at, data + at, want, &got) != FAT32_OK || !got)
            break;
        at += got;
    }
    if (at != entry.size)
    {
        heap_free(data);
        return 0;
    }
    *size = entry.size;
    return data;
}

static bool write_whole(const char *path, const uint8_t *data, uint32_t size)
{
    return app_api->write_file(path, data, size) == FAT32_OK;
}

#ifndef UNZIP

static bool shell_same_path(const char *a, const char *b)
{
    for (;; ++a, ++b)
    {
        char x = *a >= 'a' && *a <= 'z' ? (char)(*a - 32) : *a;
        char y = *b >= 'a' && *b <= 'z' ? (char)(*b - 32) : *b;
        if (x != y)
            return false;
        if (!x)
            return true;
    }
}

/* ---- DEFLATE with the fixed codes ---- */

static uint8_t *out_data;
static uint32_t out_size, out_capacity;
static uint32_t bit_buffer, bit_count;
static bool out_full;

static void bits(uint32_t value, uint32_t count)
{
    bit_buffer |= value << bit_count;
    bit_count += count;
    while (bit_count >= 8)
    {
        if (out_size < out_capacity)
            out_data[out_size++] = (uint8_t)bit_buffer;
        else
            out_full = true;
        bit_buffer >>= 8;
        bit_count -= 8;
    }
}

/* Huffman codes go most significant bit first */
static void code(uint32_t value, uint32_t count)
{
    uint32_t reversed = 0;
    for (uint32_t i = 0; i < count; ++i)
        reversed |= ((value >> i) & 1) << (count - 1 - i);
    bits(reversed, count);
}

static void literal(uint32_t symbol)
{
    if (symbol < 144)
        code(0x30 + symbol, 8);
    else if (symbol < 256)
        code(0x190 + symbol - 144, 9);
    else if (symbol < 280)
        code(symbol - 256, 7);
    else
        code(0xC0 + symbol - 280, 8);
}

static const uint16_t length_base[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                         31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const uint8_t length_extra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                         2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const uint16_t distance_base[30] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,
                                           33,  49,  65,  97,  129, 193,  257,  385,  513,  769,
                                           1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
static const uint8_t distance_extra[30] = {0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                           6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

static void match(uint32_t size, uint32_t distance)
{
    unsigned l = 28;
    while (length_base[l] > size)
        --l;
    literal(257 + l);
    bits(size - length_base[l], length_extra[l]);
    unsigned d = 29;
    while (distance_base[d] > distance)
        --d;
    code(d, 5);
    bits(distance - distance_base[d], distance_extra[d]);
}

#define WINDOW 32768u
#define HASH_SIZE 32768u
#define CHAIN 48u

static int32_t *head;
static int32_t *previous;

static uint32_t hash3(const uint8_t *p)
{
    return ((uint32_t)p[0] << 10 ^ (uint32_t)p[1] << 5 ^ p[2]) & (HASH_SIZE - 1);
}

/* Compresses data into output; returns the compressed size, or 0 when it is not smaller */
static uint32_t deflate(const uint8_t *data, uint32_t size, uint8_t *output, uint32_t capacity)
{
    out_data = output;
    out_size = 0;
    out_capacity = capacity;
    bit_buffer = bit_count = 0;
    out_full = false;
    for (uint32_t i = 0; i < HASH_SIZE; ++i)
        head[i] = -1;
    bits(1, 1); /* the last block */
    bits(1, 2); /* fixed codes */
    uint32_t at = 0;
    while (at < size && !out_full)
    {
        uint32_t best = 0, best_distance = 0;
        if (at + 3 <= size)
        {
            uint32_t h = hash3(data + at);
            int32_t candidate = head[h];
            uint32_t limit = size - at < 258 ? size - at : 258;
            for (unsigned chain = 0; candidate >= 0 && chain < CHAIN; ++chain)
            {
                uint32_t distance = at - (uint32_t)candidate;
                if (distance > WINDOW - 1)
                    break;
                uint32_t n = 0;
                while (n < limit && data[candidate + n] == data[at + n])
                    ++n;
                if (n > best)
                {
                    best = n;
                    best_distance = distance;
                    if (n == limit)
                        break;
                }
                candidate = previous[candidate % WINDOW];
            }
        }
        uint32_t step = best >= 3 ? best : 1;
        if (best >= 3)
            match(best, best_distance);
        else
            literal(data[at]);
        for (uint32_t k = 0; k < step; ++k, ++at)
            if (at + 3 <= size)
            {
                uint32_t h = hash3(data + at);
                previous[at % WINDOW] = head[h];
                head[h] = (int32_t)at;
            }
    }
    literal(256);
    bits(0, 7); /* flush the last byte */
    return out_full || out_size >= size ? 0 : out_size;
}

/* ---- the archive ---- */

typedef struct
{
    char name[NAME_MAX];
    uint32_t crc, packed, size, offset, time;
    uint16_t method;
    bool directory;
} member_t;

static member_t *members;
static uint32_t member_count;
static uint8_t *archive;
static uint32_t archive_size;
static char archive_path[SHELL_PATH_MAX];
static uint32_t failures;

static void dos_time(uint32_t seconds, uint16_t *time, uint16_t *date)
{
    if (!seconds)
        seconds = 315532800u + 86400u; /* 1980-01-02 */
    uint32_t days = seconds / 86400, rest = seconds % 86400;
    uint32_t year = 1970;
    for (;;)
    {
        uint32_t in_year = (year % 4 == 0 && (year % 100 || year % 400 == 0)) ? 366 : 365;
        if (days < in_year)
            break;
        days -= in_year;
        ++year;
    }
    static const uint8_t month_days[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    uint32_t month = 0;
    for (; month < 12; ++month)
    {
        uint32_t n = month_days[month] + (month == 1 && year % 4 == 0 && (year % 100 || year % 400 == 0));
        if (days < n)
            break;
        days -= n;
    }
    if (year < 1980)
        year = 1980;
    *date = (uint16_t)((year - 1980) << 9 | (month + 1) << 5 | (days + 1));
    *time = (uint16_t)((rest / 3600) << 11 | (rest / 60 % 60) << 5 | (rest % 60) / 2);
}

static bool utf8_name(const char *name)
{
    for (; *name; ++name)
        if ((uint8_t)*name >= 0x80)
            return true;
    return false;
}

static bool reserve(uint32_t more)
{
    if (archive_size + more > LIMIT)
    {
        say("zip: the archive would be larger than 8 MiB.", 0);
        return false;
    }
    return true;
}

static void header(uint8_t *p, const member_t *m, uint16_t date, uint16_t time)
{
    put16(p + 4, 20);
    put16(p + 6, utf8_name(m->name) ? 0x0800 : 0);
    put16(p + 8, m->method);
    put16(p + 10, time);
    put16(p + 12, date);
    put32(p + 14, m->crc);
    put32(p + 18, m->packed);
    put32(p + 22, m->size);
    put16(p + 26, length(m->name));
    put16(p + 28, 0);
}

static bool add_member(const char *name, const uint8_t *data, uint32_t size, uint32_t modified, bool directory)
{
    if (member_count >= MAX_ENTRIES)
    {
        say("zip: too many files.", 0);
        return false;
    }
    member_t *m = &members[member_count];
    copy(m->name, name, sizeof(m->name));
    uint32_t name_length = length(m->name);
    m->directory = directory;
    m->size = size;
    m->time = modified;
    m->crc = size ? crc32_update(0, data, size) : 0;
    m->offset = archive_size;
    if (!reserve(30 + name_length + size + 16))
        return false;
    uint8_t *body = archive + archive_size + 30 + name_length;
    uint32_t packed = size > 64 ? deflate(data, size, body, size) : 0;
    if (packed)
        m->method = 8;
    else
    {
        m->method = 0;
        packed = size;
        for (uint32_t i = 0; i < size; ++i)
            body[i] = data[i];
    }
    m->packed = packed;
    uint16_t date, time;
    dos_time(modified, &time, &date);
    uint8_t *p = archive + archive_size;
    put32(p, 0x04034B50);
    header(p, m, date, time);
    for (uint32_t i = 0; i < name_length; ++i)
        p[30 + i] = (uint8_t)m->name[i];
    archive_size += 30 + name_length + packed;
    ++member_count;
    return true;
}

static bool add_path(const char *path, const char *name, unsigned depth)
{
    fs_entry_t entry;
    if (app_api->stat_long(path, &entry) != FAT32_OK)
    {
        say("zip: cannot read ", path);
        ++failures;
        return true;
    }
    if (!(entry.flags & FS_ENTRY_DIRECTORY))
    {
        if (shell_same_path(path, archive_path))
            return true;
        uint32_t size = 0;
        uint8_t *data = read_whole(path, &size);
        if (!data && entry.size)
        {
            say("zip: cannot read ", path);
            ++failures;
            return true;
        }
        bool ok = add_member(name, data, data ? size : 0, entry.modified, false);
        if (data)
            heap_free(data);
        if (ok)
        {
            app_api->print("  adding ");
            say(name, 0);
        }
        return ok;
    }
    char folder_name[NAME_MAX];
    copy(folder_name, name, sizeof(folder_name) - 1);
    uint32_t n = length(folder_name);
    folder_name[n] = '/';
    folder_name[n + 1] = '\0';
    if (!add_member(folder_name, 0, 0, entry.modified, true))
        return false;
    if (depth > 16)
        return true;
    static fs_entry_t child;
    for (uint32_t index = 0;; ++index)
    {
        uint32_t count = 0;
        if (app_api->list_long(path, index, &child, 1, &count) != FAT32_OK || !count)
            return true;
        if (child.name[0] == '.' && (!child.name[1] || (child.name[1] == '.' && !child.name[2])))
            continue;
        char inner_path[SHELL_PATH_MAX];
        char inner_name[NAME_MAX];
        if (!path_join(path, child.name, inner_path) || n + 1 + length(child.name) >= NAME_MAX)
        {
            say("zip: path too long: ", child.name);
            ++failures;
            continue;
        }
        copy(inner_name, folder_name, sizeof(inner_name));
        copy(inner_name + n + 1, child.name, sizeof(inner_name) - n - 1);
        if (!add_path(inner_path, inner_name, depth + 1))
            return false;
    }
}

static bool finish(void)
{
    uint32_t start = archive_size;
    for (uint32_t i = 0; i < member_count; ++i)
    {
        const member_t *m = &members[i];
        uint32_t name_length = length(m->name);
        if (!reserve(46 + name_length + 22))
            return false;
        uint8_t *p = archive + archive_size;
        uint16_t date, time;
        dos_time(m->time, &time, &date);
        put32(p, 0x02014B50);
        put16(p + 4, 0x031E); /* made by Unix-like systems, version 3.0 */
        header(p + 2, m, date, time);
        put16(p + 30, 0);
        put16(p + 32, 0);
        put16(p + 34, 0);
        put16(p + 36, 0);
        put32(p + 38, m->directory ? (040755u << 16 | 0x10) : (0100644u << 16));
        put32(p + 42, m->offset);
        for (uint32_t k = 0; k < name_length; ++k)
            p[46 + k] = (uint8_t)m->name[k];
        archive_size += 46 + name_length;
    }
    uint8_t *e = archive + archive_size;
    put32(e, 0x06054B50);
    put16(e + 4, 0);
    put16(e + 6, 0);
    put16(e + 8, member_count);
    put16(e + 10, member_count);
    put32(e + 12, archive_size - start);
    put32(e + 16, start);
    put16(e + 20, 0);
    archive_size += 22;
    return true;
}

int main(int argc, char **argv)
{
    if (argc < 3)
    {
        say("Usage: zip ARCHIVE.ZIP FILE|FOLDER...", 0);
        return 2;
    }
    if (!path_resolve(argv[1], archive_path))
    {
        say("zip: invalid archive name ", argv[1]);
        return 2;
    }
    archive = heap_alloc(LIMIT + 4096);
    members = heap_alloc(MAX_ENTRIES * sizeof(member_t));
    head = heap_alloc(HASH_SIZE * sizeof(int32_t));
    previous = heap_alloc(WINDOW * sizeof(int32_t));
    if (!archive || !members || !head || !previous)
    {
        say("zip: not enough memory.", 0);
        return 1;
    }
    for (int i = 2; i < argc; ++i)
    {
        char path[SHELL_PATH_MAX];
        if (!path_resolve(argv[i], path) || !path[1])
        {
            say("zip: cannot pack ", argv[i]);
            return 1;
        }
        const char *name = path;
        for (const char *c = path; *c; ++c)
            if (*c == '/')
                name = c + 1;
        if (!add_path(path, name, 0))
            return 1;
    }
    if (!finish() || !write_whole(archive_path, archive, archive_size))
    {
        say("zip: cannot write ", archive_path);
        return 1;
    }
    print_number(member_count);
    app_api->print(" entries, ");
    print_number(archive_size);
    app_api->print(" bytes in ");
    say(archive_path, failures ? " (some files were left out)" : 0);
    return failures ? 1 : 0;
}

#else

/* ---- unzip ---- */

static bool safe_name(char *name)
{
    if (!name[0] || name[0] == '/' || name[0] == '\\')
        return false;
    const char *part = name;
    for (char *c = name;; ++c)
    {
        if (*c == '\\')
            *c = '/';
        if (*c == '/' || !*c)
        {
            uint32_t n = (uint32_t)(c - part);
            if (n == 2 && part[0] == '.' && part[1] == '.')
                return false;
            if (n == 1 && part[0] == '.')
                return false;
            if (!*c)
                return true;
            part = c + 1;
        }
        else if ((uint8_t)*c < 0x20 || *c == ':')
            return false;
    }
}

/* Makes every folder on the way to path (path is changed back) */
static void make_parents(char *path, uint32_t from)
{
    for (char *c = path + from; *c; ++c)
        if (*c == '/')
        {
            *c = '\0';
            (void)app_api->make_directory(path);
            *c = '/';
        }
}

int main(int argc, char **argv)
{
    bool list = argc > 1 && argv[1][0] == '-' && argv[1][1] == 'l' && !argv[1][2];
    int first = list ? 2 : 1;
    if (argc < first + 1 || argc > first + 2)
    {
        say("Usage: unzip ARCHIVE.ZIP [FOLDER] | unzip -l ARCHIVE.ZIP", 0);
        return 2;
    }
    char path[SHELL_PATH_MAX], target[SHELL_PATH_MAX];
    if (!path_resolve(argv[first], path) || !path_resolve(argc > first + 1 ? argv[first + 1] : ".", target))
    {
        say("unzip: invalid path", 0);
        return 2;
    }
    uint32_t size = 0;
    uint8_t *zip = read_whole(path, &size);
    if (!zip)
    {
        say("unzip: cannot read ", path);
        return 1;
    }
    /* the end record, then the central directory */
    int32_t end = -1;
    for (int32_t at = (int32_t)size - 22; at >= 0 && at >= (int32_t)size - 22 - 65535; --at)
        if (get32(zip + at) == 0x06054B50)
        {
            end = at;
            break;
        }
    if (end < 0)
    {
        say("unzip: not a ZIP archive: ", path);
        return 1;
    }
    uint32_t count = get16(zip + end + 10), directory = get32(zip + end + 16);
    if (!list)
        (void)app_api->make_directory(target);
    uint32_t target_length = length(target), done = 0, failed = 0;
    uint32_t at = directory;
    for (uint32_t i = 0; i < count; ++i)
    {
        if (at + 46 > size || get32(zip + at) != 0x02014B50)
        {
            say("unzip: the archive is damaged.", 0);
            return 1;
        }
        uint32_t flags = get16(zip + at + 8), method = get16(zip + at + 10), crc = get32(zip + at + 16);
        uint32_t packed = get32(zip + at + 20), unpacked = get32(zip + at + 24);
        uint32_t name_length = get16(zip + at + 28), extra = get16(zip + at + 30), comment = get16(zip + at + 32);
        uint32_t local = get32(zip + at + 42);
        char name[NAME_MAX];
        uint32_t n = name_length < NAME_MAX - 1 ? name_length : NAME_MAX - 1;
        for (uint32_t k = 0; k < n; ++k)
            name[k] = (char)zip[at + 46 + k];
        name[n] = '\0';
        at += 46 + name_length + extra + comment;
        if (list)
        {
            print_number(unpacked);
            app_api->print("  ");
            say(name, 0);
            continue;
        }
        bool folder = n && name[n - 1] == '/';
        if (folder)
            name[n - 1] = '\0';
        if (!safe_name(name) || (flags & 1))
        {
            say(flags & 1 ? "  encrypted, skipped: " : "  unsafe name, skipped: ", name);
            ++failed;
            continue;
        }
        char out[SHELL_PATH_MAX];
        if (target_length + 1 + length(name) >= SHELL_PATH_MAX)
        {
            say("  path too long: ", name);
            ++failed;
            continue;
        }
        copy(out, target, sizeof(out));
        if (target_length > 1)
            out[target_length] = '/', out[target_length + 1] = '\0';
        copy(out + length(out), name, sizeof(out) - length(out));
        make_parents(out, target_length + 1);
        if (folder)
        {
            (void)app_api->make_directory(out);
            continue;
        }
        if (local + 30 > size || get32(zip + local) != 0x04034B50)
        {
            say("  damaged entry: ", name);
            ++failed;
            continue;
        }
        uint32_t data = local + 30 + get16(zip + local + 26) + get16(zip + local + 28);
        if (data + packed > size || unpacked > LIMIT)
        {
            say("  too large or damaged: ", name);
            ++failed;
            continue;
        }
        uint8_t *bytes = 0;
        bool ok = false;
        if (method == 0 && packed == unpacked)
            ok = crc32_update(0, zip + data, packed) == crc && write_whole(out, zip + data, packed);
        else if (method == 8 && (bytes = heap_alloc(unpacked + 1)) != 0)
        {
            uint32_t used = 0;
            int32_t got = inflate_raw(zip + data, packed, bytes, unpacked, &used);
            ok = got == (int32_t)unpacked && crc32_update(0, bytes, unpacked) == crc && write_whole(out, bytes, unpacked);
        }
        else if (method != 0 && method != 8)
        {
            say("  unknown compression, skipped: ", name);
            ++failed;
            continue;
        }
        if (bytes)
            heap_free(bytes);
        if (ok)
        {
            ++done;
            app_api->print("  ");
            say(name, 0);
        }
        else
        {
            say("  cannot unpack: ", name);
            ++failed;
        }
    }
    if (!list)
    {
        print_number(done);
        app_api->print(" files unpacked into ");
        say(target, failed ? " (some were not)" : 0);
    }
    return failed ? 1 : 0;
}

#endif
