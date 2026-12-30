#ifndef SYTEM_GPU_DRAW_H
#define SYTEM_GPU_DRAW_H
#include <stdbool.h>
#include <stdint.h>

/* Drawing with the GPU for programs (README: Grafika na GPU, stage G3): app_api->gpu
   (version 19). The kernel checks every request and builds the GPU's commands itself
   (gpu_3d.h); a program never touches the GPU.

   gpu(GPU_INFO, uint32_t info[4], 0): info[0] is 1 when GPU_DRAW works (Intel HD Graphics of
   Ironlake whose 3D pipeline passed its self-test and reads and writes RAM coherently), then
   the RAM it maps for surfaces in KiB, how many surfaces it keeps mapped, and GPU_FASTER_*:
   whether plain copies and fills in RAM were faster with the GPU than with the processor
   when the kernel measured them (stretching and blending are), GPU_HAS_* for the modes
   with their own check, and GPU_EVERYTHING when GPU.CFG says DRAW=ALL (programs then give
   the GPU all it can draw, as a test, even where the processor is faster).

   gpu(GPU_DRAW, gpu_draw_t *, 0) draws count rectangles in order into the target and returns
   when they are drawn: 0, PROCESS_NO_GPU (draw them with the processor), PROCESS_INVALID or
   PROCESS_DENIED. Surfaces lie in shared memory (shm ids) the caller has mapped; the target
   must be one it may write (its own, or one shared with it, not a public one). The pixels are
   then in the memory as if the processor had drawn them, so drawing with the processor may
   go on at once. Each rectangle stretches the source rectangle (sx, sy, sw, sh) over (x, y,
   w, h) of the target, drawing only inside the clip (cx, cy, cw, ch):

       GPU_COPY    the source's pixels replace the target's
       GPU_OVER    pixels with their own alpha (0xAARRGGBB): src * a + dst * (1 - a)
       GPU_PREMUL  premultiplied pixels: src + dst * (1 - a)
       GPU_FADE    the source's pixels at alpha (0 to 255) for all of them
       GPU_TINT    the source's pixels times color, channel by channel (0xFF: unchanged)
       GPU_INVERT  the target's pixels times the inverse of the source's: dst * (1 - src)
                   (over white: the source inverted)
       GPU_OVER_CLEAR  pixels whose alpha byte says how clear they are, as the desktop's
                   windows keep them: src * (1 - a) + dst * a
       GPU_BLUR_ROWS, GPU_BLUR_COLUMNS
                   a blur of radius alpha (1..GPU_BLUR_MAX) along the rows or down the
                   columns: two box blurs of that radius one after the other, the source's
                   edge repeated (gfx_blur_pass twice). The source is not scaled (sw = w,
                   sh = h) and must not overlap the target.
       GPU_OVER_KEEP  GPU_OVER whose target keeps its alpha byte: translucent drawing into a
                   window, whose pixels' alpha byte says how clear they are (G5)

   GPU_TINT, GPU_INVERT, GPU_OVER_CLEAR, GPU_OVER_KEEP and the blurs have their own check:
   info[3] has GPU_HAS_TINT, GPU_HAS_INVERT, GPU_HAS_CLEAR, GPU_HAS_KEEP and GPU_HAS_BLUR when
   it passed, else GPU_DRAW
   refuses them (PROCESS_INVALID).

   With solid set the source is the one colour color (0xAARRGGBB) instead of a surface.

   gpu(GPU_LENS, gpu_lens_t *, 0) draws one lens of liquid glass (README: Grafika na GPU,
   G4c) when info[3] has GPU_HAS_LENS: map is a surface of w x h texels GPU_LENS_PIXEL(dx,
   dy, cover), how far (in 1/4 pixels of the target, -128..127) each pixel's sample of the
   source moves and how much of the pixel the glass covers. The source rectangle (sx, sy, sw,
   sh, in 1/16 texels, so a blurred copy at half or quarter size lies exactly under the lens)
   is stretched over it, sampled bilinear; dispersion samples red further
   and blue less. Then the colours are made stronger or weaker around their grey by saturation
   (clamped), the tint is mixed in by tint_amount, and the result is laid over the target by
   cover, only inside the clip; the target's alpha byte stays. The same answers as GPU_DRAW. */

#define GPU_DRAW_OPS 64u
#define GPU_FASTER_COPIES 1u
#define GPU_FASTER_FILLS 2u
#define GPU_HAS_TINT 4u
#define GPU_HAS_INVERT 8u
#define GPU_EVERYTHING 16u /* GPU.CFG DRAW=ALL: give the GPU all it can draw, faster or not */
#define GPU_HAS_CLEAR 32u
#define GPU_HAS_BLUR 64u
#define GPU_HAS_LENS 128u
#define GPU_HAS_KEEP 256u
#define GPU_BLUR_MAX 12u
#define GPU_LENS_SATURATION_MAX 1024u
#define GPU_LENS_PIXEL(dx, dy, cover) ((uint32_t)(cover) << 24 | (uint32_t)((dx) + 128) << 16 | (uint32_t)((dy) + 128) << 8)

enum
{
    GPU_INFO = 0,
    GPU_DRAW = 1,
    GPU_LENS = 2
};

enum
{
    GPU_COPY = 0,
    GPU_OVER = 1,
    GPU_PREMUL = 2,
    GPU_FADE = 3,
    GPU_TINT = 4,
    GPU_INVERT = 5,
    GPU_OVER_CLEAR = 6,
    GPU_BLUR_ROWS = 7,
    GPU_BLUR_COLUMNS = 8,
    /* 9 is the kernel's lens (GPU_LENS) */
    GPU_OVER_KEEP = 10
};

typedef struct
{
    uint32_t shm;    /* id */
    uint32_t offset; /* bytes from the start of the shared memory to the first pixel */
    uint32_t pitch;  /* bytes from a row to the next */
    uint32_t width, height;
} gpu_surface_t;

typedef struct
{
    uint8_t mode;   /* GPU_* */
    uint8_t linear; /* bilinear filtering when stretched (else the nearest pixel) */
    uint8_t alpha;  /* GPU_FADE; the radius of a blur */
    uint8_t solid;
    uint32_t color; /* solid, GPU_TINT */
    int32_t x, y, w, h;
    int32_t sx, sy, sw, sh;
    int32_t cx, cy, cw, ch;
    gpu_surface_t source;
} gpu_op_t;

typedef struct
{
    gpu_surface_t target, source, map;
    int32_t x, y, w, h;     /* the lens in the target; the map is w x h */
    int32_t sx, sy, sw, sh; /* the part of the source under it, in 1/16 texels */
    int32_t cx, cy, cw, ch; /* the clip */
    uint32_t tint;          /* 0xRRGGBB */
    uint16_t tint_amount;   /* 0 to 256 */
    uint16_t saturation;    /* 256 keeps the colours, at most GPU_LENS_SATURATION_MAX */
    uint16_t dispersion;    /* 0 to 256 */
    uint16_t reserved;      /* 0 */
} gpu_lens_t;

typedef struct
{
    gpu_surface_t target;
    uint32_t count;
    gpu_op_t ops[GPU_DRAW_OPS];
} gpu_draw_t;

#endif
