#include "gpu_sim.h"
#include "gpu_3d.h"

/* The GPU's drawing for programs done by the processor, as the 3D pipeline of gpu_3d.c draws
   (README: Grafika na GPU, BOOT.CFG GPUSIM=): the target pixel's centre picks the source
   position, the sampler clamps to the surface's edge, bilinear filtering weighs the four
   texels around it (1/256 steps), and the colour calculator blends as render_expect says.
   Integers only: the kernel has no floating point. */

static uint32_t texel(const gpu_sim_surface_t *s, int64_t x, int64_t y)
{
    int64_t w = (int64_t)s->surface.width, h = (int64_t)s->surface.height;
    x = x < 0 ? 0 : x >= w ? w - 1 : x;
    y = y < 0 ? 0 : y >= h ? h - 1 : y;
    return *s->at(s->context, s->surface.offset + (uint32_t)y * s->surface.pitch + (uint32_t)x * 4u);
}

/* Bilinear sample of a surface at (u, v) in 1/256 texels, the texel centres at +128 */
static uint32_t bilinear(const gpu_sim_surface_t *source, int64_t u, int64_t v)
{
    u -= 128; /* texel centres */
    v -= 128;
    int64_t ix = u >> 8, iy = v >> 8; /* floor, also below 0 */
    uint32_t ax = (uint32_t)(u - ix * 256), ay = (uint32_t)(v - iy * 256);
    uint32_t q[4] = {texel(source, ix, iy), texel(source, ix + 1, iy), texel(source, ix, iy + 1), texel(source, ix + 1, iy + 1)};
    uint32_t out = 0;
    for (unsigned shift = 0; shift < 32; shift += 8)
    {
        uint32_t a = q[0] >> shift & 255u, b = q[1] >> shift & 255u, c = q[2] >> shift & 255u, d = q[3] >> shift & 255u;
        uint32_t top = a * (256u - ax) + b * ax, bottom = c * (256u - ax) + d * ax;
        out |= ((top * (256u - ay) + bottom * ay + 32768u) >> 16) << shift;
    }
    return out;
}

/* The source colour for target pixel (x, y) */
static uint32_t sample(const gpu_op_t *op, const gpu_sim_surface_t *source, int32_t x, int32_t y)
{
    if (op->solid)
        return op->color;
    /* the source position of the pixel's centre, in 1/256 pixels */
    int64_t u = ((int64_t)op->sx * op->w * 2 + ((int64_t)(x - op->x) * 2 + 1) * op->sw) * 256 / (2 * (int64_t)op->w);
    int64_t v = ((int64_t)op->sy * op->h * 2 + ((int64_t)(y - op->y) * 2 + 1) * op->sh) * 256 / (2 * (int64_t)op->h);
    if (!op->linear)
        return texel(source, u >> 8, v >> 8);
    return bilinear(source, u, v);
}

typedef struct
{
    const gpu_sim_surface_t *source;
    int64_t x, y;
    bool columns;
} blur_line_t;

static uint32_t blur_texel(const void *context, int32_t d)
{
    const blur_line_t *l = context;
    return texel(l->source, l->x + (l->columns ? 0 : d), l->y + (l->columns ? d : 0));
}

static bool blur_mode(uint8_t mode)
{
    return mode == GPU_BLUR_ROWS || mode == GPU_BLUR_COLUMNS;
}

/* The bytes [first, end) of a surface in its shared memory */
static void span(const gpu_surface_t *s, uint64_t *first, uint64_t *end)
{
    *first = s->offset;
    *end = (uint64_t)s->offset + (uint64_t)(s->height - 1u) * s->pitch + (uint64_t)s->width * 4u;
}

int32_t gpu_sim_op(const gpu_sim_surface_t *target, const gpu_sim_surface_t *source, const gpu_op_t *op)
{
    if (blur_mode(op->mode))
    {
        uint64_t a0, a1, b0, b1;
        span(&target->surface, &a0, &a1);
        span(&source->surface, &b0, &b1);
        if (op->solid || op->sw != op->w || op->sh != op->h || !op->alpha || op->alpha > GPU_BLUR_MAX ||
            (target->surface.shm == source->surface.shm && a0 < b1 && b0 < a1))
            return GPU_SIM_BAD;
    }
    if ((op->mode > GPU_BLUR_COLUMNS && op->mode != GPU_OVER_KEEP) || op->w <= 0 || op->h <= 0 || op->cw < 0 || op->ch < 0)
        return GPU_SIM_BAD;
    if (!op->solid && (op->sw <= 0 || op->sh <= 0 || op->sx < 0 || op->sy < 0 ||
                       (uint32_t)op->sx + (uint32_t)op->sw > source->surface.width ||
                       (uint32_t)op->sy + (uint32_t)op->sh > source->surface.height))
        return GPU_SIM_BAD;
    int64_t left = op->x > op->cx ? op->x : op->cx, top = op->y > op->cy ? op->y : op->cy;
    int64_t right = (int64_t)op->x + op->w, bottom = (int64_t)op->y + op->h;
    right = right < (int64_t)op->cx + op->cw ? right : (int64_t)op->cx + op->cw;
    bottom = bottom < (int64_t)op->cy + op->ch ? bottom : (int64_t)op->cy + op->ch;
    left = left > 0 ? left : 0;
    top = top > 0 ? top : 0;
    right = right < (int64_t)target->surface.width ? right : (int64_t)target->surface.width;
    bottom = bottom < (int64_t)target->surface.height ? bottom : (int64_t)target->surface.height;
    for (int64_t y = top; y < bottom; ++y)
        for (int64_t x = left; x < right; ++x)
        {
            uint32_t *pixel = target->at(target->context, target->surface.offset + (uint32_t)y * target->surface.pitch +
                                                               (uint32_t)x * 4u);
            if (blur_mode(op->mode))
            {
                blur_line_t l = {source, op->sx + x - op->x, op->sy + y - op->y, op->mode == GPU_BLUR_COLUMNS};
                *pixel = render_blur_expect(op->alpha, blur_texel, &l);
                continue;
            }
            uint32_t from = sample(op, source, (int32_t)x, (int32_t)y);
            *pixel = render_expect(op->mode, op->alpha, op->color, from, *pixel);
        }
    return 0;
}

static bool lens_surface_ok(const gpu_sim_surface_t *s)
{
    return s->surface.width && s->surface.height;
}

int32_t gpu_sim_lens(const gpu_sim_surface_t *target, const gpu_sim_surface_t *source, const gpu_sim_surface_t *map,
                     const gpu_lens_t *lens)
{
    render_op_t op;
    if (!render_lens_from(lens, &op) || !lens_surface_ok(target) || !lens_surface_ok(source) || !lens_surface_ok(map) ||
        lens->sw <= 0 || lens->sh <= 0 || lens->sx < 0 || lens->sy < 0 ||
        (uint64_t)lens->sx + (uint64_t)lens->sw > (uint64_t)source->surface.width * RENDER_LENS_UNIT ||
        (uint64_t)lens->sy + (uint64_t)lens->sh > (uint64_t)source->surface.height * RENDER_LENS_UNIT)
        return GPU_SIM_BAD;
    int64_t left = lens->x > lens->cx ? lens->x : lens->cx, top = lens->y > lens->cy ? lens->y : lens->cy;
    int64_t right = (int64_t)lens->x + lens->w, bottom = (int64_t)lens->y + lens->h;
    right = right < (int64_t)lens->cx + lens->cw ? right : (int64_t)lens->cx + lens->cw;
    bottom = bottom < (int64_t)lens->cy + lens->ch ? bottom : (int64_t)lens->cy + lens->ch;
    left = left > 0 ? left : 0;
    top = top > 0 ? top : 0;
    right = right < (int64_t)target->surface.width ? right : (int64_t)target->surface.width;
    bottom = bottom < (int64_t)target->surface.height ? bottom : (int64_t)target->surface.height;
    int64_t w = lens->w, h = lens->h, spread = lens->dispersion;
    for (int64_t y = top; y < bottom; ++y)
        for (int64_t x = left; x < right; ++x)
        {
            uint32_t m = texel(map, x - lens->x, y - lens->y), cover = m >> 24;
            if (!cover)
                continue;
            /* the pixel's centre in the source and the move, in 1/256 texels (sx .. sh in 1/16) */
            int64_t u = ((int64_t)lens->sx * w * 2 + ((x - lens->x) * 2 + 1) * lens->sw) * 16 / (2 * w);
            int64_t v = ((int64_t)lens->sy * h * 2 + ((y - lens->y) * 2 + 1) * lens->sh) * 16 / (2 * h);
            int64_t du = ((int64_t)(m >> 16 & 255u) - 128) * 4 * lens->sw / w;
            int64_t dv = ((int64_t)(m >> 8 & 255u) - 128) * 4 * lens->sh / h;
            uint32_t green = bilinear(source, u + du, v + dv), red = green, blue = green;
            if (spread)
            {
                red = bilinear(source, u + du * (256 + spread) / 256, v + dv * (256 + spread) / 256);
                blue = bilinear(source, u + du * (256 - spread) / 256, v + dv * (256 - spread) / 256);
            }
            uint32_t *pixel = target->at(target->context, target->surface.offset + (uint32_t)y * target->surface.pitch +
                                                              (uint32_t)x * 4u);
            *pixel = render_lens_expect(&op, red, green, blue, cover, *pixel);
        }
    return 0;
}
