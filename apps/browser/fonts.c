#include "browser/engine.h"
#include "lib/heap.h"
#include "lib/inflate.h"

/* Fonts of the page: four families (serif, sans, mono and the system font) with bold and italic faces, read when first used. A
   character that a face lacks comes from the sans face, then from CJK.TTF (Chinese, Japanese
   and Korean), which is read only when the first such character comes. The advances of printable ASCII are
   kept for the last sizes used, as text is measured many times. */

#define ADVANCE_SETS 16u

static font_reader_t read_font;

static const char *const files[4][4] = {
    {"SERIF.TTF", "SERIFB.TTF", "SERIFI.TTF", "SERIFBI.TTF"},
    {"SANS.TTF", "SANSB.TTF", "SANSI.TTF", "SANSBI.TTF"},
    {"MONO.TTF", "MONOB.TTF", "MONO.TTF", "MONOB.TTF"},
    {"UI.TTF", "UIB.TTF", "UII.TTF", "UIBI.TTF"},
};

static struct
{
    tt_font_t *font;
    bool tried;
} faces[4][4];

static struct
{
    tt_font_t *font;
    bool tried;
} cjk;

static tt_font_t *cjk_face(void)
{
    if (!cjk.tried)
    {
        cjk.tried = true;
        uint32_t size = 0;
        uint8_t *data = read_font ? read_font("CJK.TTF", &size) : 0;
        cjk.font = data ? tt_open(data, size) : 0;
    }
    return cjk.font;
}

static struct
{
    const tt_font_t *font;
    int32_t size;
    int32_t advance[95];
} advances[ADVANCE_SETS];
static unsigned next_set;

void fonts_begin(font_reader_t reader)
{
    read_font = reader;
}

static tt_font_t *face(unsigned family, unsigned variant)
{
    if (!faces[family][variant].tried)
    {
        faces[family][variant].tried = true;
        uint32_t size = 0;
        uint8_t *data = read_font ? read_font(files[family][variant], &size) : 0;
        faces[family][variant].font = data ? tt_open(data, size) : 0;
    }
    return faces[family][variant].font;
}

/* Web fonts: the files of @font-face rules, read when text first takes them, and kept by
   address for the pages after. Until a file comes the text has the built-in face, as with
   font-display: swap. WOFF files are unpacked; WOFF2 and CFF outlines are not read, so the
   rules pick other files of the same face. */

#define WEB_FONT_LIMIT 24u
#define WEB_FONT_BYTES (12u << 20) /* unpacked files of all web fonts */
#define WEB_FILE_LIMIT (4u << 20)
#define WEB_URL_CAPACITY 1024u
#define CHOICE_FAMILIES 64u

enum
{
    WEB_WANTED,
    WEB_LOADING,
    WEB_READY,
    WEB_FAILED
};

typedef struct
{
    char *url;
    uint8_t state;
    uint8_t *data;
    uint32_t size;
    tt_font_t *font;
} web_font_t;

static web_font_t web_fonts[WEB_FONT_LIMIT];
static unsigned web_font_count;
static uint32_t web_font_bytes;
static font_resolver_t resolve_font;
/* The web font for a family, weight in hundreds and italic: an index, -1 for none, -2 not
   chosen yet */
static int16_t choices[CHOICE_FAMILIES][10][2];
static uint32_t choices_generation = UINT32_MAX;
static bool any_wanted;

void fonts_set_resolver(font_resolver_t resolver)
{
    resolve_font = resolver;
}

static void forget_choices(void)
{
    for (unsigned f = 0; f < CHOICE_FAMILIES; ++f)
        for (unsigned w = 0; w < 10; ++w)
            choices[f][w][0] = choices[f][w][1] = -2;
}

static bool same_text(const char *a, const char *b)
{
    while (*a && *a == *b)
        ++a, ++b;
    return *a == *b;
}

static int web_font_index(const char *url, bool add)
{
    for (unsigned i = 0; i < web_font_count; ++i)
        if (same_text(web_fonts[i].url, url))
            return (int)i;
    if (!add || web_font_count == WEB_FONT_LIMIT || web_font_bytes >= WEB_FONT_BYTES)
        return -1;
    uint32_t length = text_size(url);
    char *copy = heap_alloc(length + 1);
    if (!copy)
        return -1;
    memcpy(copy, url, length + 1);
    web_fonts[web_font_count] = (web_font_t){.url = copy, .state = WEB_WANTED};
    any_wanted = true;
    return (int)web_font_count++;
}

/* The face of the family that matches best: the same style first, then the nearest weight */
static int choose_web_font(unsigned family, unsigned weight, bool italic)
{
    unsigned count;
    const css_font_face_t *faces = css_font_faces(&count);
    int best = -1;
    unsigned best_score = UINT32_MAX;
    static char url[WEB_URL_CAPACITY];
    for (unsigned i = 0; i < count; ++i)
    {
        const css_font_face_t *face = &faces[i];
        if (face->family != family || !face->latin)
            continue;
        unsigned distance = weight < face->weight_low    ? face->weight_low - weight
                            : weight > face->weight_high ? weight - face->weight_high
                                                         : 0;
        /* Bold text takes a heavier face before a lighter one, other text the reverse */
        if ((weight > 500 && face->weight_high < weight) || (weight < 400 && face->weight_low > weight))
            distance += 1000;
        unsigned score = distance + (face->italic != italic ? 5000u : 0u);
        if (score >= best_score || !resolve_font ||
            !resolve_font(face->base, face->url, url, sizeof(url)))
            continue;
        int index = web_font_index(url, false);
        if (index >= 0 && web_fonts[index].state == WEB_FAILED)
            continue;
        if (index < 0)
            index = web_font_index(url, true);
        if (index < 0)
            continue;
        best = index;
        best_score = score;
    }
    return best;
}

static tt_font_t *web_font(const style_t *style)
{
    uint32_t generation = css_font_generation();
    if (generation != choices_generation)
    {
        choices_generation = generation;
        forget_choices();
    }
    unsigned family = style->web_family;
    if (!family || family > CHOICE_FAMILIES)
        return 0;
    unsigned weight = style->font_weight < 100 ? 100 : style->font_weight > 900 ? 900 : style->font_weight;
    int16_t *choice = &choices[family - 1][weight / 100][style->italic ? 1 : 0];
    if (*choice == -2)
        *choice = (int16_t)choose_web_font(family, weight, style->italic);
    return *choice >= 0 && web_fonts[*choice].state == WEB_READY ? web_fonts[*choice].font : 0;
}

bool fonts_waiting(void)
{
    return any_wanted;
}

const char *fonts_wanted(void)
{
    if (!any_wanted)
        return 0;
    for (unsigned i = 0; i < web_font_count; ++i)
        if (web_fonts[i].state == WEB_WANTED)
        {
            web_fonts[i].state = WEB_LOADING;
            return web_fonts[i].url;
        }
    any_wanted = false;
    return 0;
}

static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

/* A WOFF file as the TrueType file it holds, in new memory */
static uint8_t *woff_unpack(const uint8_t *data, uint32_t size, uint32_t *out_size)
{
    if (size < 44)
        return 0;
    uint32_t tables = (uint32_t)data[12] << 8 | data[13];
    if (!tables || tables > 256 || 44u + tables * 20u > size)
        return 0;
    uint32_t total = 12u + tables * 16u;
    for (uint32_t i = 0; i < tables; ++i)
    {
        const uint8_t *entry = data + 44 + i * 20;
        uint32_t offset = be32(entry + 4), packed = be32(entry + 8), length = be32(entry + 12);
        if (offset > size || packed > size - offset || length > WEB_FILE_LIMIT || packed > length)
            return 0;
        total += (length + 3u) & ~3u;
        if (total > WEB_FILE_LIMIT)
            return 0;
    }
    uint8_t *out = heap_alloc(total);
    if (!out)
        return 0;
    memset(out, 0, total);
    put32(out, be32(data + 4));
    out[4] = (uint8_t)(tables >> 8);
    out[5] = (uint8_t)tables;
    uint32_t power = 1, log = 0;
    while (power * 2 <= tables)
        power *= 2, ++log;
    out[6] = (uint8_t)((power * 16) >> 8);
    out[7] = (uint8_t)(power * 16);
    out[9] = (uint8_t)log;
    out[10] = (uint8_t)((tables * 16 - power * 16) >> 8);
    out[11] = (uint8_t)(tables * 16 - power * 16);
    uint32_t at = 12u + tables * 16u;
    for (uint32_t i = 0; i < tables; ++i)
    {
        const uint8_t *entry = data + 44 + i * 20;
        uint32_t offset = be32(entry + 4), packed = be32(entry + 8), length = be32(entry + 12);
        uint8_t *record = out + 12 + i * 16;
        memcpy(record, entry, 4);
        put32(record + 4, be32(entry + 16));
        put32(record + 8, at);
        put32(record + 12, length);
        if (packed == length)
            memcpy(out + at, data + offset, length);
        else if (zlib_unpack(data + offset, packed, out + at, length) != (int32_t)length)
        {
            heap_free(out);
            return 0;
        }
        at += (length + 3u) & ~3u;
    }
    *out_size = total;
    return out;
}

/* The file of a web font came, or not (data 0); true when text may now look different */
bool fonts_take(const char *url, const uint8_t *data, uint32_t size)
{
    int index = web_font_index(url, false);
    if (index < 0 || web_fonts[index].state != WEB_LOADING)
        return false;
    web_font_t *web = &web_fonts[index];
    web->state = WEB_FAILED;
    uint8_t *file = 0;
    uint32_t file_size = 0;
    if (data && size >= 12 && size <= WEB_FILE_LIMIT)
    {
        uint32_t tag = be32(data);
        if (tag == 0x774F4646u) /* wOFF */
        {
            if (be32(data + 4) == 0x00010000u || be32(data + 4) == 0x74727565u)
                file = woff_unpack(data, size, &file_size);
        }
        else if (tag == 0x00010000u || tag == 0x74727565u) /* TrueType */
        {
            file = heap_alloc(size);
            if (file)
            {
                memcpy(file, data, size);
                file_size = size;
            }
        }
    }
    if (file)
    {
        web->font = tt_open(file, file_size);
        if (web->font)
        {
            web->data = file;
            web->size = file_size;
            web->state = WEB_READY;
            web_font_bytes += file_size;
        }
        else
            heap_free(file);
    }
    /* A face that failed gives its place to the next best one */
    forget_choices();
    return true;
}

tt_font_t *font_of(const style_t *style)
{
    if (style->web_family)
    {
        tt_font_t *web = web_font(style);
        if (web)
            return web;
    }
    unsigned family = style->font_family <= FAMILY_UI ? style->font_family : FAMILY_SANS;
    unsigned variant = (style->font_weight >= 600 ? 1u : 0u) | (style->italic ? 2u : 0u);
    tt_font_t *font = face(family, variant);
    if (!font)
        font = face(family, variant & 1u);
    if (!font)
        font = face(family, 0);
    if (!font)
        font = face(FAMILY_SANS, variant);
    if (!font)
        font = face(FAMILY_SANS, 0);
    return font;
}

uint32_t font_glyph(tt_font_t *font, uint32_t character, tt_font_t **used)
{
    *used = font;
    if (!font)
        return 0;
    uint32_t glyph = tt_glyph(font, character);
    if (!glyph)
    {
        tt_font_t *other = face(FAMILY_SANS, 0);
        uint32_t found = other && other != font ? tt_glyph(other, character) : 0;
        if (found)
        {
            *used = other;
            return found;
        }
        /* Not for ASCII or Latin, which the sans face has, or controls */
        if (character >= 0x2E80)
        {
            other = cjk_face();
            found = other ? tt_glyph(other, character) : 0;
            if (found)
            {
                *used = other;
                return found;
            }
        }
    }
    return glyph;
}

bool font_invisible(uint32_t character)
{
    return character < 0x20 || character == 0xAD || (character >= 0x200B && character <= 0x200F) ||
           (character >= 0x202A && character <= 0x202E) ||
           (character >= 0x2060 && character <= 0x2064) || character == 0xFEFF ||
           (character >= 0xFE00 && character <= 0xFE0F);
}

static const int32_t *ascii_advances(tt_font_t *font, int32_t size)
{
    for (unsigned i = 0; i < ADVANCE_SETS; ++i)
        if (advances[i].font == font && advances[i].size == size)
            return advances[i].advance;
    unsigned slot = next_set++ % ADVANCE_SETS;
    advances[slot].font = font;
    advances[slot].size = size;
    for (uint32_t c = 0x20; c < 0x7F; ++c)
    {
        tt_font_t *used;
        uint32_t glyph = font_glyph(font, c, &used);
        advances[slot].advance[c - 0x20] = tt_advance(used, glyph, size);
    }
    return advances[slot].advance;
}

int32_t font_advance(tt_font_t *font, int32_t size, uint32_t character)
{
    if (!font || font_invisible(character))
        return 0;
    if (character == 0xA0)
        character = ' ';
    if (character >= 0x20 && character < 0x7F)
        return ascii_advances(font, size)[character - 0x20];
    tt_font_t *used;
    uint32_t glyph = font_glyph(font, character, &used);
    return tt_advance(used, glyph, size);
}

/* Emoji: /GUI/Fonts/EMOJI.DAT (tools/make_emoji.py) holds pictures of Noto Color Emoji at
   half their size, for single characters and sequences. A character the sans face has (a digit,
   ©) is an emoji only with U+FE0F or in a sequence. The file is read when the first emoji comes;
   pictures are scaled for each size and kept for the last ones used. */

#define EMOJI_LONGEST 16u
#define EMOJI_KEPT 48u

static struct
{
    const uint8_t *data;
    uint32_t size, count, strike, pictures;
    uint32_t *entries; /* offsets of the entries, in the order of their code points */
    bool tried;
} emoji;

static struct
{
    uint32_t emoji;
    int32_t size;
    emoji_picture_t picture;
} emoji_kept[EMOJI_KEPT];
static unsigned emoji_next_kept;

static uint32_t read32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static int32_t read16(const uint8_t *p)
{
    return (int16_t)(uint16_t)(p[0] | p[1] << 8);
}

static bool emoji_ready(void)
{
    if (emoji.tried)
        return emoji.entries != 0;
    emoji.tried = true;
    uint32_t size = 0;
    const uint8_t *data = read_font ? read_font("EMOJI.DAT", &size) : 0;
    if (!data || size < 16 || read32(data) != 0x314A4D45u) /* "EMJ1" */
        return false;
    uint32_t count = read32(data + 4), pictures = read32(data + 12);
    uint32_t *entries = heap_alloc(count * 4u + 4u);
    if (!entries || pictures > size)
        return false;
    uint32_t at = 16;
    for (uint32_t i = 0; i < count; ++i)
    {
        if (at + 16 > pictures || at + 16 + data[at] * 4u > pictures)
        {
            heap_free(entries);
            return false;
        }
        entries[i] = at;
        at += 16 + data[at] * 4u;
    }
    emoji.data = data;
    emoji.size = size;
    emoji.count = count;
    emoji.strike = read32(data + 8) ? read32(data + 8) : 109;
    emoji.pictures = pictures;
    emoji.entries = entries;
    return true;
}

/* Where emoji are in Unicode: the characters that may start one */
static bool emoji_start(uint32_t c)
{
    return c == '#' || c == '*' || (c >= '0' && c <= '9') || c == 0xA9 || c == 0xAE ||
           (c >= 0x203C && c <= 0x3299) || (c >= 0x1F000 && c <= 0x1FAFF) ||
           (c >= 0xE0000 && c <= 0xE007F);
}

/* Characters that join an emoji to what is before it */
static bool emoji_joins(uint32_t c)
{
    return c == 0xFE0F || c == 0x20E3 || c == 0x200D || (c >= 0x1F3FB && c <= 0x1F3FF) ||
           (c >= 0x1F1E6 && c <= 0x1F1FF) || (c >= 0xE0020 && c <= 0xE007F);
}

uint32_t font_next(const char **text, const char *end, uint32_t *found)
{
    const char *p = *text;
    uint32_t c = utf8_next(&p, end);
    *found = 0;
    if (!emoji_start(c))
    {
        *text = p;
        return c;
    }
    /* The characters from here, without U+FE0F, and where each ends */
    uint32_t seq[EMOJI_LONGEST];
    const char *after[EMOJI_LONGEST];
    unsigned n = 0;
    bool selected = false;
    seq[n] = c;
    after[n++] = p;
    for (const char *q = p; q < end && n < EMOJI_LONGEST;)
    {
        uint32_t d = utf8_next(&q, end);
        if (d == 0xFE0F)
        {
            after[n - 1] = q;
            selected = selected || n == 1;
            continue;
        }
        if (d == 0xFE0E && n == 1)
            break;
        if (!emoji_joins(d) && !(n > 1 && seq[n - 1] == 0x200D))
            break;
        seq[n] = d;
        after[n++] = q;
    }
    tt_font_t *sans = face(FAMILY_SANS, 0);
    if (n == 1 && !selected && sans && tt_glyph(sans, c))
    {
        *text = p;
        return c;
    }
    if (!emoji_ready())
    {
        *text = p;
        return c;
    }
    /* The first entry that starts with c */
    uint32_t low = 0, high = emoji.count;
    while (low < high)
    {
        uint32_t middle = (low + high) / 2;
        if (read32(emoji.data + emoji.entries[middle] + 16) < c)
            low = middle + 1;
        else
            high = middle;
    }
    unsigned best = 0;
    uint32_t chosen = 0;
    for (uint32_t i = low; i < emoji.count; ++i)
    {
        const uint8_t *entry = emoji.data + emoji.entries[i];
        unsigned length = entry[0];
        if (read32(entry + 16) != c)
            break;
        if (length > n || length <= best)
            continue;
        unsigned k = 1;
        while (k < length && read32(entry + 16 + 4 * k) == seq[k])
            ++k;
        if (k == length)
        {
            best = length;
            chosen = i + 1;
        }
    }
    if (!chosen || (best == 1 && !selected && sans && tt_glyph(sans, c)))
    {
        *text = p;
        return c;
    }
    *text = after[best - 1];
    *found = chosen;
    return c;
}

int32_t emoji_advance(uint32_t found, int32_t size)
{
    const uint8_t *entry = emoji.data + emoji.entries[found - 1];
    return read16(entry + 6) * size / (int32_t)emoji.strike;
}

const emoji_picture_t *emoji_render(uint32_t found, int32_t size)
{
    for (unsigned i = 0; i < EMOJI_KEPT; ++i)
        if (emoji_kept[i].emoji == found && emoji_kept[i].size == size)
            return emoji_kept[i].picture.pixels ? &emoji_kept[i].picture : 0;
    const uint8_t *entry = emoji.data + emoji.entries[found - 1];
    uint32_t offset = read32(entry + 8), length = read32(entry + 12);
    if (offset > emoji.size - emoji.pictures || length > emoji.size - emoji.pictures - offset)
        return 0;
    picture_t source, scaled = {0, 0, 0};
    if (picture_decode(emoji.data + emoji.pictures + offset, length, 1u << 16, &source) != 0)
        return 0;
    /* The pictures are at half the size of the strike */
    int32_t strike64 = (int32_t)emoji.strike * 64;
    uint32_t width = (uint32_t)((int32_t)source.width * 2 * size / strike64);
    uint32_t height = (uint32_t)((int32_t)source.height * 2 * size / strike64);
    if (width && height && width <= 512 && height <= 512)
        picture_scale(&source, width, height, &scaled);
    picture_free(&source);
    unsigned slot = emoji_next_kept++ % EMOJI_KEPT;
    heap_free(emoji_kept[slot].picture.pixels);
    emoji_kept[slot].emoji = found;
    emoji_kept[slot].size = size;
    emoji_kept[slot].picture.pixels = scaled.pixels;
    emoji_kept[slot].picture.width = (int32_t)scaled.width;
    emoji_kept[slot].picture.height = (int32_t)scaled.height;
    emoji_kept[slot].picture.left = read16(entry + 2) * size / strike64;
    emoji_kept[slot].picture.top = -(read16(entry + 4) * size / strike64);
    return scaled.pixels ? &emoji_kept[slot].picture : 0;
}

int32_t text_advance(const style_t *style, const char *text, uint32_t length)
{
    tt_font_t *font = font_of(style);
    if (!font)
        return (int32_t)length * style->font_size / 2;
    const int32_t *ascii = ascii_advances(font, style->font_size);
    const char *p = text, *end = text + length;
    int32_t width = 0;
    while (p < end)
    {
        uint8_t byte = (uint8_t)*p;
        if (byte >= 0x20 && byte < 0x7F && !(p + 1 < end && (uint8_t)p[1] >= 0x80))
        {
            width += ascii[byte - 0x20] + style->letter_spacing;
            ++p;
            continue;
        }
        uint32_t found;
        uint32_t character = font_next(&p, end, &found);
        if (found)
            width += emoji_advance(found, style->font_size) + style->letter_spacing;
        else if (!font_invisible(character))
            width += font_advance(font, style->font_size, character) + style->letter_spacing;
    }
    return width;
}

void font_metrics(const style_t *style, int32_t *ascent, int32_t *descent)
{
    tt_font_t *font = font_of(style);
    int32_t gap;
    if (!font)
    {
        *ascent = style->font_size * 4 / 5;
        *descent = style->font_size / 5;
        return;
    }
    tt_metrics(font, style->font_size, ascent, descent, &gap);
}

int32_t line_height_of(const style_t *style)
{
    switch (style->line_height_kind)
    {
    case 1:
    {
        int32_t number = style->line_height < 20000 ? style->line_height : 20000;
        return (style->font_size * number / 1000 + 32) >> 6;
    }
    case 2:
        return style->line_height;
    default:
    {
        tt_font_t *font = font_of(style);
        int32_t ascent, descent, gap;
        if (!font)
            return (style->font_size * 6 / 5 + 32) >> 6;
        tt_metrics(font, style->font_size, &ascent, &descent, &gap);
        return (ascent + descent + gap + 32) >> 6;
    }
    }
}
