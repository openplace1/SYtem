/* Builds /GUI/FONTS/GLYPHS.DAT for the desktop: the characters of JetBrains Mono drawn in 8x16
   cells (smooth monospaced text of consoles and editors), the characters of Inter and Inter
   SemiBold at 13 pixels with their own widths (the text of the desktop), the emoji of
   EMOJI.DAT (tools/make_emoji.py) in 16x16 pixels and the wide Chinese, Japanese and Korean
   characters of CJK.TTF in 16x16 cells.
   Characters these fonts lack come from the fallback fonts (Noto Sans Mono, Noto Sans and
   Noto Sans Bold), so the desktop shows as many scripts as before.
   It runs on the build machine with the system's own TrueType and PNG code (apps/lib). The
   compositor puts the file into shared memory that every desktop program may read.

   make_glyphs MONO.TTF SANS.TTF SANSB.TTF EMOJI.DAT CJK.TTF GLYPHS.DAT [MONO2.TTF SANS2.TTF SANSB2.TTF]

   GLYPHS.DAT, little endian, every part at a multiple of 4 bytes:
     "GLY4", u32 cells, u32 cell codes offset, u32 cell pictures offset,
     u32 emoji, u32 emoji index offset, u32 emoji pictures offset, u32 size of the file,
     u32 wide cells, u32 wide codes offset, u32 wide pictures offset,
     u32 sans characters, u32 sans codes offset, u32 regular records offset,
     u32 bold records offset, u32 sans pictures offset,
     u32 large characters, u32 large codes offset, u32 records offsets of Noto Sans 2x to 5x,
     u32 records offsets of Noto Sans Mono 2x to 5x, u32 large pictures offset, a zero
   sans codes: u32 code points, ascending; records (12 bytes): u8 advance, s8 left, s8 top
     (from the top of the 16 pixel line), u8 width, u8 height, 3 zero bytes, u32 offset of the
     coverages (width x height, 0 to 255) from the sans pictures; large records alike, from the
     large pictures, in lines 16 x scale pixels high, characters scale times as wide as small
   cell codes: u32 code points, ascending; cell pictures: 128 coverages (8x16, 0 to 255) each
   emoji index: u32 offset of each entry in the order of their code points; an entry is
     u8 length, 3 zero bytes, u32 picture, u32 code points[length] (without U+FE0F)
   emoji pictures: 16x16 0xAARRGGBB pixels each
   wide codes: u32 code points, ascending; wide pictures: 16x16 coverages of 4 bits (0 to 15),
     two pixels a byte, the left one in the low bits: 128 bytes each */

#include "lib/heap.h"
#include "lib/picture.h"
#include "lib/truetype.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CELL_SIZE (13 * 64) /* em of a mono font whose advance is about 8 pixels (0.6 em) */
#define SANS_SIZE (13 * 64) /* em of the desktop's text */
#define SANS_BASELINE 12
#define BIG_SCALES 4 /* large text 2 to 5 times as large */
#define CELL_BASELINE 12    /* the baseline of the VGA font */
#define EMOJI_SIZE 16
#define WIDE_SIZE (15 * 64) /* em of the CJK font in a 16x16 cell */
#define WIDE_BASELINE 13

/* Characters of East Asian width Wide that the desktop draws two cells wide */
static int is_wide(uint32_t c)
{
    return (c >= 0x1100 && c <= 0x115F) || (c >= 0x2E80 && c <= 0x303E) || (c >= 0x3041 && c <= 0x33FF) ||
           (c >= 0x3400 && c <= 0x4DBF) || (c >= 0x4E00 && c <= 0x9FFF) || (c >= 0xA000 && c <= 0xA4CF) ||
           (c >= 0xAC00 && c <= 0xD7A3) || (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFE30 && c <= 0xFE4F) ||
           (c >= 0xFF01 && c <= 0xFF60) || (c >= 0xFFE0 && c <= 0xFFE6);
}

void *heap_alloc(uint32_t size)
{
    return malloc(size ? size : 1);
}

void *heap_resize(void *block, uint32_t size)
{
    return realloc(block, size ? size : 1);
}

void heap_free(void *block)
{
    free(block);
}

static uint8_t *read_file(const char *path, uint32_t *size)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return 0;
    fseek(file, 0, SEEK_END);
    long length = ftell(file);
    fseek(file, 0, SEEK_SET);
    uint8_t *data = malloc((size_t)length);
    if (data && fread(data, 1, (size_t)length, file) != (size_t)length)
    {
        free(data);
        data = 0;
    }
    fclose(file);
    *size = (uint32_t)length;
    return data;
}

static uint32_t read32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

typedef struct
{
    uint8_t *data;
    uint32_t size, used;
} buffer_t;

static void put(buffer_t *b, const void *bytes, uint32_t size)
{
    if (b->used + size > b->size)
    {
        b->size = (b->used + size) * 2;
        b->data = realloc(b->data, b->size);
    }
    memcpy(b->data + b->used, bytes, size);
    b->used += size;
}

static void put32(buffer_t *b, uint32_t value)
{
    uint8_t bytes[4] = {(uint8_t)value, (uint8_t)(value >> 8), (uint8_t)(value >> 16),
                        (uint8_t)(value >> 24)};
    put(b, bytes, 4);
}

/* Small text looks thin when its coverage is used as it is; a gamma below one darkens it. */
static uint8_t crisp(uint8_t value)
{
    static uint8_t table[256];
    static int ready;
    if (!ready)
    {
        for (int i = 0; i < 256; ++i)
        {
            double x = i / 255.0, y = x;
            for (int k = 0; k < 3; ++k) /* x^0.8 by Newton's method on y^5 = x^4 */
                y = y > 0 ? y - (y * y * y * y * y - x * x * x * x) / (5 * y * y * y * y) : 0;
            table[i] = (uint8_t)(y < 0 ? 0 : y > 1 ? 255 : y * 255 + 0.5);
        }
        ready = 1;
    }
    return table[value];
}

/* One character of the sans font (or the mono font in cells of 8 x scale pixels) drawn scale
   times as large: its record, and its coverages added to the pictures. Large characters are as
   wide as scale small ones, so text measured small is scale times as wide. */
static void sans_glyph(tt_font_t *font, uint32_t glyph, int scale, int mono, buffer_t *records,
                       buffer_t *pictures)
{
    const tt_picture_t *picture = glyph ? tt_render(font, glyph, SANS_SIZE * scale) : 0;
    int32_t advance = mono ? 8 * scale : glyph ? (tt_advance(font, glyph, SANS_SIZE) + 32) / 64 * scale : 0;
    int32_t shift = mono && glyph ? (8 * scale * 64 - tt_advance(font, glyph, SANS_SIZE * scale)) / 128 : 0;
    int line = 16 * scale;
    uint8_t record[12] = {(uint8_t)(advance > 255 ? 255 : advance < 0 ? 0 : advance)};
    if (picture && picture->width > 0 && picture->height > 0)
    {
        /* Rows outside the line are left out. */
        int top = picture->top + SANS_BASELINE * scale, first = top < 0 ? -top : 0;
        int last = top + picture->height > line ? line - top : picture->height;
        int width = picture->width > 255 ? 255 : picture->width;
        if (last > first)
        {
            record[1] = (uint8_t)(int8_t)(picture->left + shift);
            record[2] = (uint8_t)(int8_t)(top + first);
            record[3] = (uint8_t)width;
            record[4] = (uint8_t)(last - first);
            uint32_t at = pictures->used;
            memcpy(record + 8, &at, 4);
            for (int y = first; y < last; ++y)
                for (int x = 0; x < width; ++x)
                {
                    uint8_t value = picture->alpha[y * picture->width + x];
                    value = scale == 1 ? crisp(value) : value;
                    put(pictures, &value, 1);
                }
        }
    }
    put(records, record, sizeof(record));
}

int main(int argc, char **argv)
{
    if (argc != 7 && argc != 10)
    {
        fprintf(stderr, "usage: make_glyphs MONO.TTF SANS.TTF SANSB.TTF EMOJI.DAT CJK.TTF GLYPHS.DAT"
                        " [MONO2.TTF SANS2.TTF SANSB2.TTF]\n");
        return 2;
    }
    uint32_t font_size, sans_size, bold_size, emoji_size, cjk_size;
    uint8_t *font_data = read_file(argv[1], &font_size);
    uint8_t *sans_data = read_file(argv[2], &sans_size);
    uint8_t *bold_data = read_file(argv[3], &bold_size);
    uint8_t *emoji = read_file(argv[4], &emoji_size);
    uint8_t *cjk_data = read_file(argv[5], &cjk_size);
    tt_font_t *font = font_data ? tt_open(font_data, font_size) : 0;
    tt_font_t *sans = sans_data ? tt_open(sans_data, sans_size) : 0;
    tt_font_t *bold = bold_data ? tt_open(bold_data, bold_size) : 0;
    tt_font_t *cjk = cjk_data ? tt_open(cjk_data, cjk_size) : 0;
    if (!font || !sans || !bold || !cjk || !emoji || emoji_size < 16 || memcmp(emoji, "EMJ1", 4))
    {
        fprintf(stderr, "make_glyphs: cannot read the fonts or %s\n", argv[4]);
        return 1;
    }
    /* The fallback fonts, for the characters the first ones lack */
    tt_font_t *font2 = 0, *sans2 = 0, *bold2 = 0;
    if (argc == 10)
    {
        uint32_t size;
        uint8_t *data;
        font2 = (data = read_file(argv[7], &size)) ? tt_open(data, size) : 0;
        sans2 = (data = read_file(argv[8], &size)) ? tt_open(data, size) : 0;
        bold2 = (data = read_file(argv[9], &size)) ? tt_open(data, size) : 0;
        if (!font2 || !sans2 || !bold2)
        {
            fprintf(stderr, "make_glyphs: cannot read the fallback fonts\n");
            return 1;
        }
    }

    /* Cells: every character of Noto Sans Mono, also those of the VGA font */
    buffer_t codes = {0}, cells = {0};
    uint32_t cell_count = 0;
    for (uint32_t c = 0x20; c < 0x30000; ++c)
    {
        tt_font_t *from = font;
        uint32_t glyph = tt_glyph(font, c);
        if (!glyph && font2)
            glyph = tt_glyph(from = font2, c);
        if (!glyph || is_wide(c) || (c >= 0x7F && c < 0xA0))
            continue;
        const tt_picture_t *picture = tt_render(from, glyph, CELL_SIZE);
        uint8_t cell[128] = {0};
        int32_t advance = tt_advance(from, glyph, CELL_SIZE);
        int32_t shift = (8 * 64 - advance) / 128; /* centred in the cell */
        if (picture)
            for (int y = 0; y < picture->height; ++y)
                for (int x = 0; x < picture->width; ++x)
                {
                    int cx = x + picture->left + shift, cy = y + picture->top + CELL_BASELINE;
                    if (cx >= 0 && cx < 8 && cy >= 0 && cy < 16)
                        cell[cy * 8 + cx] = crisp(picture->alpha[y * picture->width + x]);
                }
        put32(&codes, c);
        put(&cells, cell, sizeof(cell));
        ++cell_count;
    }

    /* The sans font with its own widths, regular and bold */
    buffer_t sans_codes = {0}, regular = {0}, strong = {0}, sans_pictures = {0};
    uint32_t sans_count = 0;
    for (uint32_t c = 0x20; c < 0x30000; ++c)
    {
        tt_font_t *light = sans, *dark = bold;
        uint32_t glyph = tt_glyph(sans, c);
        if (!glyph && sans2)
            glyph = tt_glyph(light = sans2, c), dark = bold2;
        if (!glyph || is_wide(c) || (c >= 0x7F && c < 0xA0))
            continue;
        uint32_t heavy = tt_glyph(dark, c);
        put32(&sans_codes, c);
        sans_glyph(light, glyph, 1, 0, &regular, &sans_pictures);
        sans_glyph(heavy ? dark : light, heavy ? heavy : glyph, 1, 0, &strong, &sans_pictures);
        ++sans_count;
    }
    while (sans_pictures.used % 4)
        put(&sans_pictures, "", 1);

    /* Large text: Latin (also Polish), Greek, Cyrillic and common signs of the sans and the mono
       font drawn 2 to 5 times as large */
    static const uint32_t big_ranges[][2] = {{0x20, 0x7E},     {0xA0, 0x17F},   {0x391, 0x3C9},
                                             {0x400, 0x45F},   {0x2010, 0x2027}, {0x2030, 0x203A},
                                             {0x20AC, 0x20AC}, {0x2122, 0x2122}, {0x2190, 0x2193}};
    buffer_t big_codes = {0}, big_records[2][BIG_SCALES] = {{{0}}}, big_pictures = {0};
    uint32_t big_count = 0;
    for (unsigned r = 0; r < sizeof(big_ranges) / sizeof(big_ranges[0]); ++r)
        for (uint32_t c = big_ranges[r][0]; c <= big_ranges[r][1]; ++c)
        {
            uint32_t glyph = tt_glyph(sans, c), cell = tt_glyph(font, c);
            if (!glyph || !cell)
                continue;
            put32(&big_codes, c);
            for (int k = 0; k < BIG_SCALES; ++k)
            {
                sans_glyph(sans, glyph, k + 2, 0, &big_records[0][k], &big_pictures);
                sans_glyph(font, cell, k + 2, 1, &big_records[1][k], &big_pictures);
            }
            ++big_count;
        }
    while (big_pictures.used % 4)
        put(&big_pictures, "", 1);

    /* Wide cells */
    buffer_t wide_codes = {0}, wide_cells = {0};
    uint32_t wide_count = 0;
    for (uint32_t c = 0x1100; c < 0x10000; ++c)
    {
        uint32_t glyph = is_wide(c) ? tt_glyph(cjk, c) : 0;
        if (!glyph)
            continue;
        const tt_picture_t *picture = tt_render(cjk, glyph, WIDE_SIZE);
        uint8_t cell[256] = {0}, packed[128];
        int32_t advance = tt_advance(cjk, glyph, WIDE_SIZE);
        int32_t shift = (16 * 64 - advance) / 128;
        if (picture)
            for (int y = 0; y < picture->height; ++y)
                for (int x = 0; x < picture->width; ++x)
                {
                    int cx = x + picture->left + shift, cy = y + picture->top + WIDE_BASELINE;
                    if (cx >= 0 && cx < 16 && cy >= 0 && cy < 16)
                        cell[cy * 16 + cx] = picture->alpha[y * picture->width + x];
                }
        for (int i = 0; i < 128; ++i)
            packed[i] = (uint8_t)((cell[2 * i] + 8) / 17 | ((cell[2 * i + 1] + 8) / 17) << 4);
        put32(&wide_codes, c);
        put(&wide_cells, packed, sizeof(packed));
        ++wide_count;
    }

    /* Emoji: the entries of EMOJI.DAT with their pictures at 16 pixels */
    uint32_t count = read32(emoji + 4), pictures_at = read32(emoji + 12);
    buffer_t index = {0}, entries = {0}, pictures = {0};
    uint32_t *offsets = calloc(count + 1, sizeof(uint32_t)); /* picture offset -> number + 1 */
    uint32_t *made = calloc(count + 1, sizeof(uint32_t));
    uint32_t picture_count = 0;
    for (uint32_t i = 0, at = 16; i < count; ++i)
    {
        const uint8_t *entry = emoji + at;
        uint32_t length = entry[0], offset = read32(entry + 8), size = read32(entry + 12);
        at += 16 + 4 * length;
        uint32_t number = 0;
        for (uint32_t k = 0; k < picture_count; ++k)
            if (offsets[k] == offset)
            {
                number = made[k];
                break;
            }
        if (!number)
        {
            picture_t source, scaled;
            if (picture_decode(emoji + pictures_at + offset, size, 1u << 20, &source) != 0)
            {
                fprintf(stderr, "make_glyphs: emoji %u has a broken picture\n", i);
                return 1;
            }
            /* Fitted into 16x16, centred */
            uint32_t w = EMOJI_SIZE, h = EMOJI_SIZE;
            if (source.width > source.height)
                h = (source.height * EMOJI_SIZE + source.width / 2) / source.width;
            else
                w = (source.width * EMOJI_SIZE + source.height / 2) / source.height;
            if (picture_scale(&source, w, h, &scaled) != 0)
                return 1;
            uint32_t square[EMOJI_SIZE * EMOJI_SIZE] = {0};
            uint32_t left = (EMOJI_SIZE - w) / 2, top = (EMOJI_SIZE - h + 1) / 2;
            for (uint32_t y = 0; y < h; ++y)
                for (uint32_t x = 0; x < w; ++x)
                    square[(y + top) * EMOJI_SIZE + x + left] = scaled.pixels[y * w + x];
            for (uint32_t k = 0; k < EMOJI_SIZE * EMOJI_SIZE; ++k)
                put32(&pictures, square[k]);
            picture_free(&source);
            picture_free(&scaled);
            number = picture_count + 1;
            offsets[picture_count] = offset;
            made[picture_count++] = number;
        }
        put32(&index, entries.used);
        put32(&entries, length);
        put32(&entries, number - 1);
        put(&entries, entry + 16, 4 * length);
    }

    uint32_t header = 112;
    uint32_t codes_at = header, cells_at = codes_at + codes.used;
    uint32_t index_at = cells_at + cells.used, entries_at = index_at + index.used;
    uint32_t emoji_pictures_at = entries_at + entries.used;
    uint32_t wide_codes_at = emoji_pictures_at + pictures.used;
    uint32_t wide_cells_at = wide_codes_at + wide_codes.used;
    uint32_t sans_codes_at = wide_cells_at + wide_cells.used;
    uint32_t regular_at = sans_codes_at + sans_codes.used, bold_at = regular_at + regular.used;
    uint32_t sans_pictures_at = bold_at + strong.used;
    uint32_t big_codes_at = sans_pictures_at + sans_pictures.used;
    uint32_t big_at[2][BIG_SCALES], at = big_codes_at + big_codes.used;
    for (int f = 0; f < 2; ++f)
        for (int k = 0; k < BIG_SCALES; ++k)
        {
            big_at[f][k] = at;
            at += big_records[f][k].used;
        }
    uint32_t big_pictures_at = at;
    uint32_t total = big_pictures_at + big_pictures.used;
    /* Entry offsets in the index count from the file's start */
    for (uint32_t i = 0; i < count; ++i)
    {
        uint32_t value = read32(index.data + 4 * i) + entries_at;
        memcpy(index.data + 4 * i, &value, 4);
    }
    FILE *out = fopen(argv[6], "wb");
    if (!out)
        return 1;
    buffer_t head = {0};
    put(&head, "GLY4", 4);
    put32(&head, cell_count);
    put32(&head, codes_at);
    put32(&head, cells_at);
    put32(&head, count);
    put32(&head, index_at);
    put32(&head, emoji_pictures_at);
    put32(&head, total);
    put32(&head, wide_count);
    put32(&head, wide_codes_at);
    put32(&head, wide_cells_at);
    put32(&head, sans_count);
    put32(&head, sans_codes_at);
    put32(&head, regular_at);
    put32(&head, bold_at);
    put32(&head, sans_pictures_at);
    put32(&head, big_count);
    put32(&head, big_codes_at);
    for (int f = 0; f < 2; ++f)
        for (int k = 0; k < BIG_SCALES; ++k)
            put32(&head, big_at[f][k]);
    put32(&head, big_pictures_at);
    while (head.used < header)
        put32(&head, 0);
    fwrite(head.data, 1, head.used, out);
    fwrite(codes.data, 1, codes.used, out);
    fwrite(cells.data, 1, cells.used, out);
    fwrite(index.data, 1, index.used, out);
    fwrite(entries.data, 1, entries.used, out);
    fwrite(pictures.data, 1, pictures.used, out);
    fwrite(wide_codes.data, 1, wide_codes.used, out);
    fwrite(wide_cells.data, 1, wide_cells.used, out);
    fwrite(sans_codes.data, 1, sans_codes.used, out);
    fwrite(regular.data, 1, regular.used, out);
    fwrite(strong.data, 1, strong.used, out);
    fwrite(sans_pictures.data, 1, sans_pictures.used, out);
    fwrite(big_codes.data, 1, big_codes.used, out);
    for (int f = 0; f < 2; ++f)
        for (int k = 0; k < BIG_SCALES; ++k)
            fwrite(big_records[f][k].data, 1, big_records[f][k].used, out);
    fwrite(big_pictures.data, 1, big_pictures.used, out);
    fclose(out);
    printf("%s: %u cells, %u sans characters, %u large, %u emoji, %u pictures, %u wide cells, %u bytes\n", argv[6],
           cell_count, sans_count, big_count, count, picture_count, wide_count, total);
    return 0;
}
