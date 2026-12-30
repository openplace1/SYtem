#ifndef SYTEM_DRAW_LIST_H
#define SYTEM_DRAW_LIST_H
#include <stdbool.h>
#include <stdint.h>

/* Draw lists: what the desktop draws, as commands instead of pixels (README: Grafika na GPU).
   The gfx library of apps/gui/lib records each of its drawing calls into a list while
   gfx_record is on; gfx_replay draws a list with the processor, pixel for pixel as the calls
   would have, and later stages give lists to the kernel, which draws them with the GPU.

   A list is a run of dwords. Each command starts with DRAW_HEADER(op, dwords): the command's
   op in the high half and its length in dwords, the header included, in the low half; its
   arguments follow in the order written next to each op (signed values as int32_t, pointers
   as two dwords, low first). A reader skips commands it does not know by their length. */

#define DRAW_HEADER(op, dwords) ((uint32_t)(op) << 16 | (uint32_t)(dwords))
#define DRAW_OP(header) ((header) >> 16)
#define DRAW_DWORDS(header) ((header) & 0xFFFFu)
#define DRAW_BLOB_LIMIT 16u /* boxes of one DRAW_SOFT_BLOB */

enum
{
    DRAW_BIND = 1,         /* pointer, width, height: draws into another picture (clip: all of it) */
    DRAW_CLIP,             /* x, y, w, h */
    DRAW_FONT,             /* mode (GFX_FONT_*) */
    DRAW_FILL,             /* x, y, w, h, color */
    DRAW_GRADIENT,         /* x, y, w, h, top, bottom */
    DRAW_SHADE,            /* x, y, w, h */
    DRAW_BLEND,            /* x, y, w, h, color, alpha (0 to 256) */
    DRAW_BLIT,             /* x, y, w, h, stride, pointer: pixels that stay (gfx_record_stable) */
    DRAW_BLIT_COPY,        /* x, y, w, h, stride, then the w * h pixels themselves */
    DRAW_ARGB,             /* x, y, w, h, alpha, pointer */
    DRAW_ARGB_COPY,        /* x, y, w, h, alpha, then the w * h pixels */
    DRAW_CHAR,             /* x, y, color, scale, code, glyph, kind | cells << 8 | size << 16 | width << 24 */
    DRAW_GLYPH,            /* x, y, index, color: a code page 437 glyph */
    DRAW_ICON_SMALL,       /* x, y, size, dimmed, then a copy of the app_info_t */
    DRAW_ICON_SIZED,       /* x, y, size, dimmed, then a copy of the app_info_t */
    DRAW_SOFT_BLOB,        /* count, smoothing, color, alpha, then count times x, y, w, h, radius */
    DRAW_SOFT_ROUND,       /* x, y, w, h, radius, color, alpha */
    DRAW_SOFT_LINE,        /* x0, y0, x1, y1, thick, color, alpha (1/16 pixels) */
    DRAW_SOFT_EDGE,        /* x, y, w, h, radius, color, alpha */
    DRAW_SOFT_SHADOW,      /* x, y, w, h, radius, spread, alpha, behind */
    DRAW_LENS_POINTER,     /* x, y, inside */
    DRAW_LENS,             /* x, y, w, h, radius, tint, amount, flags */
    DRAW_GLASS,            /* x, y, w, h, radius */
    DRAW_OPS
};

typedef struct
{
    uint32_t *data;
    uint32_t capacity; /* dwords */
    uint32_t used;
    uint32_t commands;
    bool overflow;     /* a command did not fit: the list is incomplete */
} draw_list_t;

#endif
