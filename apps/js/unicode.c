#include "js/engine.h"

/* Unicode tables from the file of tools/make_unicode.py. Without the file, identifiers take
   any character above ASCII that is not a space, and case mapping knows Latin-1. */

typedef struct
{
    const uint32_t *data;
    uint32_t count; /* of records */
} table_t;

#define PROPERTY_LIMIT 160

static table_t id_start, id_continue, upper, lower, fold;
static struct
{
    const char *names;
    uint32_t names_length;
    table_t ranges;
} properties[PROPERTY_LIMIT];
static uint32_t property_count;

static uint32_t read32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

void js_set_unicode(js_t *js, const uint8_t *data, uint32_t size)
{
    (void)js;
    property_count = 0;
    id_start.count = id_continue.count = upper.count = lower.count = fold.count = 0;
    if (!data || size < 12 || data[0] != 'S' || data[1] != 'Y' || data[2] != 'U' ||
        data[3] != 'C' || ((uintptr_t)data & 3))
        return;
    uint32_t sections = read32(data + 8), at = 12;
    for (uint32_t i = 0; i < sections && at + 8 <= size; ++i)
    {
        uint32_t kind = read32(data + at), length = read32(data + at + 4);
        at += 8;
        if (length > size - at)
            break;
        const uint32_t *words = (const uint32_t *)(data + at);
        switch (kind)
        {
        case 1:
            id_start = (table_t){words, length / 8};
            break;
        case 2:
            id_continue = (table_t){words, length / 8};
            break;
        case 3:
            upper = (table_t){words, length / 16};
            break;
        case 4:
            lower = (table_t){words, length / 16};
            break;
        case 5:
            fold = (table_t){words, length / 8};
            break;
        case 6:
            if (property_count < PROPERTY_LIMIT && length >= 4)
            {
                uint32_t names = read32(data + at);
                if (names + 4 <= length)
                {
                    properties[property_count].names = (const char *)(data + at + 4);
                    properties[property_count].names_length = names;
                    properties[property_count].ranges = (table_t){
                        (const uint32_t *)(data + at + 4 + names), (length - 4 - names) / 8};
                    ++property_count;
                }
            }
            break;
        default:
            break;
        }
        at += (length + 3) & ~3u;
    }
}

static bool in_ranges(const table_t *t, uint32_t c)
{
    uint32_t low = 0, high = t->count;
    while (low < high)
    {
        uint32_t middle = (low + high) / 2;
        if (c < t->data[2 * middle])
            high = middle;
        else if (c > t->data[2 * middle + 1])
            low = middle + 1;
        else
            return true;
    }
    return false;
}

/* The record of a code point in a sorted table of records of the given width */
static const uint32_t *find_record(const table_t *t, uint32_t width, uint32_t c)
{
    uint32_t low = 0, high = t->count;
    while (low < high)
    {
        uint32_t middle = (low + high) / 2;
        uint32_t key = t->data[width * middle];
        if (c < key)
            high = middle;
        else if (c > key)
            low = middle + 1;
        else
            return t->data + width * middle;
    }
    return 0;
}

bool unicode_id_start(uint32_t c)
{
    if (c > 0x10FFFF)
        return false;
    if (c < 128)
        return (c | 0x20) >= 'a' && (c | 0x20) <= 'z';
    if (!id_start.count)
        return !unicode_space(c) && c != 0xFEFF;
    return in_ranges(&id_start, c);
}

bool unicode_id_continue(uint32_t c)
{
    if (c > 0x10FFFF)
        return false;
    if (c < 128)
        return ((c | 0x20) >= 'a' && (c | 0x20) <= 'z') || (c >= '0' && c <= '9') || c == '_';
    if (!id_continue.count)
        return !unicode_space(c) && c != 0xFEFF;
    return in_ranges(&id_continue, c);
}

bool unicode_space(uint32_t c)
{
    return c < 0x10000 && js_white_space((uint16_t)c);
}

static uint32_t map_case(const table_t *t, uint32_t c, uint32_t *out, bool to_upper)
{
    if (t->count)
    {
        const uint32_t *r = find_record(t, 4, c);
        if (!r)
        {
            out[0] = c;
            return 1;
        }
        uint32_t n = 0;
        for (uint32_t i = 1; i < 4 && r[i]; ++i)
            out[n++] = r[i];
        return n;
    }
    /* Latin-1 */
    if (to_upper)
    {
        if ((c >= 'a' && c <= 'z') || (c >= 0xE0 && c <= 0xFE && c != 0xF7))
            c -= 32;
        else if (c == 0xB5)
            c = 0x39C;
        else if (c == 0xFF)
            c = 0x178;
        else if (c == 0xDF)
        {
            out[0] = 'S';
            out[1] = 'S';
            return 2;
        }
    }
    else if ((c >= 'A' && c <= 'Z') || (c >= 0xC0 && c <= 0xDE && c != 0xD7))
        c += 32;
    out[0] = c;
    return 1;
}

uint32_t unicode_upper(uint32_t c, uint32_t *out)
{
    if (c < 128)
    {
        out[0] = c >= 'a' && c <= 'z' ? c - 32 : c;
        return 1;
    }
    return map_case(&upper, c, out, true);
}

uint32_t unicode_lower(uint32_t c, uint32_t *out)
{
    if (c < 128)
    {
        out[0] = c >= 'A' && c <= 'Z' ? c + 32 : c;
        return 1;
    }
    return map_case(&lower, c, out, false);
}

/* Simple case folding, for regular expressions with u and i */
uint32_t unicode_fold(uint32_t c)
{
    if (c < 128)
        return c >= 'A' && c <= 'Z' ? c + 32 : c;
    if (fold.count)
    {
        const uint32_t *r = find_record(&fold, 2, c);
        return r ? r[1] : c;
    }
    uint32_t out[3];
    return unicode_lower(c, out) == 1 ? out[0] : c;
}

/* A property of \p{...} by its name, such as "Lu", "gc=Lu" or "Script=Greek"; -1 when
   unknown */
int unicode_property_find(const char *name, uint32_t length)
{
    for (uint32_t i = 0; i < property_count; ++i)
    {
        const char *names = properties[i].names;
        uint32_t n = properties[i].names_length, start = 0;
        for (uint32_t k = 0; k <= n; ++k)
        {
            if (k < n && names[k] != '|' && names[k] != '\0')
                continue;
            if (k - start == length)
            {
                uint32_t j = 0;
                while (j < length && names[start + j] == name[j])
                    ++j;
                if (j == length)
                    return (int)i;
            }
            start = k + 1;
            if (k < n && names[k] == '\0')
                break;
        }
    }
    return -1;
}

bool unicode_property(uint32_t c, int property)
{
    if (property < 0 || (uint32_t)property >= property_count)
        return false;
    return in_ranges(&properties[property].ranges, c);
}

/* The ranges of a property, for classes of regular expressions */
uint32_t unicode_property_ranges(int property, const uint32_t **ranges)
{
    if (property < 0 || (uint32_t)property >= property_count)
        return 0;
    *ranges = properties[property].ranges.data;
    return properties[property].ranges.count;
}
