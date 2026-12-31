#include "browser/engine.h"
#include "lib/heap.h"

/* Page memory comes in chunks from the heap; big blocks get chunks of their own. There are three
   parts: the document, the view made from it, which goes at each new layout, and the rules of
   the style sheets, which go when the sheets or the window change. Atoms belong to
   the document, so a new page starts with an empty table. */

#define CHUNK_SIZE 0x80000u
#define BIG_BLOCK 0x10000u
#define ATOM_SLOTS 65536u

typedef struct chunk
{
    struct chunk *next;
    uint32_t used;
    uint32_t size;
    uint64_t data[];
} chunk_t;

typedef struct atom_entry
{
    struct atom_entry *next;
    uint32_t hash;
    uint16_t length;
    uint8_t tag;
    char text[];
} atom_entry_t;

static chunk_t *chunks[3];
static chunk_t *big[3];
static uint32_t totals[3];
static unsigned part;
static bool full;
static atom_entry_t **atoms;

static const char *const tag_names[TAG_COUNT] = {
    "",        "a",        "address",    "applet",   "area",       "article",  "aside",  "audio",
    "b",       "base",     "blockquote", "body",     "br",         "button",   "canvas", "caption",
    "center",  "col",      "colgroup",   "dd",       "details",    "dialog",   "dir",    "div",
    "dl",      "dt",       "embed",      "fieldset", "figcaption", "figure",   "footer", "form",
    "h1",      "h2",       "h3",         "h4",       "h5",         "h6",       "head",   "header",
    "hgroup",  "hr",       "html",       "iframe",   "img",        "input",    "li",     "link",
    "listing", "main",     "marquee",    "math",     "menu",       "meta",     "nav",    "nobr",
    "noembed", "noframes", "noscript",   "object",   "ol",         "optgroup", "option", "p",
    "param",   "picture",  "plaintext",  "pre",      "rp",         "rt",       "script", "search",
    "section", "select",   "slot",       "source",     "style",    "summary",    "svg",      "table",  "tbody",
    "td",      "template", "textarea",   "tfoot",    "th",         "thead",    "title",  "tr",
    "track",   "ul",       "video",      "wbr",      "xmp"};

void *page_alloc(uint32_t size)
{
    if (size > 0x10000000u)
    {
        full = true;
        return 0;
    }
    size = (size + 7u) & ~7u;
    if (size >= BIG_BLOCK)
    {
        chunk_t *block = heap_alloc(sizeof(chunk_t) + size);
        if (!block)
        {
            full = true;
            return 0;
        }
        block->next = big[part];
        big[part] = block;
        totals[part] += size;
        return memset(block->data, 0, size);
    }
    chunk_t *current = chunks[part];
    if (!current || current->used + size > current->size)
    {
        current = heap_alloc(sizeof(chunk_t) + CHUNK_SIZE);
        if (!current)
        {
            full = true;
            return 0;
        }
        current->next = chunks[part];
        current->used = 0;
        current->size = CHUNK_SIZE;
        chunks[part] = current;
    }
    uint8_t *block = (uint8_t *)current->data + current->used;
    current->used += size;
    totals[part] += size;
    return memset(block, 0, size);
}

char *page_text(const char *text, uint32_t length)
{
    char *copy = page_alloc(length + 1);
    if (copy)
        memcpy(copy, text, length);
    return copy;
}

static void free_part(unsigned which)
{
    for (chunk_t **list = &chunks[which]; list; list = list == &chunks[which] ? &big[which] : 0)
        while (*list)
        {
            chunk_t *next = (*list)->next;
            heap_free(*list);
            *list = next;
        }
    totals[which] = 0;
}

void page_reset(void)
{
    free_part(0);
    free_part(1);
    free_part(2);
    full = false;
    atoms = 0;
    part = 0;
}

void page_reset_view(void)
{
    free_part(1);
    full = false;
}

void page_view(bool view)
{
    part = view ? 1 : 0;
}

void page_sheets(void)
{
    part = 2;
}

void page_reset_sheets(void)
{
    free_part(2);
}

bool page_sheets_kept(void)
{
    return chunks[2] || big[2];
}

uint32_t page_bytes(void)
{
    return totals[0] + totals[1] + totals[2];
}

bool page_full(void)
{
    return full;
}

static uint8_t find_tag(const char *text, uint32_t length)
{
    unsigned low = 1, high = TAG_COUNT;
    while (low < high)
    {
        unsigned middle = (low + high) / 2;
        const char *name = tag_names[middle];
        uint32_t i = 0;
        while (i < length && name[i] && name[i] == text[i])
            ++i;
        int order = i == length ? (name[i] ? -1 : 0)
                    : !name[i]  ? 1
                                : (uint8_t)text[i] - (uint8_t)name[i];
        if (!order)
            return (uint8_t)middle;
        if (order < 0)
            high = middle;
        else
            low = middle + 1;
    }
    return TAG_OTHER;
}

static const char *intern_document(const char *text, uint32_t length, bool lower)
{
    if (!atoms)
    {
        atoms = page_alloc(ATOM_SLOTS * sizeof(atom_entry_t *));
        if (!atoms)
            return "";
    }
    if (length > 0xFFFF)
        length = 0xFFFF;
    uint32_t hash = 2166136261u;
    for (uint32_t i = 0; i < length; ++i)
        hash = (hash ^ (uint8_t)(lower ? ascii_lower(text[i]) : text[i])) * 16777619u;
    for (atom_entry_t *entry = atoms[hash & (ATOM_SLOTS - 1)]; entry; entry = entry->next)
    {
        if (entry->hash != hash || entry->length != length)
            continue;
        uint32_t i = 0;
        while (i < length && entry->text[i] == (lower ? ascii_lower(text[i]) : text[i]))
            ++i;
        if (i == length)
            return entry->text;
    }
    atom_entry_t *entry = page_alloc(sizeof(atom_entry_t) + length + 1);
    if (!entry)
        return "";
    for (uint32_t i = 0; i < length; ++i)
        entry->text[i] = lower ? ascii_lower(text[i]) : text[i];
    entry->hash = hash;
    entry->length = (uint16_t)length;
    entry->tag = find_tag(entry->text, length);
    entry->next = atoms[hash & (ATOM_SLOTS - 1)];
    atoms[hash & (ATOM_SLOTS - 1)] = entry;
    return entry->text;
}

/* Atoms stay with the document while the view comes and goes. */
static const char *intern(const char *text, uint32_t length, bool lower)
{
    unsigned saved = part;
    part = 0;
    const char *result = intern_document(text, length, lower);
    part = saved;
    return result;
}

const char *atom(const char *text, uint32_t length)
{
    return intern(text, length, false);
}

const char *atom_lower(const char *text, uint32_t length)
{
    return intern(text, length, true);
}

uint8_t atom_tag(const char *word)
{
    if (!word || !*word)
        return TAG_OTHER;
    return ((const atom_entry_t *)(word - offsetof(atom_entry_t, text)))->tag;
}

uint32_t text_size(const char *text)
{
    uint32_t length = 0;
    while (text[length])
        ++length;
    return length;
}

bool same_nocase(const char *a, uint32_t length, const char *word)
{
    for (uint32_t i = 0; i < length; ++i)
        if (!word[i] || ascii_lower(a[i]) != word[i])
            return false;
    return !word[length];
}

uint32_t utf8_next(const char **text, const char *end)
{
    const uint8_t *p = (const uint8_t *)*text;
    uint32_t c = *p++;
    if (c >= 0x80)
    {
        unsigned extra = c >= 0xF0 && c < 0xF5 ? 3 : c >= 0xE0 ? 2 : c >= 0xC2 && c < 0xE0 ? 1 : 0;
        if (!extra)
            c = 0xFFFD;
        else
        {
            c &= 0x3Fu >> extra;
            for (unsigned i = 0; i < extra; ++i, ++p)
            {
                if ((const char *)p >= end || (*p & 0xC0) != 0x80)
                {
                    c = 0xFFFD;
                    break;
                }
                c = c << 6 | (*p & 0x3Fu);
            }
        }
    }
    *text = (const char *)p;
    return c;
}

unsigned utf8_put(char *target, uint32_t c)
{
    if (c < 0x80)
    {
        target[0] = (char)c;
        return 1;
    }
    if (c < 0x800)
    {
        target[0] = (char)(0xC0 | c >> 6);
        target[1] = (char)(0x80 | (c & 0x3F));
        return 2;
    }
    if (c < 0x10000)
    {
        target[0] = (char)(0xE0 | c >> 12);
        target[1] = (char)(0x80 | (c >> 6 & 0x3F));
        target[2] = (char)(0x80 | (c & 0x3F));
        return 3;
    }
    if (c > 0x10FFFF)
        return utf8_put(target, 0xFFFD);
    target[0] = (char)(0xF0 | c >> 18);
    target[1] = (char)(0x80 | (c >> 12 & 0x3F));
    target[2] = (char)(0x80 | (c >> 6 & 0x3F));
    target[3] = (char)(0x80 | (c & 0x3F));
    return 4;
}

bool parse_thousandths(const char **text, const char *end, int32_t *value)
{
    const char *p = *text;
    bool negative = false;
    if (p < end && (*p == '-' || *p == '+'))
        negative = *p++ == '-';
    int32_t whole = 0, part = 0, scale = 100;
    bool digits = false;
    while (p < end && *p >= '0' && *p <= '9')
    {
        if (whole < 200000) /* the result is whole * 1000 in an int32: larger stops at 1999999 */
            whole = whole * 10 + (*p - '0');
        digits = true;
        ++p;
    }
    if (p + 1 < end && *p == '.' && p[1] >= '0' && p[1] <= '9')
        for (++p; p < end && *p >= '0' && *p <= '9'; ++p, scale /= 10)
        {
            part += (*p - '0') * scale;
            digits = true;
        }
    if (!digits)
        return false;
    int32_t result = whole * 1000 + part;
    if (p + 1 < end && (*p == 'e' || *p == 'E') &&
        ((p[1] >= '0' && p[1] <= '9') ||
         ((p[1] == '-' || p[1] == '+') && p + 2 < end && p[2] >= '0' && p[2] <= '9')))
    {
        ++p;
        bool down = *p == '-';
        if (*p == '-' || *p == '+')
            ++p;
        int32_t exponent = 0;
        while (p < end && *p >= '0' && *p <= '9')
        {
            if (exponent < 100) /* past 10^-9 or 10^9 the result is 0 or stays as large */
                exponent = exponent * 10 + (*p - '0');
            ++p;
        }
        for (; exponent > 0 && result; --exponent)
            result = down ? result / 10 : result < 100000000 ? result * 10 : result;
    }
    *value = negative ? -result : result;
    *text = p;
    return true;
}
