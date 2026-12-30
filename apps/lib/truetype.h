#ifndef SYTEM_LIB_TRUETYPE_H
#define SYTEM_LIB_TRUETYPE_H
#include <stdbool.h>
#include <stdint.h>

/* TrueType fonts with glyf outlines for ELF programs: characters to glyphs, metrics and
   anti-aliased pictures of glyphs, without hinting, kerning or shaping. Sizes and lengths are
   in 1/64 pixel; a size is the height of an em. The font data must stay in place while the
   font is open. */

typedef struct tt_font tt_font_t;

typedef struct
{
    int16_t left; /* from the pen to the first column */
    int16_t top;  /* from the baseline to the first row; negative above it */
    uint16_t width;
    uint16_t height;
    uint8_t alpha[]; /* width * height coverages, 0 to 255, row by row */
} tt_picture_t;

/* 0 when the data is not a TrueType font with glyf outlines, or without memory. */
tt_font_t *tt_open(const uint8_t *data, uint32_t size);
void tt_close(tt_font_t *font);
/* The glyph of a Unicode character; 0, the missing glyph, when the font lacks it. */
uint32_t tt_glyph(const tt_font_t *font, uint32_t character);
int32_t tt_advance(const tt_font_t *font, uint32_t glyph, int32_t size);
/* Height above the baseline, depth below it and the gap between lines, all positive. */
void tt_metrics(const tt_font_t *font, int32_t size, int32_t *ascent, int32_t *descent,
                int32_t *gap);
/* The picture of a glyph at a size, kept for later calls; it stays valid until the next call,
   which may make room by dropping the pictures kept so far. 0 without memory. */
const tt_picture_t *tt_render(tt_font_t *font, uint32_t glyph, int32_t size);

#endif
