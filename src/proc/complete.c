#include "complete.h"

/* Tab completion of the last word of a line (complete.h). No library: the kernel has none. */

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
}

static uint32_t length_of(const char *text)
{
    uint32_t n = 0;
    while (text[n])
        ++n;
    return n;
}

/* Appends text to buffer[*at] within capacity; false when it does not fit. */
static bool put(char *buffer, uint32_t capacity, uint32_t *at, const char *text, uint32_t count)
{
    if (*at + count + 1 > capacity)
        return false;
    for (uint32_t i = 0; i < count; ++i)
        buffer[(*at)++] = text[i];
    buffer[*at] = '\0';
    return true;
}

/* The folder `typed` (ends with '/', or empty) names, from cwd, without "." and ".." */
static bool resolve(char *out, uint32_t capacity, const char *cwd, const char *typed, uint32_t typed_length)
{
    char joined[COMPLETE_WORD + 256];
    uint32_t at = 0;
    joined[0] = '\0';
    if (!typed_length || typed[0] != '/')
    {
        if (!put(joined, sizeof(joined), &at, cwd ? cwd : "/", cwd ? length_of(cwd) : 1) ||
            !put(joined, sizeof(joined), &at, "/", 1))
            return false;
    }
    if (!put(joined, sizeof(joined), &at, typed, typed_length))
        return false;
    /* one part after another; ".." takes the last one back */
    uint32_t used = 0;
    out[0] = '\0';
    for (uint32_t i = 0; i < at;)
    {
        while (i < at && joined[i] == '/')
            ++i;
        uint32_t from = i;
        while (i < at && joined[i] != '/')
            ++i;
        uint32_t part = i - from;
        if (!part || (part == 1 && joined[from] == '.'))
            continue;
        if (part == 2 && joined[from] == '.' && joined[from + 1] == '.')
        {
            while (used && out[used - 1] != '/')
                --used;
            if (used)
                --used;
            out[used] = '\0';
            continue;
        }
        if (!put(out, capacity, &used, "/", 1) || !put(out, capacity, &used, joined + from, part))
            return false;
    }
    if (!used && !put(out, capacity, &used, "/", 1))
        return false;
    return true;
}

/* How many bytes of a and b are the same, ignoring the case of A to Z */
static uint32_t shared(const char *a, const char *b)
{
    uint32_t n = 0;
    while (a[n] && b[n] && lower(a[n]) == lower(b[n]))
        ++n;
    return n;
}

static bool has_space(const char *text, uint32_t count)
{
    for (uint32_t i = 0; i < count; ++i)
        if (text[i] == ' ')
            return true;
    return false;
}

bool line_complete(completion_t *c, const char *line, uint32_t length)
{
    /* the last word: after the last space outside quotes */
    bool quoted = false;
    uint32_t start = 0;
    for (uint32_t i = 0; i < length; ++i)
    {
        if (line[i] == '"')
            quoted = !quoted;
        else if (line[i] == ' ' && !quoted)
            start = i + 1;
    }
    bool command = true;
    for (uint32_t i = 0; i < start; ++i)
        if (line[i] != ' ')
            command = false;
    const char *word = line + start;
    uint32_t word_length = length - start;
    bool opened = word_length && word[0] == '"';
    const char *raw = word + (opened ? 1 : 0);
    uint32_t raw_length = word_length - (opened ? 1 : 0);
    uint32_t slash = 0; /* the folder part: raw[0..slash) */
    for (uint32_t i = 0; i < raw_length; ++i)
        if (raw[i] == '/')
            slash = i + 1;
    if (slash)
        command = false;
    const char *prefix = raw + slash;
    uint32_t prefix_length = raw_length - slash;
    for (uint32_t i = 0; i < prefix_length; ++i)
        if (prefix[i] == '"')
            return false;
    if (command)
    {
        c->folder[0] = '/', c->folder[1] = 'B', c->folder[2] = 'I', c->folder[3] = 'N', c->folder[4] = '\0';
    }
    else if (!resolve(c->folder, sizeof(c->folder), c->cwd, raw, slash))
        return false;

    /* every name that fits: the first is kept, and how much all of them share */
    uint32_t matches = 0, common = 0, shown_at = 0;
    bool folder = false, shown_full = false;
    c->shown[0] = '\0';
    c->match[0] = '\0';
    for (uint32_t skip = 0; skip < COMPLETE_SCAN;)
    {
        uint32_t count = 0;
        if (c->list(c->folder, skip, c->entries, COMPLETE_BATCH, &count) != FAT32_OK || !count)
            break;
        for (uint32_t e = 0; e < count; ++e)
        {
            char name[FS_NAME_CAPACITY];
            uint32_t name_length = 0;
            const fs_entry_t *entry = &c->entries[e];
            while (name_length + 1 < sizeof(name) && entry->name[name_length])
            {
                name[name_length] = entry->name[name_length];
                ++name_length;
            }
            name[name_length] = '\0';
            bool directory = (entry->flags & FS_ENTRY_DIRECTORY) != 0;
            if (command)
            {
                /* LS.BIN is ls */
                if (directory || name_length < 5 || lower(name[name_length - 4]) != '.' ||
                    lower(name[name_length - 3]) != 'b' || lower(name[name_length - 2]) != 'i' ||
                    lower(name[name_length - 1]) != 'n')
                    continue;
                name_length -= 4;
                name[name_length] = '\0';
                for (uint32_t i = 0; i < name_length; ++i)
                    name[i] = lower(name[i]);
            }
            if ((name_length == 1 && name[0] == '.') || (name_length == 2 && name[0] == '.' && name[1] == '.'))
                continue;
            if (name_length < prefix_length)
                continue;
            bool fits = true;
            for (uint32_t i = 0; i < prefix_length && fits; ++i)
                fits = lower(name[i]) == lower(prefix[i]);
            if (!fits)
                continue;
            if (!matches++)
            {
                for (uint32_t i = 0; i <= name_length; ++i)
                    c->match[i] = name[i];
                common = name_length;
                folder = directory;
            }
            else
            {
                uint32_t same = shared(c->match, name);
                if (same < common)
                    common = same;
            }
            /* the list, in case nothing can be added */
            if (!shown_full)
            {
                uint32_t before = shown_at;
                if ((shown_at && !put(c->shown, sizeof(c->shown), &shown_at, "  ", 2)) ||
                    !put(c->shown, sizeof(c->shown), &shown_at, name, name_length) ||
                    (directory && !command && !put(c->shown, sizeof(c->shown), &shown_at, "/", 1)))
                {
                    shown_at = before;
                    c->shown[shown_at] = '\0';
                    (void)put(c->shown, sizeof(c->shown), &shown_at, "  ...", 5);
                    shown_full = true;
                }
            }
        }
        skip += count;
        if (count < COMPLETE_BATCH)
            break;
    }
    if (!matches)
        return false;
    /* never half a UTF-8 character */
    while (common > prefix_length && (c->match[common] & 0xC0) == 0x80)
        --common;

    /* the new word: the quote (also for a name with spaces), the folder part as typed, the name */
    c->start = start;
    uint32_t at = 0;
    c->word[0] = '\0';
    bool quote = opened || has_space(raw, slash) || has_space(c->match, common);
    if (quote && !put(c->word, sizeof(c->word), &at, "\"", 1))
        return false;
    if (!put(c->word, sizeof(c->word), &at, raw, slash))
        return false;
    if (matches == 1)
    {
        if (!put(c->word, sizeof(c->word), &at, c->match, common))
            return false;
        const char *end = folder && !command ? "/" : quote ? "\" " : " ";
        if (!put(c->word, sizeof(c->word), &at, end, length_of(end)))
            return false;
        c->shown[0] = '\0';
        return true;
    }
    if (common > prefix_length)
    {
        /* the shared part; the case of what was typed gives way to the names' */
        if (!put(c->word, sizeof(c->word), &at, c->match, common))
            return false;
        c->shown[0] = '\0';
        return true;
    }
    /* several names and nothing to add: the word stays and they are listed */
    at = 0;
    if (!put(c->word, sizeof(c->word), &at, word, word_length))
        return false;
    return true;
}
