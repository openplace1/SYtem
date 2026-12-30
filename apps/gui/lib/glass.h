#ifndef SYTEM_GUI_GLASS_H
#define SYTEM_GUI_GLASS_H
#include <stdbool.h>
#include <stdint.h>

/* Liquid glass: a lens of rounded glass laid over what is below it (README: Wygląd szkła).

   A shape (a rounded rectangle; a capsule when the radius is half the short side) has a signed
   distance field: negative inside, 0 on the edge. Along the edge runs the bevel, a band where
   the glass is curved: there every pixel shows what is below it moved along the normal of the
   edge, by height * g(x) at the depth x into the band, with
       g(x) = ((1 + x/k)^-p - (1 + B/k)^-p) / (1 - (1 + B/k)^-p),   k = B/4,
   B the width of the bevel and p the falloff: the whole height at the edge and 0 at the end of
   the band (the profile of Liquid-Glass-Android; the subtraction that makes it end at 0 is our
   own). With p = 0 the band is the square bevel (1 - x/B)^2.

   The displacement of a shape and size is computed once into a map that a small cache keeps
   (glass_map), and drawing (glass_draw) only reads it: bilinear samples of a blurred copy of
   what is below, three of them with dispersion, saturation, a tint, a little noise against
   bands, and the specular light of the edge. This file needs nothing from the system, so a
   host test (tools/tests/test_glass.c) checks it. */

/* What the lens bends: GLASS_INWARD samples toward the middle (the edge looks like a squeezed
   mirror when the height folds it), outward samples outside the shape (a convex lens). */
typedef struct
{
    int bevel;        /* width of the curved band, pixels */
    int height;       /* displacement at the edge, pixels */
    int falloff;      /* p of the profile in 1/256 (512 = 2.0); 0 is the square bevel */
    bool no_fold;     /* limits the height so the edge only stretches, never mirrors */
    bool outward;     /* samples outside the shape instead of inside */
} glass_lens_t;

/* One pixel of a map, for the top left quarter of the shape (the others mirror it) */
typedef struct
{
    int16_t dx, dy;   /* where the pixel samples, relative to itself, in 1/16 pixels */
    uint8_t cover;    /* how much of the pixel is inside the shape, 0 to 255 */
    uint8_t depth;    /* distance to the edge in 1/8 pixels, at most 255 */
    int8_t nx, ny;    /* outward normal of the edge, 127 long */
} glass_texel_t;

typedef struct glass_map
{
    int width, height, radius;      /* the shape */
    glass_lens_t lens;              /* as asked */
    int bevel, rim_height;          /* as used, after glass_adapt and no_fold */
    int quarter_width, quarter_height;
    uint32_t used;                  /* last use, for the cache */
    uint32_t bytes;
    glass_texel_t *texels;          /* quarter_width * quarter_height */
} glass_map_t;

/* The lens for a shape of this short side: small shapes get a thinner band and less
   displacement, or the effect falls apart (adaptiveLensScale of Liquid-Glass-Android; the law
   is our own: below 110 pixels the band shrinks with the size, to 40% at least, the height
   linearly, and the band is never wider than half the short side). */
glass_lens_t glass_adapt(const glass_lens_t *lens, int short_side);

/* The displacement at depth x (pixels) of a lens: what g(x) * height gives, in pixels. The
   height is already limited when no_fold is set. */
float glass_profile(const glass_lens_t *lens, float x);
/* The largest height without folding for this band and falloff */
float glass_fold_limit(const glass_lens_t *lens);

/* Signed distance of the point (x, y) to a rounded rectangle at (0, 0), negative inside;
   normal is its outward normal there (unit length) when not 0. */
float glass_rounded_box(float x, float y, float width, float height, float radius, float *nx, float *ny);
/* Smooth union of two distances: the shapes melt into one where they are closer than
   smoothing pixels (polynomial smooth minimum). */
float glass_smooth_min(float a, float b, float smoothing);

/* The cache of maps lives in memory the caller gives once (shared memory in the system,
   malloc in the host test); old maps go when room is needed, the least recently used first. */
void glass_cache_init(void *memory, uint32_t size);
/* The map for a shape and lens, from the cache or made now; 0 when the shape is empty or
   does not fit at all. */
const glass_map_t *glass_map(int width, int height, int radius, const glass_lens_t *lens);
/* How many maps the cache made since glass_cache_init (tests and the frame statistics) */
uint32_t glass_maps_made(void);

/* What is below the glass: a blurred copy, at full size (shift 0) or made smaller by
   2^shift. Pixel (sx, sy) of it covers the screen from (x + sx << shift, y + sy << shift). */
typedef struct
{
    const uint32_t *pixels;
    int width, height, stride;
    int x, y, shift;
} glass_source_t;

/* Where the glass is drawn: 0x00RRGGBB pixels, only inside the clip */
typedef struct
{
    uint32_t *pixels;
    int width, height, stride;
    int clip_x, clip_y, clip_w, clip_h;
} glass_target_t;

#define GLASS_SIMPLE 0  /* blur and tint only, as before */
#define GLASS_MEDIUM 1  /* refraction, a plain edge light, no dispersion */
#define GLASS_FULL 2    /* refraction, dispersion, two lobes of light and their glow */

typedef struct
{
    int quality;
    uint32_t tint;          /* 0xRRGGBB */
    unsigned tint_amount;   /* 0 to 256 */
    unsigned saturation;    /* 256 keeps the colors, more makes them stronger */
    unsigned dispersion;    /* 0 to 256: red and blue bend this much more and less */
    unsigned specular;      /* 0 to 256: strength of the edge light */
    int light_x, light_y;   /* toward the light, 256 long (screen y goes down); the shine only
                               follows its vertical side, the sides of a shape never shine */
    unsigned noise;         /* 0 to 8: the amplitude of the dither */
    /* touch: held down, the glass bulges like a magnifier around (bulge_x, bulge_y) on the
       screen, within bulge_radius pixels, by bulge (0 to 256; our own law, 40% at most) */
    int bulge_x, bulge_y, bulge_radius;
    unsigned bulge;
} glass_look_t;

/* Draws the glass of a map at (x, y) of the target: what is below, bent, with dispersion,
   saturation, the tint and noise. Every read stays inside the source and every write inside
   the target's clip. Returns the average brightness (0 to 255) of what was below, from a
   sparse sample, for the adaptive tint. */
unsigned glass_draw(const glass_map_t *map, int x, int y, const glass_source_t *source,
                    const glass_target_t *target, const glass_look_t *look);
/* The map as the texture of the GPU's lens (gpu_draw.h GPU_LENS_PIXEL): width x height texels
   in rows of stride, the quarter mirrored, each move rounded to 1/4 pixel; false when a move
   is beyond 127/4 pixels (the processor then draws that lens) */
bool glass_lens_texture(const glass_map_t *map, uint32_t *out, int stride);
/* How bright (0 to 255) the source is under a box, from 8 x 8 points; 128 without a source */
unsigned glass_backdrop(const glass_source_t *source, int x, int y, int width, int height);

/* Adaptive tint (README: Wygląd szkła): glass over a dark backdrop turns dark, over a light one
   light, and between the two thresholds stays as it was, so it does not flicker. Our own
   numbers; Liquid-Glass-Android switches with hysteresis too. */
#define GLASS_TONE_LIGHT 1
#define GLASS_TONE_DARK 2
#define GLASS_DARK_BELOW 80u
#define GLASS_LIGHT_ABOVE 165u
int glass_tone(unsigned backdrop, int previous);
/* The tint amount for text on glass to stay readable: when the tint and the backdrop differ in
   brightness by more than GLASS_CONTRAST_FROM, the glass gets more solid, up to all tint
   GLASS_CONTRAST_SPAN further. */
#define GLASS_CONTRAST_FROM 64u
#define GLASS_CONTRAST_SPAN 96u
unsigned glass_contrast_amount(unsigned amount, uint32_t tint, unsigned backdrop);
/* The light of a lens follows the pointer: the light direction (256 long) turns from what it is
   toward the pointer by weight (0 to 256), snapped to one of 64 directions. */
extern const int16_t glass_directions[64][2];
void glass_pointer_light(int *light_x, int *light_y, int center_x, int center_y, int pointer_x, int pointer_y,
                         unsigned weight);

/* The light of the edge over what is in the target now (after glass_draw and whatever is
   drawn on the glass): a thin rim, the two lobes of the light and the glow of the lit side.
   Only the band 6 pixels from the edge changes; the top byte of the pixels stays. */
void glass_shine(const glass_map_t *map, int x, int y, const glass_target_t *target, const glass_look_t *look);

#endif
