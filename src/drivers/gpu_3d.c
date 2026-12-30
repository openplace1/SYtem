#include "gpu_3d.h"
#include "gpu_programs.h"

/* Commands of the 3D pipeline (Gen4/5) */
#define CMD_3D(pipeline, opcode, sub) (3u << 29 | (uint32_t)(pipeline) << 27 | (uint32_t)(opcode) << 24 | (uint32_t)(sub) << 16)
#define URB_FENCE CMD_3D(0, 0, 0)
#define CS_URB_STATE CMD_3D(0, 0, 1)
#define STATE_BASE_ADDRESS CMD_3D(0, 1, 1)
#define STATE_SIP CMD_3D(0, 1, 2)
#define PIPELINE_SELECT_3D CMD_3D(1, 1, 4) /* G4X and Ironlake */
#define PIPELINED_POINTERS CMD_3D(3, 0, 0)
#define BINDING_TABLE_POINTERS CMD_3D(3, 0, 1)
#define VERTEX_BUFFERS CMD_3D(3, 0, 8)
#define VERTEX_ELEMENTS CMD_3D(3, 0, 9)
#define DRAWING_RECTANGLE CMD_3D(3, 1, 0)
#define BLEND_CONSTANT_COLOR CMD_3D(3, 1, 1)
#define DEPTH_BUFFER CMD_3D(3, 1, 5)
#define CLEAR_PARAMS CMD_3D(3, 1, 0x10)
#define PRIMITIVE CMD_3D(3, 3, 0)
#define PRIMITIVE_RECTLIST (0x0Fu << 10)
#define MI_BATCH_BUFFER_END (0x0Au << 23)
#define MI_FLUSH_INVALIDATE (MI_FLUSH | 1u << 1 | 1u << 5) /* state and instruction caches, ISP */
#define BASE_MODIFY 1u

#define FORMAT_B8G8R8A8_UNORM 0x0C0u
#define FORMAT_R16G16_SSCALED 0x0F6u
#define FORMAT_R32G32_FLOAT 0x085u
#define FORMAT_R32G32B32A32_FLOAT 0x000u
#define SURFACE_2D 1u
#define SURFACE_NULL 7u
#define SURFACE_NO_ALPHA_WRITE (1u << 17) /* colour buffer component write disables: alpha */
#define DEPTH_D32_FLOAT 1u
#define VF_STORE_SRC 1u
#define VF_STORE_0 2u
#define VF_STORE_1_FLT 3u
#define BLEND_ONE 0x01u
#define BLEND_SRC_ALPHA 0x03u
#define BLEND_CONST_COLOR 0x07u
#define BLEND_CONST_ALPHA 0x08u
#define BLEND_ZERO 0x11u
#define BLEND_INV_SRC_COLOR 0x12u
#define BLEND_INV_SRC_ALPHA 0x13u
#define BLEND_INV_CONST_ALPHA 0x18u
#define FILTER_NEAREST 0u
#define FILTER_LINEAR 1u
#define WRAP_CLAMP 2u

/* The URB: the VS gets 256 entries of one row, the SF 128 of two (as i915's tools do on Gen5) */
#define URB_VS_ENTRIES 256u
#define URB_SF_ENTRIES 128u
#define URB_VS_END URB_VS_ENTRIES
#define URB_SF_END (URB_VS_END + URB_SF_ENTRIES * 2u)
#define SF_THREADS 48u
#define WM_THREADS 72u

/* Floats the pipeline needs, as bits */
#define FLOAT_MINUS_1E35 0xF99A130Cu
#define FLOAT_1E35 0x799A130Cu
#define FLOAT_HALF 0x3F000000u

static uint32_t batch[RENDER_BATCH_BYTES / 4u];
static bool shown[RENDER_OPS]; /* the rectangles of the batch being built that draw anything */

static uint32_t refuse(int *error, int code)
{
    *error = code;
    return 0;
}

static volatile uint32_t *state_dword(const accel_ops_t *ops, uint32_t offset)
{
    return (volatile uint32_t *)(ops->area + ACCEL_STATE_OFFSET + offset);
}

static void put_state(const accel_ops_t *ops, uint32_t offset, const uint32_t *words, uint32_t count)
{
    for (uint32_t i = 0; i < count; ++i)
        *state_dword(ops, offset + i * 4u) = words[i];
}

uint32_t render_float_ratio(int64_t numerator, int64_t denominator)
{
    if (!numerator || !denominator)
        return 0;
    uint32_t sign = 0;
    if (numerator < 0)
    {
        numerator = -numerator;
        sign ^= 1u;
    }
    if (denominator < 0)
    {
        denominator = -denominator;
        sign ^= 1u;
    }
    if (numerator >= (1ll << 31) || denominator >= (1ll << 31))
        return 0;
    uint64_t n = (uint64_t)numerator, d = (uint64_t)denominator;
    int exponent = 0;
    while (n < d << 23)
    {
        n <<= 1;
        --exponent;
    }
    while (n >= d << 24)
    {
        d <<= 1;
        ++exponent;
    }
    uint64_t mantissa = n / d, rest = n % d;
    if (rest * 2u > d || (rest * 2u == d && (mantissa & 1u)))
        ++mantissa;
    if (mantissa == 1u << 24)
    {
        mantissa >>= 1;
        ++exponent;
    }
    int biased = exponent + 23 + 127;
    if (biased <= 0)
        return sign << 31;
    if (biased >= 255)
        return sign << 31 | 0x7F800000u;
    return sign << 31 | (uint32_t)biased << 23 | ((uint32_t)mantissa & 0x7FFFFFu);
}

static uint32_t channel(uint8_t mode, uint32_t s, uint32_t d, uint32_t a, uint32_t k)
{
    uint32_t value;
    switch (mode)
    {
    case RENDER_COPY:
        return s;
    case RENDER_TINT:
        return (s * k + 127u) / 255u;
    case RENDER_INVERT:
        return (d * (255u - s) + 127u) / 255u;
    case RENDER_PREMUL:
        value = s + (d * (255u - a) + 127u) / 255u;
        return value > 255u ? 255u : value;
    case RENDER_CLEAR:
        return (s * (255u - a) + d * a + 127u) / 255u;
    default: /* RENDER_OVER, RENDER_FADE and RENDER_KEEP */
        return (s * a + d * (255u - a) + 127u) / 255u;
    }
}

uint32_t render_expect(uint8_t mode, uint8_t alpha, uint32_t color, uint32_t source, uint32_t target)
{
    uint32_t a = mode == RENDER_FADE ? alpha : source >> 24;
    uint32_t out = 0;
    for (unsigned shift = 0; shift < 32; shift += 8)
        out |= channel(mode, source >> shift & 0xFFu, target >> shift & 0xFFu, a, color >> shift & 0xFFu) << shift;
    return mode == RENDER_KEEP ? (out & 0xFFFFFFu) | (target & 0xFF000000u) : out;
}

static bool blur_mode(uint8_t mode)
{
    return mode == RENDER_BLUR_ROWS || mode == RENDER_BLUR_COLUMNS;
}

uint32_t render_blur_expect(uint32_t radius, uint32_t (*texel)(const void *context, int32_t d), const void *context)
{
    int32_t n = 2 * (int32_t)radius + 1, reach = 2 * (int32_t)radius;
    uint32_t sums[4] = {0, 0, 0, 0}, total = (uint32_t)(n * n), out = 0;
    for (int32_t d = -reach; d <= reach; ++d)
    {
        uint32_t weight = (uint32_t)(n - (d < 0 ? -d : d)), pixel = texel(context, d);
        for (unsigned k = 0; k < 4; ++k)
            sums[k] += weight * (pixel >> (8 * k) & 0xFFu);
    }
    for (unsigned k = 0; k < 4; ++k)
        out |= (sums[k] + total / 2u) / total << (8 * k);
    return out;
}

/* Tap k of a blur of radius: 0 the pixel itself, 1..radius the pairs on one side (texels
   2k - 1 and 2k, sampled between them in the ratio of their weights), then the same on the
   other side; offset in texels, weight of 1 (floats) */
static void blur_tap(uint32_t radius, uint32_t k, uint32_t *offset, uint32_t *weight)
{
    int64_t n = 2 * (int64_t)radius + 1;
    if (!k)
    {
        *offset = 0;
        *weight = render_float_ratio(n, n * n);
        return;
    }
    int64_t pair = k <= radius ? k : k - radius, side = k <= radius ? 1 : -1;
    int64_t a = 2 * pair - 1, wa = n - a, wb = n - a - 1;
    *offset = render_float_ratio(side * (a * (wa + wb) + wb), wa + wb);
    *weight = render_float_ratio(wa + wb, n * n);
}

static uint32_t append(uint32_t *out, uint32_t at, const uint32_t *words, uint32_t count)
{
    for (uint32_t i = 0; i < count; ++i)
        out[at + i] = words[i];
    return at + count;
}

uint32_t render_blur_program(uint32_t radius, bool columns, uint32_t *out)
{
    if (!radius || radius > RENDER_BLUR_MAX)
        return 0;
    uint32_t at = append(out, 0, gpu_blur_head, sizeof(gpu_blur_head) / 4u);
    for (uint32_t k = 0; k <= 2u * radius; ++k)
    {
        const uint32_t *tap = k ? (columns ? gpu_blur_tap_columns : gpu_blur_tap_rows)
                                : (columns ? gpu_blur_first_columns : gpu_blur_first_rows);
        uint32_t words = k ? sizeof(gpu_blur_tap_rows) / 4u : sizeof(gpu_blur_first_rows) / 4u;
        uint32_t offset, weight;
        blur_tap(radius, k, &offset, &weight);
        append(out, at, tap, words);
        out[at + GPU_BLUR_TAP_OFFSET] = offset;
        for (unsigned w = 0; w < 4; ++w)
            out[at + gpu_blur_tap_weights[w]] = weight;
        at += words;
    }
    return append(out, at, gpu_blur_tail, sizeof(gpu_blur_tail) / 4u);
}

_Static_assert((sizeof(gpu_blur_head) + sizeof(gpu_blur_first_rows) + 2u * RENDER_BLUR_MAX * sizeof(gpu_blur_tap_rows) +
                sizeof(gpu_blur_tail)) <= RENDER_BLUR_PROGRAM_BYTES &&
                   sizeof(gpu_blur_tap_rows) == sizeof(gpu_blur_tap_columns) &&
                   sizeof(gpu_blur_first_rows) == sizeof(gpu_blur_first_columns) &&
                   RENDER_BLUR_PROGRAMS + 2u * RENDER_BLUR_PROGRAM_BYTES <= RENDER_BATCH &&
                   RENDER_VERTICES + RENDER_OPS * 3u * RENDER_VERTEX_BYTES <= RENDER_BLUR_PROGRAMS &&
                   RENDER_CC_STATE + (RENDER_LENS + 1u) * 64u <= RENDER_WM_BLUR,
               "the blur programs and states fit their places");

/* ------------------------------------------------------------------ the lens (G4c) */

_Static_assert(sizeof(gpu_lens_plain) <= RENDER_LENS_PROGRAM_BYTES && sizeof(gpu_lens_dispersion) <= RENDER_LENS_PROGRAM_BYTES &&
                   RENDER_BLUR_PROGRAMS + 2u * RENDER_BLUR_PROGRAM_BYTES <= RENDER_LENS_PROGRAM &&
                   RENDER_LENS_PROGRAM + RENDER_LENS_PROGRAM_BYTES <= RENDER_BATCH && RENDER_WM_LENS + 64u <= RENDER_SLOTS &&
                   RENDER_SLOT >= 96u + 32u,
               "the lens program, its WM state and its map's surface state fit their places");

static uint32_t clamp_u32(uint32_t v, uint32_t high)
{
    return v > high ? high : v;
}

uint32_t render_lens_program(const render_op_t *op, uint32_t *out)
{
    const render_surface_t *s = &op->source;
    int64_t sw = op->sw, sh = op->sh, w = op->w, h = op->h, width = s->width, height = s->height;
    int64_t spread = clamp_u32(op->dispersion, 256u), sat = clamp_u32(op->saturation, RENDER_LENS_SATURATION_MAX);
    int64_t t = clamp_u32(op->tint_amount, 256u);
    uint32_t k[GPU_LENS_CONSTANTS];
    const int64_t unit = RENDER_LENS_UNIT; /* sx, sy, sw, sh are in 1/16 texels */
    k[GPU_LENS_MAP_U_SCALE] = render_float_ratio(width * unit, sw);
    k[GPU_LENS_MAP_U_ADD] = render_float_ratio(-(int64_t)op->sx, sw);
    k[GPU_LENS_MAP_V_SCALE] = render_float_ratio(height * unit, sh);
    k[GPU_LENS_MAP_V_ADD] = render_float_ratio(-(int64_t)op->sy, sh);
    /* a texel's red r / 255 moves the sample (r - 128) / 4 target pixels, sw / w source pixels each */
    k[GPU_LENS_MOVE_U_SCALE] = render_float_ratio(255 * sw, 4 * w * width * unit);
    k[GPU_LENS_MOVE_U_ADD] = render_float_ratio(-32 * sw, w * width * unit);
    k[GPU_LENS_MOVE_V_SCALE] = render_float_ratio(255 * sh, 4 * h * height * unit);
    k[GPU_LENS_MOVE_V_ADD] = render_float_ratio(-32 * sh, h * height * unit);
    k[GPU_LENS_MORE] = render_float_ratio(256 + spread, 256);
    k[GPU_LENS_LESS] = render_float_ratio(256 - spread, 256);
    k[GPU_LENS_GREY_PART] = render_float_ratio(256 - sat, 256);
    k[GPU_LENS_SATURATION] = render_float_ratio(sat, 256);
    k[GPU_LENS_KEEP] = render_float_ratio(256 - t, 256);
    k[GPU_LENS_TINT_RED] = render_float_ratio((int64_t)(op->tint >> 16 & 0xFFu) * t, 255 * 256);
    k[GPU_LENS_TINT_GREEN] = render_float_ratio((int64_t)(op->tint >> 8 & 0xFFu) * t, 255 * 256);
    k[GPU_LENS_TINT_BLUE] = render_float_ratio((int64_t)(op->tint & 0xFFu) * t, 255 * 256);
    bool dispersion = spread != 0;
    const uint32_t *program = dispersion ? gpu_lens_dispersion : gpu_lens_plain;
    uint32_t words = dispersion ? sizeof(gpu_lens_dispersion) / 4u : sizeof(gpu_lens_plain) / 4u;
    const uint16_t(*slots)[2] = dispersion ? gpu_lens_dispersion_slots : gpu_lens_plain_slots;
    uint32_t count = dispersion ? sizeof(gpu_lens_dispersion_slots) / sizeof(gpu_lens_dispersion_slots[0])
                                : sizeof(gpu_lens_plain_slots) / sizeof(gpu_lens_plain_slots[0]);
    append(out, 0, program, words);
    for (uint32_t i = 0; i < count; ++i)
        out[slots[i][0]] = k[slots[i][1]];
    return words;
}

static uint32_t lens_mix(uint32_t a, uint32_t b, uint32_t t)
{
    return (a * (256u - t) + b * t) >> 8;
}

uint32_t render_lens_expect(const render_op_t *op, uint32_t red, uint32_t green, uint32_t blue, uint32_t cover,
                            uint32_t target)
{
    int32_t r = (int32_t)(red >> 16 & 0xFFu), g = (int32_t)(green >> 8 & 0xFFu), b = (int32_t)(blue & 0xFFu);
    int32_t sat = (int32_t)clamp_u32(op->saturation, RENDER_LENS_SATURATION_MAX);
    if (sat != 256)
    {
        int32_t grey = (r * 77 + g * 150 + b * 29) >> 8;
        int32_t c[3] = {r, g, b};
        for (unsigned k = 0; k < 3; ++k)
        {
            int32_t v = grey + (c[k] - grey) * sat / 256;
            c[k] = v < 0 ? 0 : v > 255 ? 255 : v;
        }
        r = c[0], g = c[1], b = c[2];
    }
    uint32_t t = clamp_u32(op->tint_amount, 256u);
    uint32_t cr = lens_mix((uint32_t)r, op->tint >> 16 & 0xFFu, t), cg = lens_mix((uint32_t)g, op->tint >> 8 & 0xFFu, t),
             cb = lens_mix((uint32_t)b, op->tint & 0xFFu, t);
    cover &= 0xFFu;
    uint32_t c = cover + (cover >> 7);
    /* the target's alpha byte stays (its write is off) */
    return (target & 0xFF000000u) | lens_mix(target >> 16 & 0xFFu, cr, c) << 16 | lens_mix(target >> 8 & 0xFFu, cg, c) << 8 |
           lens_mix(target & 0xFFu, cb, c);
}

static void load_lens(const render_t *render, const render_op_t *op)
{
    static uint32_t program[RENDER_LENS_PROGRAM_BYTES / 4u];
    uint32_t words = render_lens_program(op, program);
    put_state(render->accel->ops, RENDER_LENS_PROGRAM, program, words);
}

static void load_blur(render_t *render, bool columns, uint32_t radius)
{
    static uint32_t program[RENDER_BLUR_PROGRAM_BYTES / 4u];
    if (render->blur_loaded[columns] == radius)
        return;
    uint32_t words = render_blur_program(radius, columns, program);
    put_state(render->accel->ops, RENDER_BLUR_PROGRAMS + (columns ? RENDER_BLUR_PROGRAM_BYTES : 0u), program, words);
    render->blur_loaded[columns] = (uint8_t)radius;
}

/* ------------------------------------------------------------------ fixed states */

static void put_programs_and_states(const accel_ops_t *ops)
{
    for (uint32_t at = 0; at < RENDER_SLOTS; at += 4u)
        *state_dword(ops, at) = 0;
    put_state(ops, RENDER_SF_PROGRAM, gpu_sf_program, sizeof(gpu_sf_program) / 4u);
    put_state(ops, RENDER_PS_PROGRAM, gpu_ps_program, sizeof(gpu_ps_program) / 4u);

    /* VS: off (vertices pass through); the URB entries it hands on */
    uint32_t vs[7] = {0, 0, 0, 0, (URB_VS_ENTRIES >> 2) << 11 | 0u << 19, 0, 1u << 1 /* vertex cache off */};
    put_state(ops, RENDER_VS_STATE, vs, 7);

    /* SF: 16 registers, the texture coordinates are the second row of each vertex's entry,
       no culling, pixel centres at +0.5 */
    uint32_t sf[8] = {RENDER_SF_PROGRAM | 0u << 1, 0, 0, 3u | 1u << 4 | 1u << 11,
                      URB_SF_ENTRIES << 11 | 1u << 19 | (SF_THREADS - 1u) << 25, 0,
                      8u << 9 | 8u << 13 | 1u << 29, 0};
    put_state(ops, RENDER_SF_STATE, sf, 8);

    /* samplers: clamped to the edge, OpenGL LOD clamping, the legacy border colour */
    for (unsigned linear = 0; linear < 2; ++linear)
    {
        uint32_t filter = linear ? FILTER_LINEAR : FILTER_NEAREST;
        uint32_t sampler[4] = {filter << 14 | filter << 17 | 1u << 28 | 1u << 29,
                               WRAP_CLAMP | WRAP_CLAMP << 3 | WRAP_CLAMP << 6, RENDER_BORDER, 0};
        put_state(ops, linear ? RENDER_SAMPLER_LINEAR : RENDER_SAMPLER_NEAREST, sampler, 4);
    }
    /* the lens samples its map through a second sampler right after the bilinear one */
    uint32_t nearest[4] = {FILTER_NEAREST << 14 | FILTER_NEAREST << 17 | 1u << 28 | 1u << 29,
                           WRAP_CLAMP | WRAP_CLAMP << 3 | WRAP_CLAMP << 6, RENDER_BORDER, 0};
    put_state(ops, RENDER_SAMPLER_NEAREST_2, nearest, 4);
    uint32_t border[4] = {0, 0, 0, 0};
    put_state(ops, RENDER_BORDER, border, 4);

    /* WM: 32 registers, the payload from g3, one sampler, 16 pixels per thread */
    for (unsigned linear = 0; linear < 2; ++linear)
    {
        uint32_t wm[11] = {RENDER_PS_PROGRAM | 1u << 1, 0, 0, 3u | 0u << 4 | 2u << 11,
                           (linear ? RENDER_SAMPLER_LINEAR : RENDER_SAMPLER_NEAREST) | 1u << 2,
                           1u << 1 | 1u << 18 | 1u << 19 | (WM_THREADS - 1u) << 25, 0, 0, 0, 0, 0};
        put_state(ops, linear ? RENDER_WM_LINEAR : RENDER_WM_NEAREST, wm, 11);
    }
    /* the blurs: 64 registers (the sums in g40 .. g47), bilinear */
    for (unsigned columns = 0; columns < 2; ++columns)
    {
        uint32_t wm[11] = {(RENDER_BLUR_PROGRAMS + columns * RENDER_BLUR_PROGRAM_BYTES) | 3u << 1, 0, 0,
                           3u | 0u << 4 | 2u << 11, RENDER_SAMPLER_LINEAR | 1u << 2,
                           1u << 1 | 1u << 18 | 1u << 19 | (WM_THREADS - 1u) << 25, 0, 0, 0, 0, 0};
        put_state(ops, RENDER_WM_BLUR + columns * 64u, wm, 11);
    }
    /* the lens: 64 registers, two samplers (bilinear, then the nearest for the map) */
    uint32_t lens_wm[11] = {RENDER_LENS_PROGRAM | 3u << 1, 0, 0, 3u | 0u << 4 | 2u << 11, RENDER_SAMPLER_LINEAR | 1u << 2,
                            1u << 1 | 1u << 18 | 1u << 19 | (WM_THREADS - 1u) << 25, 0, 0, 0, 0, 0};
    put_state(ops, RENDER_WM_LENS, lens_wm, 11);

    uint32_t viewport[2] = {FLOAT_MINUS_1E35, FLOAT_1E35};
    put_state(ops, RENDER_CC_VIEWPORT, viewport, 2);

    /* CC: one per mode; blending adds src * factor and dst * factor, clamped to [0, 1] */
    /* RENDER_KEEP uses RENDER_OVER's */
    static const uint8_t factors[RENDER_LENS + 1u][2] = {
        {BLEND_ONE, 0}, {BLEND_SRC_ALPHA, BLEND_INV_SRC_ALPHA}, {BLEND_ONE, BLEND_INV_SRC_ALPHA},
        {BLEND_CONST_ALPHA, BLEND_INV_CONST_ALPHA}, {BLEND_CONST_COLOR, BLEND_ZERO}, {BLEND_ZERO, BLEND_INV_SRC_COLOR},
        {BLEND_INV_SRC_ALPHA, BLEND_SRC_ALPHA}, {BLEND_ONE, 0}, {BLEND_ONE, 0}, {BLEND_SRC_ALPHA, BLEND_INV_SRC_ALPHA}};
    for (unsigned mode = 0; mode <= RENDER_LENS; ++mode)
    {
        bool blend = mode != RENDER_COPY && !blur_mode((uint8_t)mode);
        uint32_t cc[8] = {0, 0, 0, blend ? 1u << 12 : 0u, RENDER_CC_VIEWPORT, 0,
                          blend ? 1u | 1u << 1 | (uint32_t)factors[mode][1] << 19 | (uint32_t)factors[mode][0] << 24 : 0u,
                          0};
        put_state(ops, RENDER_CC_STATE + mode * 64u, cc, 8);
    }
}

int render_start(render_t *render, accel_t *accel)
{
    uint32_t off = render->modes_off;
    *render = (render_t){.accel = accel, .modes_off = off}; /* no blur program loaded */
    if (!accel || !accel->ready || !accel->ops)
        return render->error = RENDER_NOT_READY;
    put_programs_and_states(accel->ops);
    render->ready = true;
    return RENDER_OK;
}

/* ------------------------------------------------------------------ batches */

static bool surface_ok(const render_surface_t *s)
{
    return s->width && s->height && s->width <= RENDER_SIZE_LIMIT && s->height <= RENDER_SIZE_LIMIT &&
           s->pitch >= s->width * 4u && s->pitch <= RENDER_PITCH_LIMIT && !(s->pitch % 4u) && !(s->gtt % 4u);
}

/* The bytes [first, end) a surface takes */
static void surface_span(const render_surface_t *s, uint64_t *first, uint64_t *end)
{
    *first = s->gtt;
    *end = (uint64_t)s->gtt + (uint64_t)(s->height - 1u) * s->pitch + (uint64_t)s->width * 4u;
}

static bool target_allowed(const accel_ops_t *ops, const render_surface_t *s)
{
    if (!surface_ok(s))
        return false;
    uint64_t first, end;
    surface_span(s, &first, &end);
    if (first >= ops->low && end <= ops->high)
        return true;
    return ops->writable && end <= 0xFFFFFFFFull && ops->writable(ops->context, (uint32_t)first, (uint32_t)end);
}

static bool source_allowed(const accel_ops_t *ops, const render_surface_t *s)
{
    if (!surface_ok(s))
        return false;
    uint64_t first, end;
    surface_span(s, &first, &end);
    if (first >= ops->low && end <= ops->high)
        return true;
    return ops->readable && end <= 0xFFFFFFFFull && ops->readable(ops->context, (uint32_t)first, (uint32_t)end);
}

static bool overlaps(const render_surface_t *a, const render_surface_t *b)
{
    uint64_t a0, a1, b0, b1;
    surface_span(a, &a0, &a1);
    surface_span(b, &b0, &b1);
    return a0 < b1 && b0 < a1;
}

static bool coordinate(int32_t v)
{
    return v >= -16384 && v <= 16383;
}

/* The part of the rectangle that is drawn: inside the clip and the target; false when none */
static bool visible(const render_op_t *op, const render_surface_t *target, int32_t *x0, int32_t *y0, int32_t *x1,
                    int32_t *y1)
{
    int64_t left = op->x, top = op->y, right = (int64_t)op->x + op->w, bottom = (int64_t)op->y + op->h;
    if (op->clipped)
    {
        left = left > op->cx ? left : op->cx;
        top = top > op->cy ? top : op->cy;
        int64_t cr = (int64_t)op->cx + op->cw, cb = (int64_t)op->cy + op->ch;
        right = right < cr ? right : cr;
        bottom = bottom < cb ? bottom : cb;
    }
    left = left > 0 ? left : 0;
    top = top > 0 ? top : 0;
    right = right < (int64_t)target->width ? right : (int64_t)target->width;
    bottom = bottom < (int64_t)target->height ? bottom : (int64_t)target->height;
    if (right <= left || bottom <= top)
        return false;
    *x0 = (int32_t)left;
    *y0 = (int32_t)top;
    *x1 = (int32_t)right;
    *y1 = (int32_t)bottom;
    return true;
}

static bool op_ok(const render_op_t *op)
{
    if (op->mode >= RENDER_MODES || op->w <= 0 || op->h <= 0 || !coordinate(op->x) || !coordinate(op->y) ||
        !coordinate(op->x + op->w) || !coordinate(op->y + op->h))
        return false;
    if (op->solid)
        return !blur_mode(op->mode) && op->mode != RENDER_LENS;
    if (blur_mode(op->mode) && (op->sw != op->w || op->sh != op->h || !op->alpha || op->alpha > RENDER_BLUR_MAX))
        return false;
    if (op->mode == RENDER_LENS &&
        (op->map.width != (uint32_t)op->w || op->map.height != (uint32_t)op->h || op->tint_amount > 256u ||
         op->saturation > RENDER_LENS_SATURATION_MAX || op->dispersion > 256u ||
         /* the program's constants are ratios of numbers below 2^31 */
         (uint64_t)op->w * op->source.width * 4u * RENDER_LENS_UNIT >= 1ull << 31 ||
         (uint64_t)op->h * op->source.height * 4u * RENDER_LENS_UNIT >= 1ull << 31))
        return false;
    uint64_t unit = op->mode == RENDER_LENS ? RENDER_LENS_UNIT : 1u;
    return op->sw > 0 && op->sh > 0 && op->sx >= 0 && op->sy >= 0 &&
           (uint64_t)op->sx + (uint64_t)op->sw <= (uint64_t)op->source.width * unit &&
           (uint64_t)op->sy + (uint64_t)op->sh <= (uint64_t)op->source.height * unit;
}

static void surface_state(uint32_t out[6], const render_surface_t *s)
{
    out[0] = SURFACE_2D << 29 | FORMAT_B8G8R8A8_UNORM << 18 | 1u << 13; /* colour blending on */
    out[1] = s->gtt;
    out[2] = (s->height - 1u) << 19 | (s->width - 1u) << 6;
    out[3] = (s->pitch - 1u) << 3;
    out[4] = 0;
    out[5] = 0;
}

typedef struct
{
    uint32_t *out;
    uint32_t used, limit;
    bool full;
} writer_t;

static void put(writer_t *w, uint32_t value)
{
    if (w->used < w->limit)
        w->out[w->used++] = value;
    else
        w->full = true;
}

static void align(writer_t *w, uint32_t dwords)
{
    while (w->used % dwords)
        put(w, MI_NOOP);
}

static void put_urb(writer_t *w)
{
    align(w, 4); /* URB_FENCE must not cross a cache line */
    put(w, URB_FENCE | 1u << 13 | 1u << 11 | 1u << 10 | 1u << 9 | 1u << 8 | 1u);
    put(w, URB_VS_END << 20 | URB_VS_END << 10 | URB_VS_END);
    put(w, URB_SF_END << 20 | URB_SF_END);
    put(w, CS_URB_STATE);
    put(w, 0);
}

uint32_t render_build(render_t *render, const render_surface_t *target, const render_op_t *ops, uint32_t count,
                      int *error)
{
    *error = RENDER_OK;
    if (!render->ready || !render->accel || !render->accel->ready)
        return refuse(error, RENDER_NOT_READY);
    const accel_ops_t *aops = render->accel->ops;
    if (!count || count > RENDER_OPS)
        return refuse(error, RENDER_BAD_OP);
    if (!target_allowed(aops, target))
        return refuse(error, RENDER_BAD_TARGET);
    for (uint32_t i = 0; i < count; ++i)
    {
        if (!op_ok(&ops[i]) || (render->modes_off >> ops[i].mode & 1u))
            return refuse(error, RENDER_BAD_OP);
        if (!ops[i].solid && !source_allowed(aops, &ops[i].source))
            return refuse(error, RENDER_BAD_SOURCE);
        if (ops[i].mode == RENDER_LENS && !source_allowed(aops, &ops[i].map))
            return refuse(error, RENDER_BAD_SOURCE);
    }
    /* a lens reads around each pixel too, and its constants are in the program: one per batch */
    const render_op_t *lens = 0;
    for (uint32_t i = 0; i < count; ++i)
    {
        if (ops[i].mode != RENDER_LENS)
            continue;
        if (lens || overlaps(&ops[i].source, target) || overlaps(&ops[i].map, target))
            return refuse(error, RENDER_BAD_OP);
        lens = &ops[i];
    }
    if (lens)
        load_lens(render, lens);
    /* a blur reads around each pixel: never what it writes; one radius each way per batch */
    uint32_t radius[2] = {0, 0};
    for (uint32_t i = 0; i < count; ++i)
    {
        if (!blur_mode(ops[i].mode))
            continue;
        bool columns = ops[i].mode == RENDER_BLUR_COLUMNS;
        if (overlaps(&ops[i].source, target) || (radius[columns] && radius[columns] != ops[i].alpha))
            return refuse(error, RENDER_BAD_OP);
        radius[columns] = ops[i].alpha;
    }
    for (unsigned columns = 0; columns < 2; ++columns)
        if (radius[columns])
            load_blur(render, columns != 0, radius[columns]);
    uint32_t state_gtt = aops->area_gtt + ACCEL_STATE_OFFSET;

    /* per rectangle: binding table, surface states, the colour pixel, the vertices */
    for (uint32_t i = 0; i < count; ++i)
    {
        const render_op_t *op = &ops[i];
        uint32_t slot = RENDER_SLOTS + i * RENDER_SLOT;
        render_surface_t source = op->source;
        uint32_t u0, v0, u1, v1;
        int32_t ex0, ey0, ex1, ey1;
        shown[i] = visible(op, target, &ex0, &ey0, &ex1, &ey1);
        if (!shown[i])
            continue; /* nothing to draw: no primitive either */
        if (op->solid)
        {
            *state_dword(aops, slot + 96u) = op->color;
            source = (render_surface_t){.gtt = state_gtt + slot + 96u, .pitch = 64u, .width = 1u, .height = 1u};
            u0 = v0 = u1 = v1 = FLOAT_HALF;
        }
        else
        {
            /* the source position of a target edge e: sx + (e - x) * sw / w, over the width (a
               lens's source rectangle is in 1/16 texels) */
            int64_t unit = op->mode == RENDER_LENS ? RENDER_LENS_UNIT : 1;
            int64_t across = (int64_t)op->w * source.width * unit, down = (int64_t)op->h * source.height * unit;
            u0 = render_float_ratio((int64_t)op->sx * op->w + (int64_t)(ex0 - op->x) * op->sw, across);
            u1 = render_float_ratio((int64_t)op->sx * op->w + (int64_t)(ex1 - op->x) * op->sw, across);
            v0 = render_float_ratio((int64_t)op->sy * op->h + (int64_t)(ey0 - op->y) * op->sh, down);
            v1 = render_float_ratio((int64_t)op->sy * op->h + (int64_t)(ey1 - op->y) * op->sh, down);
        }
        bool lens_op = op->mode == RENDER_LENS;
        uint32_t table[8] = {slot + 32u, slot + 64u, lens_op ? slot + 96u : 0u, 0, 0, 0, 0, 0};
        put_state(aops, slot, table, 8);
        uint32_t words[6];
        surface_state(words, target);
        if (lens_op || op->mode == RENDER_KEEP)
            words[0] |= SURFACE_NO_ALPHA_WRITE; /* the alpha byte keeps what it says (windows' clearness) */
        put_state(aops, slot + 32u, words, 6);
        surface_state(words, &source);
        put_state(aops, slot + 64u, words, 6);
        if (lens_op)
        {
            surface_state(words, &op->map);
            put_state(aops, slot + 96u, words, 6);
        }
        /* RECTLIST: bottom right, bottom left, top left */
        uint32_t x0 = (uint32_t)ex0, y0 = (uint32_t)ey0, x1 = (uint32_t)ex1, y1 = (uint32_t)ey1;
        uint32_t vertices[9] = {y1 << 16 | x1, u1, v1, y1 << 16 | x0, u0, v1, y0 << 16 | x0, u0, v0};
        put_state(aops, RENDER_VERTICES + i * 3u * RENDER_VERTEX_BYTES, vertices, 9);
    }

    writer_t w = {.out = batch, .limit = RENDER_BATCH_BYTES / 4u};
    put(&w, MI_FLUSH_INVALIDATE);
    put(&w, PIPELINE_SELECT_3D);
    put(&w, STATE_BASE_ADDRESS | 6u);
    put(&w, state_gtt | BASE_MODIFY); /* general */
    put(&w, state_gtt | BASE_MODIFY); /* surface */
    put(&w, 0);                       /* media */
    put(&w, state_gtt | BASE_MODIFY); /* instruction */
    put(&w, BASE_MODIFY);             /* general upper bound: none */
    put(&w, 0);                       /* media upper bound */
    put(&w, BASE_MODIFY);             /* instruction upper bound: none */
    put(&w, STATE_SIP);
    put(&w, 0);
    put(&w, DEPTH_BUFFER | 4u);
    put(&w, SURFACE_NULL << 29 | DEPTH_D32_FLOAT << 18);
    for (unsigned k = 0; k < 4; ++k)
        put(&w, 0);
    put(&w, CLEAR_PARAMS);
    put(&w, 0);
    put(&w, DRAWING_RECTANGLE | 2u);
    put(&w, 0);
    put(&w, (target->height - 1u) << 16 | (target->width - 1u));
    put(&w, 0);
    /* vertex elements: a zero header, x y (two int16 as floats, 1, 1), u v (two floats, 0, 0) */
    put(&w, VERTEX_ELEMENTS | 5u);
    put(&w, 1u << 26 | FORMAT_R32G32B32A32_FLOAT << 16 | 0u);
    put(&w, VF_STORE_0 << 28 | VF_STORE_0 << 24 | VF_STORE_0 << 20 | VF_STORE_0 << 16);
    put(&w, 1u << 26 | FORMAT_R16G16_SSCALED << 16 | 0u);
    put(&w, VF_STORE_SRC << 28 | VF_STORE_SRC << 24 | VF_STORE_1_FLT << 20 | VF_STORE_1_FLT << 16);
    put(&w, 1u << 26 | FORMAT_R32G32_FLOAT << 16 | 4u);
    put(&w, VF_STORE_SRC << 28 | VF_STORE_SRC << 24 | VF_STORE_0 << 20 | VF_STORE_0 << 16);
    put(&w, VERTEX_BUFFERS | 3u);
    put(&w, 0u << 27 | RENDER_VERTEX_BYTES);
    put(&w, state_gtt + RENDER_VERTICES);
    put(&w, state_gtt + RENDER_VERTICES + RENDER_OPS * 3u * RENDER_VERTEX_BYTES - 1u); /* the last byte */
    put(&w, 0);

    uint32_t pointers = ~0u; /* the WM and CC states the pipeline points at */
    for (uint32_t i = 0; i < count; ++i)
    {
        const render_op_t *op = &ops[i];
        if (!shown[i])
            continue;
        uint32_t wm = blur_mode(op->mode)          ? RENDER_WM_BLUR + (op->mode == RENDER_BLUR_COLUMNS ? 64u : 0u)
                      : op->mode == RENDER_LENS  ? RENDER_WM_LENS
                      : op->linear && !op->solid ? RENDER_WM_LINEAR
                                                 : RENDER_WM_NEAREST;
        uint32_t cc = RENDER_CC_STATE + (op->mode == RENDER_KEEP ? (uint32_t)RENDER_OVER : op->mode) * 64u;
        if (pointers != (wm << 16 | cc))
        {
            pointers = wm << 16 | cc;
            put(&w, PIPELINED_POINTERS | 5u);
            put(&w, RENDER_VS_STATE);
            put(&w, 0); /* GS off */
            put(&w, 0); /* clipper off */
            put(&w, RENDER_SF_STATE);
            put(&w, wm);
            put(&w, cc);
            put_urb(&w); /* the URB fence follows a change of the pipelined pointers */
        }
        if (op->mode == RENDER_FADE)
        {
            put(&w, BLEND_CONSTANT_COLOR | 3u);
            put(&w, 0);
            put(&w, 0);
            put(&w, 0);
            put(&w, render_float_ratio(op->alpha, 255));
        }
        else if (op->mode == RENDER_TINT)
        {
            put(&w, BLEND_CONSTANT_COLOR | 3u); /* red, green, blue, alpha */
            put(&w, render_float_ratio(op->color >> 16 & 0xFFu, 255));
            put(&w, render_float_ratio(op->color >> 8 & 0xFFu, 255));
            put(&w, render_float_ratio(op->color & 0xFFu, 255));
            put(&w, render_float_ratio(op->color >> 24, 255));
        }
        if (!op->solid && overlaps(&op->source, target))
            put(&w, MI_FLUSH); /* what was drawn reaches memory before the sampler reads it */
        put(&w, BINDING_TABLE_POINTERS | 4u);
        put(&w, 0);
        put(&w, 0);
        put(&w, 0);
        put(&w, 0);
        put(&w, RENDER_SLOTS + i * RENDER_SLOT);
        put(&w, PRIMITIVE | PRIMITIVE_RECTLIST | 4u);
        put(&w, 3);      /* vertices */
        put(&w, i * 3u); /* the first one */
        put(&w, 1);      /* one instance */
        put(&w, 0);
        put(&w, 0);
    }
    put(&w, MI_FLUSH);
    if (w.used % 2u == 0)
        put(&w, MI_NOOP);
    put(&w, MI_BATCH_BUFFER_END); /* the batch ends on a whole qword */
    if (w.full)
        return refuse(error, RENDER_BAD_OP);
    return w.used;
}

int render_draw(render_t *render, const render_surface_t *target, const render_op_t *ops, uint32_t count,
                uint32_t ms)
{
    int error;
    uint32_t n = render_build(render, target, ops, count, &error);
    if (!n)
    {
        render->error = (uint32_t)error;
        return error;
    }
    const accel_ops_t *aops = render->accel->ops;
    put_state(aops, RENDER_BATCH, batch, n);
    uint32_t start[4] = {MI_FLUSH_INVALIDATE, MI_BATCH_BUFFER_START, aops->area_gtt + ACCEL_STATE_OFFSET + RENDER_BATCH,
                         MI_NOOP};
    __sync_synchronize();
    uint32_t seqno = accel_submit(render->accel, start, 4);
    if (!seqno)
    {
        render->error = RENDER_SUBMIT;
        return RENDER_SUBMIT;
    }
    if (accel_wait(render->accel, seqno, ms) != ACCEL_OK)
    {
        render->ready = false;
        render->error = RENDER_HANG;
        return RENDER_HANG;
    }
    return RENDER_OK;
}

/* ------------------------------------------------------------------ self-test */

#define TEST_BACK 0xFF203040u
#define TEST_TOLERANCE 2u

static uint32_t pattern(uint32_t x, uint32_t y)
{
    uint32_t alpha = (x * 7u + y * 3u) & 0xFFu;
    return alpha << 24 | ((x * 5u) & 0xFFu) << 16 | ((y * 9u) & 0xFFu) << 8 | ((x ^ y) & 0xFFu);
}

static bool near(uint32_t got, uint32_t want)
{
    for (unsigned shift = 0; shift < 32; shift += 8)
    {
        uint32_t a = got >> shift & 0xFFu, b = want >> shift & 0xFFu;
        if ((a > b ? a - b : b - a) > TEST_TOLERANCE)
            return false;
    }
    return true;
}

typedef struct
{
    render_t *render;
    const accel_ops_t *ops;
    uint32_t source_at, target_at; /* offsets in the area */
} test_t;

static uint32_t target_pixel(const test_t *t, uint32_t x, uint32_t y)
{
    return *(volatile uint32_t *)(t->ops->area + t->target_at + y * ACCEL_SQUARE_PITCH + x * 4u);
}

static bool expect(test_t *t, uint32_t check, uint32_t x, uint32_t y, uint32_t want)
{
    uint32_t got = target_pixel(t, x, y);
    if (near(got, want))
        return true;
    render_t *r = t->render;
    r->failed_check = check;
    r->failed_x = x;
    r->failed_y = y;
    r->failed_got = got;
    r->failed_want = want;
    return false;
}

static int test_fail(render_t *render, int error)
{
    render->error = (uint32_t)error;
    render->ready = false;
    return error;
}

/* Blocks of a few sizes in each channel: what a blur must soften */
static uint32_t blocks(uint32_t x, uint32_t y)
{
    uint32_t red = (x >> 3 ^ y >> 3) & 1u ? 0xC8u : 0x10u, green = (y >> 2) & 1u ? 0xF0u : 0x20u;
    uint32_t blue = ((x + y) >> 4) & 1u ? 0x30u : 0xA0u, alpha = (x >> 5) & 1u ? 0xFFu : 0x40u;
    return alpha << 24 | red << 16 | green << 8 | blue;
}

typedef struct
{
    int32_t x, y, step_x, step_y, size;
} line_t;

static uint32_t blocks_along(const void *context, int32_t d)
{
    const line_t *l = context;
    int32_t x = l->x + d * l->step_x, y = l->y + d * l->step_y;
    x = x < 0 ? 0 : x >= l->size ? l->size - 1 : x;
    y = y < 0 ? 0 : y >= l->size ? l->size - 1 : y;
    return blocks((uint32_t)x, (uint32_t)y);
}

#define BLUR_TOLERANCE 4u /* the sampler places a sample between two texels to 1/64 pixel */

/* 10: a blur along the rows (radius 3) and one down the columns (radius 5) of blocks, near the
   source's edge too; when one is wrong both blurs are only turned off */
static int blur_test(test_t *t, const render_surface_t *source, const render_surface_t *target)
{
    render_t *render = t->render;
    const uint32_t blur_off = 1u << RENDER_BLUR_ROWS | 1u << RENDER_BLUR_COLUMNS;
    if ((render->modes_off & blur_off) == blur_off)
        return RENDER_OK;
    for (uint32_t y = 0; y < ACCEL_SQUARE; ++y)
        for (uint32_t x = 0; x < ACCEL_SQUARE; ++x)
            *(volatile uint32_t *)(t->ops->area + t->source_at + y * ACCEL_SQUARE_PITCH + x * 4u) = blocks(x, y);
    render_op_t blurs[2] = {
        {.mode = RENDER_BLUR_ROWS, .alpha = 3, .x = 20, .y = 300, .w = 120, .h = 30, .source = *source, .sx = 0,
         .sy = 40, .sw = 120, .sh = 30},
        {.mode = RENDER_BLUR_COLUMNS, .alpha = 5, .x = 200, .y = 300, .w = 70, .h = 100, .source = *source, .sx = 90,
         .sy = 0, .sw = 70, .sh = 100},
    };
    int error = render_draw(render, target, blurs, 2, 100);
    if (error)
        return test_fail(render, error);
    for (unsigned k = 0; k < 2; ++k)
    {
        const render_op_t *op = &blurs[k];
        bool columns = op->mode == RENDER_BLUR_COLUMNS;
        for (int32_t y = op->y; y < op->y + op->h; y += 2)
            for (int32_t x = op->x; x < op->x + op->w; ++x)
            {
                line_t l = {op->sx + x - op->x, op->sy + y - op->y, columns ? 0 : 1, columns ? 1 : 0, ACCEL_SQUARE};
                uint32_t want = render_blur_expect(op->alpha, blocks_along, &l), got = target_pixel(t, (uint32_t)x, (uint32_t)y);
                bool good = true;
                for (unsigned shift = 0; shift < 32 && good; shift += 8)
                {
                    uint32_t a = got >> shift & 0xFFu, b = want >> shift & 0xFFu;
                    good = (a > b ? a - b : b - a) <= BLUR_TOLERANCE;
                }
                if (!good)
                {
                    render->modes_off |= blur_off;
                    render->extra_x = (uint32_t)x;
                    render->extra_y = (uint32_t)y;
                    render->extra_got = got;
                    render->extra_want = want;
                    return RENDER_OK;
                }
            }
    }
    return RENDER_OK;
}

/* Slopes up and down in each channel, 8 to 16 levels a pixel and never a jump: a sample a
   quarter pixel off shows, the sampler's 1/64 pixel hardly */
static uint32_t wave(uint32_t v)
{
    v %= 510u;
    return v < 255u ? v : 510u - v;
}

static uint32_t smooth(uint32_t x, uint32_t y)
{
    return 0xFFu << 24 | wave(x * 16u) << 16 | wave(y * 12u) << 8 | wave((x + y) * 8u);
}

/* How far the test lens moves a pixel's sample: whole pixels (-8, -4, 0, 4, 8), so that with
   dispersion of 1/4 too every sample falls on a texel's centre */
static int32_t lens_move(uint32_t i, uint32_t j, bool down)
{
    uint32_t k = down ? (i * 3u + j * 5u) % 5u : (i * 7u + j * 3u) % 5u;
    return ((int32_t)k - 2) * 4;
}

static uint32_t lens_cover(uint32_t i, uint32_t j)
{
    return i == 0 ? 0u : i == 1 ? 128u : j == 0 ? 64u : 255u;
}

static uint32_t smooth_at(int32_t x, int32_t y, int32_t height)
{
    x = x < 0 ? 0 : x >= (int32_t)ACCEL_SQUARE ? (int32_t)ACCEL_SQUARE - 1 : x;
    y = y < 0 ? 0 : y >= height ? height - 1 : y;
    return smooth((uint32_t)x, (uint32_t)y);
}

#define LENS_TOLERANCE 3u /* rounding: the processor's glass works in integers, the EU in floats */
#define LENS_MAP_ROW 420u

/* 11: two lenses (without and with dispersion) over the smooth slope, with saturation and a
   tint, a map whose cover has a soft edge; the target's alpha must stay. One that is wrong
   only turns the lens off. */
static int lens_test(test_t *t, const render_surface_t *target)
{
    render_t *render = t->render;
    if (render->modes_off >> RENDER_LENS & 1u)
        return RENDER_OK;
    const accel_ops_t *ops = t->ops;
    const uint32_t w = 96u, h = 64u;
    for (uint32_t y = 0; y < LENS_MAP_ROW; ++y)
        for (uint32_t x = 0; x < ACCEL_SQUARE; ++x)
            *(volatile uint32_t *)(ops->area + t->source_at + y * ACCEL_SQUARE_PITCH + x * 4u) = smooth(x, y);
    for (uint32_t j = 0; j < h; ++j)
        for (uint32_t i = 0; i < w; ++i)
            *(volatile uint32_t *)(ops->area + t->source_at + (LENS_MAP_ROW + j) * ACCEL_SQUARE_PITCH + i * 4u) =
                RENDER_LENS_PIXEL(lens_move(i, j, false) * 4, lens_move(i, j, true) * 4, lens_cover(i, j));
    render_surface_t source = {ops->area_gtt + t->source_at, ACCEL_SQUARE_PITCH, ACCEL_SQUARE, LENS_MAP_ROW};
    render_surface_t map = {ops->area_gtt + t->source_at + LENS_MAP_ROW * ACCEL_SQUARE_PITCH, ACCEL_SQUARE_PITCH, w, h};
    for (unsigned k = 0; k < 2; ++k)
    {
        const int32_t unit = RENDER_LENS_UNIT;
        render_op_t lens = {.mode = RENDER_LENS, .linear = true, .x = 20 + 130 * (int32_t)k, .y = (int32_t)LENS_MAP_ROW,
                            .w = (int32_t)w, .h = (int32_t)h, .source = source, .sx = 40 * unit, .sy = 60 * unit,
                            .sw = (int32_t)w * unit, .sh = (int32_t)h * unit, .map = map, .tint = 0x204060u, .tint_amount = 64, .saturation = 320,
                            .dispersion = k ? 64u : 0u};
        int error = render_draw(render, target, &lens, 1, 100);
        if (error)
            return test_fail(render, error);
        for (uint32_t j = 0; j < h; ++j)
            for (uint32_t i = 0; i < w; ++i)
            {
                int32_t dx = lens_move(i, j, false), dy = lens_move(i, j, true);
                int32_t x = 40 + (int32_t)i, y = 60 + (int32_t)j, height = (int32_t)LENS_MAP_ROW;
                uint32_t green = smooth_at(x + dx, y + dy, height), red = green, blue = green;
                if (k)
                {
                    red = smooth_at(x + dx * 5 / 4, y + dy * 5 / 4, height);
                    blue = smooth_at(x + dx * 3 / 4, y + dy * 3 / 4, height);
                }
                uint32_t want = render_lens_expect(&lens, red, green, blue, lens_cover(i, j), TEST_BACK);
                uint32_t got = target_pixel(t, (uint32_t)lens.x + i, LENS_MAP_ROW + j);
                bool good = true;
                for (unsigned shift = 0; shift < 32 && good; shift += 8)
                {
                    uint32_t a = got >> shift & 0xFFu, b = want >> shift & 0xFFu;
                    good = (a > b ? a - b : b - a) <= LENS_TOLERANCE;
                }
                if (!good)
                {
                    render->modes_off |= 1u << RENDER_LENS;
                    render->extra_x = (uint32_t)lens.x + i;
                    render->extra_y = LENS_MAP_ROW + j;
                    render->extra_got = got;
                    render->extra_want = want;
                    return RENDER_OK;
                }
            }
    }
    return RENDER_OK;
}

int render_self_test(render_t *render)
{
    if (!render->ready)
        return test_fail(render, RENDER_NOT_READY);
    const accel_ops_t *ops = render->accel->ops;
    test_t t = {.render = render, .ops = ops, .source_at = ACCEL_SCRATCH_OFFSET,
                .target_at = ACCEL_SCRATCH_OFFSET + ACCEL_SQUARE_BYTES};
    render_surface_t source = {ops->area_gtt + t.source_at, ACCEL_SQUARE_PITCH, ACCEL_SQUARE, ACCEL_SQUARE};
    render_surface_t target = {ops->area_gtt + t.target_at, ACCEL_SQUARE_PITCH, ACCEL_SQUARE, ACCEL_SQUARE};
    for (uint32_t y = 0; y < ACCEL_SQUARE; ++y)
        for (uint32_t x = 0; x < ACCEL_SQUARE; ++x)
            *(volatile uint32_t *)(ops->area + t.source_at + y * ACCEL_SQUARE_PITCH + x * 4u) = pattern(x, y);

    /* 1: eight solid fills of the whole target, timed; the last one stays */
    render_op_t fills[8];
    for (unsigned i = 0; i < 8; ++i)
        fills[i] = (render_op_t){.mode = RENDER_COPY, .solid = true, .color = i == 7 ? TEST_BACK : 0xFF000000u | i * 0x111111u,
                                 .x = 0, .y = 0, .w = ACCEL_SQUARE, .h = ACCEL_SQUARE};
    uint64_t begin = ops->cycles(ops->context);
    int error = render_draw(render, &target, fills, 8, 200);
    if (error)
        return test_fail(render, error);
    uint64_t micro = (ops->cycles(ops->context) - begin) * 1000u / (ops->cycles_per_ms ? ops->cycles_per_ms : 1u);
    render->fill_mbps = (uint32_t)(8u * (uint64_t)ACCEL_SQUARE_BYTES / (micro ? micro : 1u));
    for (uint32_t y = 0; y < ACCEL_SQUARE; y += 13u)
        for (uint32_t x = 0; x < ACCEL_SQUARE; x += 11u)
            if (!expect(&t, 1, x, y, TEST_BACK))
                return test_fail(render, RENDER_WRONG);

    /* 2..7: one rectangle of each kind, side by side */
    render_op_t ops2[6] = {
        /* 2: a copy, 1:1 */
        {.mode = RENDER_COPY, .x = 10, .y = 10, .w = 100, .h = 60, .source = source, .sx = 30, .sy = 40, .sw = 100, .sh = 60},
        /* 3: pixels with their own alpha */
        {.mode = RENDER_OVER, .x = 130, .y = 10, .w = 100, .h = 60, .source = source, .sx = 0, .sy = 0, .sw = 100, .sh = 60},
        /* 4: one alpha for all */
        {.mode = RENDER_FADE, .alpha = 100, .x = 250, .y = 10, .w = 100, .h = 60, .source = source, .sx = 5, .sy = 7, .sw = 100, .sh = 60},
        /* 5: premultiplied */
        {.mode = RENDER_PREMUL, .x = 370, .y = 10, .w = 100, .h = 60, .source = source, .sx = 9, .sy = 3, .sw = 100, .sh = 60},
        /* 6: a translucent solid colour */
        {.mode = RENDER_OVER, .solid = true, .color = 0x80FF8000u, .x = 10, .y = 100, .w = 100, .h = 60},
        /* 7: twice as large, the nearest pixel */
        {.mode = RENDER_COPY, .x = 130, .y = 100, .w = 128, .h = 96, .source = source, .sx = 20, .sy = 30, .sw = 64, .sh = 48},
    };
    if ((error = render_draw(render, &target, ops2, 6, 100)))
        return test_fail(render, error);
    for (unsigned k = 0; k < 6; ++k)
    {
        const render_op_t *op = &ops2[k];
        for (int32_t y = op->y - 1; y <= op->y + op->h; y += (k == 5 ? 1 : 3))
            for (int32_t x = op->x - 1; x <= op->x + op->w; ++x)
            {
                uint32_t want = TEST_BACK;
                if (x >= op->x && y >= op->y && x < op->x + op->w && y < op->y + op->h)
                {
                    uint32_t from = op->color;
                    if (!op->solid)
                    {
                        /* the pixel whose centre the target pixel's centre falls into */
                        uint32_t sx = (uint32_t)op->sx + (uint32_t)((2 * (x - op->x) + 1) * op->sw / (2 * op->w));
                        uint32_t sy = (uint32_t)op->sy + (uint32_t)((2 * (y - op->y) + 1) * op->sh / (2 * op->h));
                        from = pattern(sx, sy);
                    }
                    want = render_expect(op->mode, op->alpha, 0, from, TEST_BACK);
                }
                if (!expect(&t, 2u + k, (uint32_t)x, (uint32_t)y, want))
                    return test_fail(render, RENDER_WRONG);
            }
    }

    /* 8: bilinear filtering of a 1:1 copy samples the centres: the same pixels, up to the
       sampler's precision (on Ironlake about 1/64 pixel: where a neighbour differs a lot, as
       the pattern's alpha jumping from 249 to 0, a few levels of it come in) */
    render_op_t linear = {.mode = RENDER_COPY, .linear = true, .x = 300, .y = 300, .w = 80, .h = 50, .source = source,
                          .sx = 11, .sy = 13, .sw = 80, .sh = 50};
    if ((error = render_draw(render, &target, &linear, 1, 100)))
        return test_fail(render, error);
    for (uint32_t y = 300; y < 350; y += 2u)
        for (uint32_t x = 300; x < 380; ++x)
        {
            uint32_t sx = x - 300u + 11u, sy = y - 300u + 13u, want = pattern(sx, sy), got = target_pixel(&t, x, y);
            const uint32_t around[4] = {pattern(sx - 1u, sy), pattern(sx + 1u, sy), pattern(sx, sy - 1u), pattern(sx, sy + 1u)};
            bool good = true;
            for (unsigned shift = 0; shift < 32 && good; shift += 8)
            {
                uint32_t c = want >> shift & 0xFFu, g = got >> shift & 0xFFu, most = 0;
                for (unsigned k = 0; k < 4; ++k)
                {
                    uint32_t n = around[k] >> shift & 0xFFu, d = n > c ? n - c : c - n;
                    most = d > most ? d : most;
                }
                good = (g > c ? g - c : c - g) <= TEST_TOLERANCE + most / 32u;
            }
            if (!good)
            {
                render->failed_check = 8;
                render->failed_x = x;
                render->failed_y = y;
                render->failed_got = got;
                render->failed_want = want;
                return test_fail(render, RENDER_WRONG);
            }
        }

    /* 9: tinted, inverted, clear-over and alpha-keeping copies (the colour filters, the windows'
       own alpha, translucent drawing in windows); one that fails is only turned off */
    render_op_t extra[4] = {
        {.mode = RENDER_TINT, .color = 0xFFFFE8A0u, .x = 10, .y = 220, .w = 90, .h = 40, .source = source, .sx = 2, .sy = 5,
         .sw = 90, .sh = 40},
        {.mode = RENDER_INVERT, .x = 130, .y = 220, .w = 90, .h = 40, .source = source, .sx = 7, .sy = 1, .sw = 90, .sh = 40},
        {.mode = RENDER_CLEAR, .x = 250, .y = 220, .w = 90, .h = 40, .source = source, .sx = 3, .sy = 9, .sw = 90, .sh = 40},
        {.mode = RENDER_KEEP, .x = 370, .y = 220, .w = 90, .h = 40, .source = source, .sx = 5, .sy = 2, .sw = 90, .sh = 40},
    };
    for (unsigned k = 0; k < 4; ++k)
    {
        const render_op_t *op = &extra[k];
        if (render->modes_off >> op->mode & 1u)
            continue;
        if ((error = render_draw(render, &target, op, 1, 100)))
            return test_fail(render, error);
        for (int32_t y = op->y; y < op->y + op->h; y += 3)
            for (int32_t x = op->x; x < op->x + op->w; ++x)
            {
                uint32_t from = pattern((uint32_t)(op->sx + x - op->x), (uint32_t)(op->sy + y - op->y));
                uint32_t want = render_expect(op->mode, 0, op->color, from, TEST_BACK), got = target_pixel(&t, (uint32_t)x, (uint32_t)y);
                if (!near(got, want) && !(render->modes_off >> op->mode & 1u))
                {
                    render->modes_off |= 1u << op->mode;
                    render->extra_x = (uint32_t)x;
                    render->extra_y = (uint32_t)y;
                    render->extra_got = got;
                    render->extra_want = want;
                }
            }
    }
    if ((error = blur_test(&t, &source, &target)) != RENDER_OK)
        return error;
    return lens_test(&t, &target);
}

bool render_surface_fits(const gpu_surface_t *s, uint32_t pages)
{
    if (!s->width || !s->height || s->width > RENDER_SIZE_LIMIT || s->height > RENDER_SIZE_LIMIT || s->pitch % 4u ||
        s->offset % 4u || s->pitch < s->width * 4u || s->pitch > RENDER_PITCH_LIMIT)
        return false;
    uint64_t end = (uint64_t)s->offset + (uint64_t)(s->height - 1u) * s->pitch + (uint64_t)s->width * 4u;
    return end <= (uint64_t)pages * 4096u;
}

_Static_assert((int)GPU_COPY == (int)RENDER_COPY && (int)GPU_OVER == (int)RENDER_OVER &&
                   (int)GPU_PREMUL == (int)RENDER_PREMUL && (int)GPU_FADE == (int)RENDER_FADE &&
                   (int)GPU_TINT == (int)RENDER_TINT && (int)GPU_INVERT == (int)RENDER_INVERT &&
                   (int)GPU_OVER_CLEAR == (int)RENDER_CLEAR && (int)GPU_BLUR_ROWS == (int)RENDER_BLUR_ROWS &&
                   (int)GPU_BLUR_COLUMNS == (int)RENDER_BLUR_COLUMNS && (int)GPU_OVER_KEEP == (int)RENDER_KEEP &&
                   GPU_BLUR_MAX == RENDER_BLUR_MAX,
               "gpu_draw.h's modes are the pipeline's");

bool render_lens_from(const gpu_lens_t *in, render_op_t *out)
{
    if (in->cw < 0 || in->ch < 0 || in->tint_amount > 256u || in->saturation > GPU_LENS_SATURATION_MAX ||
        in->dispersion > 256u || in->reserved || in->w <= 0 || in->h <= 0 || in->map.width != (uint32_t)in->w ||
        in->map.height != (uint32_t)in->h)
        return false;
    *out = (render_op_t){.mode = RENDER_LENS, .linear = true, .x = in->x, .y = in->y, .w = in->w, .h = in->h,
                         .sx = in->sx, .sy = in->sy, .sw = in->sw, .sh = in->sh, .clipped = true, .cx = in->cx,
                         .cy = in->cy, .cw = in->cw, .ch = in->ch, .tint = in->tint & 0xFFFFFFu,
                         .tint_amount = in->tint_amount, .saturation = in->saturation, .dispersion = in->dispersion};
    return true;
}

bool render_op_from(const gpu_op_t *in, render_op_t *out)
{
    if ((in->mode > GPU_BLUR_COLUMNS && in->mode != GPU_OVER_KEEP) || in->cw < 0 || in->ch < 0)
        return false;
    *out = (render_op_t){.mode = in->mode, .linear = in->linear != 0, .solid = in->solid != 0, .alpha = in->alpha,
                         .color = in->color, .x = in->x, .y = in->y, .w = in->w, .h = in->h, .sx = in->sx,
                         .sy = in->sy, .sw = in->sw, .sh = in->sh, .clipped = true, .cx = in->cx, .cy = in->cy,
                         .cw = in->cw, .ch = in->ch};
    return true;
}
