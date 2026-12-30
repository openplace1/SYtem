#include "glass.h"

/* Liquid glass, the part that needs no system: shapes, the lens profile, the cache of maps and
   drawing (glass.h). Floating point is used where maps are made, once per shape; drawing is
   integer. */

/* Math without a C library */

static double square_root(double v)
{
    if (!(v > 0.0))
        return 0.0;
    double r;
    __asm__("sqrtsd %1, %0" : "=x"(r) : "x"(v));
    return r;
}

static double natural_log(double v) /* v > 0 */
{
    union
    {
        double d;
        uint64_t u;
    } bits = {v};
    int exponent = (int)((bits.u >> 52) & 0x7FF) - 1023;
    bits.u = (bits.u & 0x000FFFFFFFFFFFFFull) | 0x3FF0000000000000ull; /* 1 <= m < 2 */
    double m = bits.d, s = (m - 1.0) / (m + 1.0), s2 = s * s, sum = 0.0, power = s;
    for (int k = 1; k <= 13; k += 2, power *= s2)
        sum += power / k;
    return 2.0 * sum + exponent * 0.69314718055994530942;
}

static double exponential(double v)
{
    if (v < -700.0)
        return 0.0;
    if (v > 700.0)
        v = 700.0;
    double n = v / 0.69314718055994530942;
    int whole = (int)(n < 0 ? n - 1.0 : n);
    double rest = v - whole * 0.69314718055994530942, term = 1.0, sum = 1.0;
    for (int k = 1; k < 14; ++k)
        term *= rest / k, sum += term;
    union
    {
        double d;
        uint64_t u;
    } scale = {.u = (uint64_t)(whole + 1023) << 52};
    return sum * scale.d;
}

static double power(double base, double exponent) /* base > 0 */
{
    return exponential(exponent * natural_log(base));
}

static int clamp_int(int v, int low, int high)
{
    return v < low ? low : v > high ? high : v;
}

/* Shapes */

float glass_rounded_box(float x, float y, float width, float height, float radius, float *nx, float *ny)
{
    float half_w = width * 0.5f, half_h = height * 0.5f;
    float r = radius < 0 ? 0 : radius;
    if (r > half_w)
        r = half_w;
    if (r > half_h)
        r = half_h;
    float ox = x - half_w, oy = y - half_h;
    float sx = ox < 0 ? -1.0f : 1.0f, sy = oy < 0 ? -1.0f : 1.0f;
    float qx = ox * sx - (half_w - r), qy = oy * sy - (half_h - r);
    float distance, gx, gy;
    if (qx > 0 && qy > 0)
    {
        float length = (float)square_root((double)qx * qx + (double)qy * qy);
        distance = length - r;
        gx = length > 0 ? qx / length : 0.7071f;
        gy = length > 0 ? qy / length : 0.7071f;
    }
    else
    {
        float outer = qx > qy ? qx : qy; /* the nearer side */
        distance = (qx > 0 ? qx : 0) + (qy > 0 ? qy : 0) + (outer < 0 ? outer : 0) - r;
        if (qx > 0 || (qy <= 0 && qx >= qy))
            gx = 1, gy = 0;
        else
            gx = 0, gy = 1;
    }
    if (nx)
        *nx = gx * sx;
    if (ny)
        *ny = gy * sy;
    return distance;
}

float glass_smooth_min(float a, float b, float smoothing)
{
    if (!(smoothing > 0))
        return a < b ? a : b;
    float difference = a > b ? a - b : b - a;
    float h = smoothing - difference;
    if (h < 0)
        h = 0;
    h /= smoothing;
    return (a < b ? a : b) - h * h * smoothing * 0.25f;
}

/* The lens profile */

glass_lens_t glass_adapt(const glass_lens_t *lens, int short_side)
{
    glass_lens_t adapted = *lens;
    if (short_side < 1)
        short_side = 1;
    if (short_side < 110)
    {
        int band = lens->bevel * short_side / 110, floor = lens->bevel * 2 / 5;
        adapted.bevel = band > floor ? band : floor;
        adapted.height = lens->height * short_side / 110;
    }
    if (adapted.bevel > short_side / 2)
        adapted.bevel = short_side / 2;
    if (adapted.bevel < 0)
        adapted.bevel = 0;
    if (adapted.height < 0)
        adapted.height = 0;
    return adapted;
}

/* g(x) of glass.h and its slope at the edge */
static double profile_shape(const glass_lens_t *lens, double x, double *slope_at_edge)
{
    double band = lens->bevel;
    if (band <= 0)
    {
        if (slope_at_edge)
            *slope_at_edge = 0;
        return 0;
    }
    double p = lens->falloff / 256.0;
    if (p < 0.05)
    {
        if (slope_at_edge)
            *slope_at_edge = -2.0 / band;
        double t = x / band;
        return t >= 1.0 ? 0.0 : (1.0 - t) * (1.0 - t);
    }
    double k = band / 4.0, end = power(1.0 + band / k, -p), scale = 1.0 - end;
    if (slope_at_edge)
        *slope_at_edge = -(p / k) / scale;
    if (x >= band)
        return 0.0;
    double value = (power(1.0 + x / k, -p) - end) / scale;
    return value < 0 ? 0 : value;
}

float glass_fold_limit(const glass_lens_t *lens)
{
    double slope;
    (void)profile_shape(lens, 0, &slope);
    /* the sample moves from x to x + height * g(x); it never turns back while
       1 + height * g'(x) >= 0, and g' is steepest at the edge */
    return slope < 0 ? (float)(-1.0 / slope) : 1e6f;
}

static double used_height(const glass_lens_t *lens)
{
    double height = lens->height;
    if (lens->no_fold)
    {
        double limit = glass_fold_limit(lens) * 0.98; /* stays a little inside */
        if (height > limit)
            height = limit;
    }
    return height;
}

float glass_profile(const glass_lens_t *lens, float x)
{
    if (x < 0)
        x = 0;
    return (float)(used_height(lens) * profile_shape(lens, x, 0));
}

/* The cache */

#define GLASS_MAPS 48

static uint8_t *arena;
static uint32_t arena_size, clock_now, made;
static glass_map_t maps[GLASS_MAPS];

void glass_cache_init(void *memory, uint32_t size)
{
    arena = memory;
    arena_size = memory ? size & ~15u : 0;
    clock_now = made = 0;
    for (int i = 0; i < GLASS_MAPS; ++i)
        maps[i].texels = 0;
}

uint32_t glass_maps_made(void)
{
    return made;
}

static bool same_lens(const glass_lens_t *a, const glass_lens_t *b)
{
    return a->bevel == b->bevel && a->height == b->height && a->falloff == b->falloff &&
           a->no_fold == b->no_fold && a->outward == b->outward;
}

/* A free place of size bytes in the arena, first fit between the maps there; -1 if none */
static int64_t arena_place(uint32_t size)
{
    uint32_t at = 0;
    for (;;)
    {
        bool moved = false;
        for (int i = 0; i < GLASS_MAPS; ++i)
        {
            if (!maps[i].texels)
                continue;
            uint32_t start = (uint32_t)((uint8_t *)maps[i].texels - arena), end = start + maps[i].bytes;
            if (at < end && start < at + size)
            {
                at = (end + 15u) & ~15u;
                moved = true;
            }
        }
        if (at + size > arena_size || at + size < at)
            return -1;
        if (!moved)
            return at;
    }
}

/* The profile in steps of 1/8 pixel for one map, so pow is not needed per pixel */
#define PROFILE_STEPS (256 * 8 + 2)
static float profile_steps[PROFILE_STEPS];

static double profile_at(int steps, double depth)
{
    double at = depth * 8.0;
    if (at >= steps - 1)
        return profile_steps[steps - 1];
    int i = (int)at;
    double f = at - i;
    return profile_steps[i] * (1.0 - f) + profile_steps[i + 1] * f;
}

static void build(glass_map_t *map)
{
    const glass_lens_t *lens = &map->lens;
    glass_lens_t adapted = glass_adapt(lens, map->width < map->height ? map->width : map->height);
    double height = used_height(&adapted);
    map->bevel = adapted.bevel;
    map->rim_height = (int)height;
    int band = adapted.bevel > 256 ? 256 : adapted.bevel;
    int steps = band * 8 + 2;
    for (int i = 0; i < steps; ++i)
        profile_steps[i] = (float)profile_shape(&adapted, i / 8.0, 0);
    profile_steps[steps - 1] = 0; /* past the band */
    for (int j = 0; j < map->quarter_height; ++j)
        for (int i = 0; i < map->quarter_width; ++i)
        {
            float nx = 0, ny = 0;
            float d = glass_rounded_box(i + 0.5f, j + 0.5f, (float)map->width, (float)map->height,
                                        (float)map->radius, &nx, &ny);
            glass_texel_t *t = &map->texels[j * map->quarter_width + i];
            float cover = 0.5f - d;
            t->cover = (uint8_t)(cover <= 0 ? 0 : cover >= 1 ? 255 : (int)(cover * 255.0f + 0.5f));
            float depth = d < 0 ? -d : 0;
            t->depth = (uint8_t)(depth >= 31.875f ? 255 : (int)(depth * 8.0f));
            t->nx = (int8_t)clamp_int((int)(nx * 127.0f), -127, 127);
            t->ny = (int8_t)clamp_int((int)(ny * 127.0f), -127, 127);
            double moved = t->cover ? height * profile_at(steps, depth) : 0.0;
            if (moved > 2000.0)
                moved = 2000.0;
            double direction = lens->outward ? 1.0 : -1.0; /* inward is against the normal */
            t->dx = (int16_t)clamp_int((int)(moved * nx * direction * 16.0), -32000, 32000);
            t->dy = (int16_t)clamp_int((int)(moved * ny * direction * 16.0), -32000, 32000);
        }
}

const glass_map_t *glass_map(int width, int height, int radius, const glass_lens_t *lens)
{
    if (width <= 0 || height <= 0 || !lens || !arena || width > 8192 || height > 8192)
        return 0;
    int short_side = width < height ? width : height;
    radius = clamp_int(radius, 0, short_side / 2);
    ++clock_now;
    for (int i = 0; i < GLASS_MAPS; ++i)
        if (maps[i].texels && maps[i].width == width && maps[i].height == height &&
            maps[i].radius == radius && same_lens(&maps[i].lens, lens))
        {
            maps[i].used = clock_now;
            return &maps[i];
        }
    int quarter_width = (width + 1) / 2, quarter_height = (height + 1) / 2;
    uint32_t bytes = (uint32_t)quarter_width * (uint32_t)quarter_height * (uint32_t)sizeof(glass_texel_t);
    if (bytes > arena_size)
        return 0;
    int64_t at;
    int slot = -1;
    for (;;)
    {
        slot = -1;
        for (int i = 0; i < GLASS_MAPS && slot < 0; ++i)
            if (!maps[i].texels)
                slot = i;
        at = slot >= 0 ? arena_place(bytes) : -1;
        if (at >= 0)
            break;
        int oldest = -1; /* room is made by the least recently used map */
        for (int i = 0; i < GLASS_MAPS; ++i)
            if (maps[i].texels && (oldest < 0 || maps[i].used < maps[oldest].used))
                oldest = i;
        if (oldest < 0)
            return 0;
        maps[oldest].texels = 0;
    }
    glass_map_t *map = &maps[slot];
    map->width = width;
    map->height = height;
    map->radius = radius;
    map->lens = *lens;
    map->quarter_width = quarter_width;
    map->quarter_height = quarter_height;
    map->bytes = bytes;
    map->used = clock_now;
    map->texels = (glass_texel_t *)(arena + at);
    build(map);
    ++made;
    return map;
}

/* Drawing */

/* 64 unit directions, 256 long, counterclockwise from +x (cos, sin rounded) */
const int16_t glass_directions[64][2] = {
    {256, 0}, {255, 25}, {251, 50}, {245, 74}, {237, 98}, {226, 121}, {213, 142}, {198, 162},
    {181, 181}, {162, 198}, {142, 213}, {121, 226}, {98, 237}, {74, 245}, {50, 251}, {25, 255},
    {0, 256}, {-25, 255}, {-50, 251}, {-74, 245}, {-98, 237}, {-121, 226}, {-142, 213}, {-162, 198},
    {-181, 181}, {-198, 162}, {-213, 142}, {-226, 121}, {-237, 98}, {-245, 74}, {-251, 50}, {-255, 25},
    {-256, 0}, {-255, -25}, {-251, -50}, {-245, -74}, {-237, -98}, {-226, -121}, {-213, -142}, {-198, -162},
    {-181, -181}, {-162, -198}, {-142, -213}, {-121, -226}, {-98, -237}, {-74, -245}, {-50, -251}, {-25, -255},
    {0, -256}, {25, -255}, {50, -251}, {74, -245}, {98, -237}, {121, -226}, {142, -213}, {162, -198},
    {181, -181}, {198, -162}, {213, -142}, {226, -121}, {237, -98}, {245, -74}, {251, -50}, {255, -25}
};

static uint8_t lobe[257]; /* (c / 256)^4.5 * 255 */
static uint8_t glow[49];  /* (1 - d / 48)^1.5 * 255, d in 1/8 pixels */
static bool tables_ready;

static void make_tables(void)
{
    for (int c = 0; c <= 256; ++c)
        lobe[c] = (uint8_t)(power(c / 256.0 + 1e-9, 4.5) * 255.0 + 0.5);
    for (int d = 0; d <= 48; ++d)
        glow[d] = (uint8_t)(power(1.0 - d / 48.0 + 1e-9, 1.5) * 255.0 + 0.5);
    tables_ready = true;
}

/* Bilinear sample at (x, y) in 1/256 pixels of the source, clamped to it */
static uint32_t sample(const glass_source_t *s, int x, int y)
{
    int x0 = x >> 8, y0 = y >> 8;
    unsigned fx = (unsigned)x & 255u, fy = (unsigned)y & 255u;
    int x1 = x0 + 1, y1 = y0 + 1;
    x0 = clamp_int(x0, 0, s->width - 1), x1 = clamp_int(x1, 0, s->width - 1);
    y0 = clamp_int(y0, 0, s->height - 1), y1 = clamp_int(y1, 0, s->height - 1);
    const uint32_t *top = s->pixels + y0 * s->stride, *bottom = s->pixels + y1 * s->stride;
    uint32_t a = top[x0], b = top[x1], c = bottom[x0], d = bottom[x1];
    /* weights in 1/256 that add up to exactly 256, so flat areas keep their color */
    unsigned w00 = (256u - fx) * (256u - fy) >> 8, w01 = fx * (256u - fy) >> 8, w10 = (256u - fx) * fy >> 8;
    unsigned w11 = 256u - w00 - w01 - w10;
    uint32_t rb = ((a & 0xFF00FFu) * w00 + (b & 0xFF00FFu) * w01 + (c & 0xFF00FFu) * w10 + (d & 0xFF00FFu) * w11) >> 8;
    uint32_t g = ((a & 0xFF00u) * w00 + (b & 0xFF00u) * w01 + (c & 0xFF00u) * w10 + (d & 0xFF00u) * w11) >> 8;
    return (rb & 0xFF00FFu) | (g & 0xFF00u);
}

/* Source coordinates (1/256 pixels) of a screen point in 1/256 pixels */
static int source_x(const glass_source_t *s, int screen)
{
    return ((screen - s->x * 256) >> s->shift) - 128;
}

static int source_y(const glass_source_t *s, int screen)
{
    return ((screen - s->y * 256) >> s->shift) - 128;
}

static unsigned mix(unsigned a, unsigned b, unsigned t) /* t: 0 all a, 256 all b */
{
    return (a * (256u - t) + b * t) >> 8;
}

static unsigned luma(uint32_t c)
{
    return ((c >> 16 & 255u) * 77u + (c >> 8 & 255u) * 150u + (c & 255u) * 29u) >> 8;
}

static int quarter_pixels(int sixteenths)
{
    return sixteenths >= 0 ? (sixteenths + 2) / 4 : -((-sixteenths + 2) / 4);
}

bool glass_lens_texture(const glass_map_t *map, uint32_t *out, int stride)
{
    if (!map || !out || stride < map->width)
        return false;
    for (int j = 0; j < map->height; ++j)
    {
        int mirror_y = j < map->quarter_height ? 1 : -1;
        const glass_texel_t *texels = map->texels + (mirror_y > 0 ? j : map->height - 1 - j) * map->quarter_width;
        uint32_t *row = out + j * stride;
        for (int i = 0; i < map->width; ++i)
        {
            int mirror_x = i < map->quarter_width ? 1 : -1;
            const glass_texel_t *t = &texels[mirror_x > 0 ? i : map->width - 1 - i];
            int dx = quarter_pixels(t->dx * mirror_x), dy = quarter_pixels(t->dy * mirror_y);
            if (dx < -128 || dx > 127 || dy < -128 || dy > 127)
                return false;
            row[i] = (uint32_t)t->cover << 24 | (uint32_t)(dx + 128) << 16 | (uint32_t)(dy + 128) << 8;
        }
    }
    return true;
}

unsigned glass_backdrop(const glass_source_t *source, int x, int y, int width, int height)
{
    if (!source || !source->pixels || source->width <= 0 || source->height <= 0 || source->shift < 0 ||
        source->shift > 4 || width <= 0 || height <= 0)
        return 128;
    unsigned brightness = 0;
    for (int j = 0; j < 8; ++j)
        for (int i = 0; i < 8; ++i)
        {
            int px = x * 256 + (int)((int64_t)width * 256 * (2 * i + 1) / 16);
            int py = y * 256 + (int)((int64_t)height * 256 * (2 * j + 1) / 16);
            brightness += luma(sample(source, source_x(source, px), source_y(source, py)));
        }
    return brightness / 64u;
}

int glass_tone(unsigned backdrop, int previous)
{
    if (backdrop < GLASS_DARK_BELOW)
        return GLASS_TONE_DARK;
    if (backdrop > GLASS_LIGHT_ABOVE)
        return GLASS_TONE_LIGHT;
    return previous == GLASS_TONE_DARK || previous == GLASS_TONE_LIGHT ? previous : GLASS_TONE_LIGHT;
}

unsigned glass_contrast_amount(unsigned amount, uint32_t tint, unsigned backdrop)
{
    if (amount >= 256u)
        return 256u;
    unsigned own = luma(tint);
    unsigned difference = own > backdrop ? own - backdrop : backdrop - own;
    if (difference <= GLASS_CONTRAST_FROM)
        return amount;
    unsigned over = difference - GLASS_CONTRAST_FROM;
    over = over > GLASS_CONTRAST_SPAN ? GLASS_CONTRAST_SPAN : over;
    return amount + (256u - amount) * over / GLASS_CONTRAST_SPAN;
}

void glass_pointer_light(int *light_x, int *light_y, int center_x, int center_y, int pointer_x, int pointer_y,
                         unsigned weight)
{
    double lx = *light_x, ly = *light_y;
    double length = square_root(lx * lx + ly * ly);
    if (length < 1e-6)
        lx = -222, ly = -128, length = 256;
    lx /= length, ly /= length;
    double px = (double)pointer_x - center_x, py = (double)pointer_y - center_y;
    double distance = square_root(px * px + py * py);
    double w = (weight > 256u ? 256u : weight) / 256.0;
    if (distance > 0.5 && w > 0)
    {
        lx = lx * (1 - w) + px / distance * w;
        ly = ly * (1 - w) + py / distance * w;
        length = square_root(lx * lx + ly * ly);
        if (length < 1e-3) /* the pointer straight against the light: keep the light */
            lx = *light_x / 256.0, ly = *light_y / 256.0, length = square_root(lx * lx + ly * ly);
        if (length > 1e-6)
            lx /= length, ly /= length;
    }
    /* 64 directions, so the light only moves (and the glass is drawn again) by whole steps */
    double best = -2;
    int best_x = 256, best_y = 0;
    for (int i = 0; i < 64; ++i)
    {
        int cx = glass_directions[i][0], cy = glass_directions[i][1];
        double dot = (cx * lx + cy * ly) / 256.0;
        if (dot > best)
            best = dot, best_x = cx, best_y = cy;
    }
    *light_x = best_x, *light_y = best_y;
}

unsigned glass_draw(const glass_map_t *map, int x, int y, const glass_source_t *source,
                    const glass_target_t *target, const glass_look_t *look)
{
    if (!map || !source || !target || !look || !source->pixels || source->width <= 0 || source->height <= 0 ||
        !target->pixels || source->shift < 0 || source->shift > 4)
        return 128;
    if (!tables_ready)
        make_tables();
    /* how bright what is below is, from 8 x 8 points */
    unsigned brightness = glass_backdrop(source, x, y, map->width, map->height);

    int left = x > target->clip_x ? x : target->clip_x, top = y > target->clip_y ? y : target->clip_y;
    int right = x + map->width, bottom = y + map->height;
    int clip_right = target->clip_x + target->clip_w, clip_bottom = target->clip_y + target->clip_h;
    right = right < clip_right ? right : clip_right;
    bottom = bottom < clip_bottom ? bottom : clip_bottom;
    left = left > 0 ? left : 0, top = top > 0 ? top : 0;
    right = right < target->width ? right : target->width;
    bottom = bottom < target->height ? bottom : target->height;
    int quality = clamp_int(look->quality, GLASS_SIMPLE, GLASS_FULL);
    unsigned tint_r = look->tint >> 16 & 255u, tint_g = look->tint >> 8 & 255u, tint_b = look->tint & 255u;
    unsigned tint = look->tint_amount > 256u ? 256u : look->tint_amount;
    unsigned saturation = look->saturation > 1024u ? 1024u : look->saturation;
    int spread = quality == GLASS_FULL ? (int)(look->dispersion > 256u ? 256u : look->dispersion) : 0;
    int noise = (int)(look->noise > 8u ? 8u : look->noise);
    int64_t bulge_r2 = (int64_t)look->bulge_radius * look->bulge_radius;
    unsigned bulge = quality == GLASS_SIMPLE || look->bulge_radius <= 0 ? 0u : look->bulge > 256u ? 256u : look->bulge;
    for (int py = top; py < bottom; ++py)
    {
        int j = py - y, mirror_y = j < map->quarter_height ? 1 : -1;
        int qj = mirror_y > 0 ? j : map->height - 1 - j;
        uint32_t *row = target->pixels + py * target->stride;
        const glass_texel_t *texels = map->texels + qj * map->quarter_width;
        for (int px = left; px < right; ++px)
        {
            int i = px - x, mirror_x = i < map->quarter_width ? 1 : -1;
            const glass_texel_t *t = &texels[mirror_x > 0 ? i : map->width - 1 - i];
            if (!t->cover)
                continue;
            int centre_x = px * 256 + 128, centre_y = py * 256 + 128;
            int move_x = quality == GLASS_SIMPLE ? 0 : t->dx * mirror_x * 16;
            int move_y = quality == GLASS_SIMPLE ? 0 : t->dy * mirror_y * 16;
            if (bulge)
            {
                /* toward the point by (1 - d^2/R^2)^2 * 0.4 * bulge: a magnifier */
                int64_t bx = (int64_t)look->bulge_x - px, by = (int64_t)look->bulge_y - py;
                int64_t d2 = bx * bx + by * by;
                if (d2 < bulge_r2)
                {
                    int64_t rest = (bulge_r2 - d2) * 256 / bulge_r2; /* 0 to 256 */
                    int64_t pull = rest * rest / 256 * bulge / 256 * 102 / 256;
                    move_x += (int)(bx * 256 * pull / 256);
                    move_y += (int)(by * 256 * pull / 256);
                }
            }
            unsigned r, g, b;
            if (spread && (move_x || move_y))
            {
                /* dispersion: red bends more, blue less (one sample per channel) */
                int more = 256 + spread, less = 256 - spread;
                uint32_t red = sample(source, source_x(source, centre_x + move_x * more / 256),
                                      source_y(source, centre_y + move_y * more / 256));
                uint32_t green = sample(source, source_x(source, centre_x + move_x), source_y(source, centre_y + move_y));
                uint32_t blue = sample(source, source_x(source, centre_x + move_x * less / 256),
                                       source_y(source, centre_y + move_y * less / 256));
                r = red >> 16 & 255u, g = green >> 8 & 255u, b = blue & 255u;
            }
            else
            {
                uint32_t c = sample(source, source_x(source, centre_x + move_x), source_y(source, centre_y + move_y));
                r = c >> 16 & 255u, g = c >> 8 & 255u, b = c & 255u;
            }
            if (saturation != 256u)
            {
                int grey = (int)((r * 77u + g * 150u + b * 29u) >> 8);
                r = (unsigned)clamp_int(grey + ((int)r - grey) * (int)saturation / 256, 0, 255);
                g = (unsigned)clamp_int(grey + ((int)g - grey) * (int)saturation / 256, 0, 255);
                b = (unsigned)clamp_int(grey + ((int)b - grey) * (int)saturation / 256, 0, 255);
            }
            r = mix(r, tint_r, tint), g = mix(g, tint_g, tint), b = mix(b, tint_b, tint);
            if (noise)
            {
                uint32_t hash = (uint32_t)px * 0x9E3779B1u ^ (uint32_t)py * 0x85EBCA77u;
                hash ^= hash >> 15, hash *= 0x2C1B3C6Du, hash ^= hash >> 12;
                int n = (int)(hash & 15u) - 8;
                n = n * noise / 8;
                r = (unsigned)clamp_int((int)r + n, 0, 255);
                g = (unsigned)clamp_int((int)g + n, 0, 255);
                b = (unsigned)clamp_int((int)b + n, 0, 255);
            }
            uint32_t color = r << 16 | g << 8 | b;
            if (t->cover < 255u)
            {
                uint32_t old = row[px];
                unsigned c = t->cover + (t->cover >> 7);
                color = mix(old >> 16 & 255u, r, c) << 16 | mix(old >> 8 & 255u, g, c) << 8 | mix(old & 255u, b, c);
            }
            row[px] = color;
        }
    }
    return brightness;
}

void glass_shine(const glass_map_t *map, int x, int y, const glass_target_t *target, const glass_look_t *look)
{
    if (!map || !target || !look || !target->pixels)
        return;
    if (!tables_ready)
        make_tables();
    int left = x > target->clip_x ? x : target->clip_x, top = y > target->clip_y ? y : target->clip_y;
    int right = x + map->width, bottom = y + map->height;
    int clip_right = target->clip_x + target->clip_w, clip_bottom = target->clip_y + target->clip_h;
    right = right < clip_right ? right : clip_right;
    bottom = bottom < clip_bottom ? bottom : clip_bottom;
    left = left > 0 ? left : 0, top = top > 0 ? top : 0;
    right = right < target->width ? right : target->width;
    bottom = bottom < target->height ? bottom : target->height;
    int quality = clamp_int(look->quality, GLASS_SIMPLE, GLASS_FULL);
    unsigned specular = look->specular > 256u ? 256u : look->specular;
    /* only the band of the light: 6 pixels from the edge */
    for (int py = top; py < bottom; ++py)
    {
        int j = py - y, mirror_y = j < map->quarter_height ? 1 : -1;
        int qj = mirror_y > 0 ? j : map->height - 1 - j;
        uint32_t *row = target->pixels + py * target->stride;
        const glass_texel_t *texels = map->texels + qj * map->quarter_width;
        for (int px = left; px < right; ++px)
        {
            int i = px - x, mirror_x = i < map->quarter_width ? 1 : -1;
            int qi = mirror_x > 0 ? i : map->width - 1 - i;
            const glass_texel_t *t = &texels[qi];
            if (!t->cover || t->depth >= 48u)
            {
                if (t->depth >= 48u && qi > 6 && mirror_x > 0)
                {
                    /* past the band in this row: jump to its mirror on the right */
                    int skip = x + map->width - 1 - qi - 1;
                    if (skip > px)
                        px = skip - 1 < right ? skip - 1 : right;
                }
                continue;
            }
            /* a thin rim and, on the lit side, its glow */
            unsigned depth = t->depth, rim = depth < 12u ? 256u : depth < 20u ? (20u - depth) * 32u : 0u;
            unsigned light = rim * 30u / 256u; /* the rim shows a little even unlit */
            if (quality != GLASS_SIMPLE && specular)
            {
                /* the shine stays on the top and the bottom edge: where the edge faces the sides
                   (the round ends of a capsule) it fades out, so the sides only keep the rim */
                int facing = t->ny * mirror_y * (look->light_y > 0 ? 256 : -256) / 127;
                facing = clamp_int(facing, -256, 256);
                unsigned front = lobe[facing > 0 ? facing : 0], back = lobe[facing < 0 ? -facing : 0];
                unsigned shine = front * rim / 256u;
                if (quality == GLASS_FULL)
                    shine += back * rim / 768u + front * glow[depth] * 40u / 65536u;
                light += shine * specular / 1024u; /* a faint line, not a gleam */
            }
            light = light * (t->cover + (t->cover >> 7u)) / 256u;
            if (light > 255u)
                light = 255u;
            if (!light)
                continue;
            uint32_t c = row[px];
            unsigned r = c >> 16 & 255u, g = c >> 8 & 255u, b = c & 255u;
            r += (255u - r) * light / 256u, g += (255u - g) * light / 256u, b += (255u - b) * light / 256u;
            row[px] = (c & 0xFF000000u) | r << 16 | g << 8 | b;
        }
    }
}
