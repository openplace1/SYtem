/* TrueType fonts (apps/lib/truetype.c), which pages bring with @font-face: open, metrics, the
   glyphs of a few characters and the first glyphs, their advances and pictures at two sizes. */
#include "lib/truetype.h"
#include <stddef.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size > (1u << 24))
        return 0;
    tt_font_t *font = tt_open(data, (uint32_t)size);
    if (!font)
        return 0;
    int32_t ascent = 0, descent = 0, gap = 0;
    tt_metrics(font, 16 * 64, &ascent, &descent, &gap);
    static const uint32_t characters[] = {'A', 'g', '%', 0x105, 0x416, 0x4E2D, 0xFFFD, 0x1F600};
    uint32_t glyphs[sizeof(characters) / sizeof(characters[0]) + 6];
    unsigned count = 0;
    for (unsigned i = 0; i < sizeof(characters) / sizeof(characters[0]); ++i)
        glyphs[count++] = tt_glyph(font, characters[i]);
    for (uint32_t glyph = 0; glyph < 6; ++glyph)
        glyphs[count++] = glyph;
    for (unsigned i = 0; i < count; ++i)
    {
        (void)tt_advance(font, glyphs[i], 16 * 64);
        (void)tt_render(font, glyphs[i], 13 * 64);
        (void)tt_render(font, glyphs[i], 40 * 64 + 17);
    }
    tt_close(font);
    return 0;
}
