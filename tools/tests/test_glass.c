/* Host test of the liquid glass core (apps/gui/lib/glass.c), built with AddressSanitizer and
   UBSan by make check: the shape distance and its normals, the lens profile (the whole height
   at the edge, 0 at the end of the band, never rising, no fold with no_fold), the maps (zero
   inside, the direction of the displacement, small and empty shapes), the cache (hits, least
   recently used out, too large refused), drawing (flat color kept exactly, nothing read or
   written outside the source, the target and its clip, whatever the displacement), the edge
   light, the adaptive tint with its hysteresis, the contrast layer and the pointer light. */
#include "glass.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, failures;

static void check(int ok, const char *what, double a, double b)
{
    ++checks;
    if (!ok)
    {
        ++failures;
        printf("FAIL %s (%g, %g)\n", what, a, b);
    }
}

static const glass_lens_t lenses[] = {
    {20, 24, 512, false, false},  /* the desktop's own */
    {20, 24, 512, true, false},   /* no fold */
    {20, 24, 512, false, true},   /* outward */
    {16, 60, 0, false, false},    /* square bevel */
    {16, 60, 0, true, false},
    {48, 160, 1024, false, false}, /* the reference's sizes, a steep falloff */
    {48, 160, 1024, true, false},
    {30, 0, 512, false, false},   /* no height */
    {0, 30, 512, false, false},   /* no band */
    {1, 300, 4096, true, true},   /* extremes */
    {200, 300, 64, false, false},
};
#define LENSES (int)(sizeof(lenses) / sizeof(lenses[0]))

static void test_shape(void)
{
    float nx, ny;
    float d = glass_rounded_box(50, 20, 100, 40, 20, &nx, &ny);
    check(fabsf(d + 20) < 1e-4f, "capsule middle is 20 deep", d, -20);
    d = glass_rounded_box(0, 20, 100, 40, 20, &nx, &ny);
    check(fabsf(d) < 1e-4f && fabsf(nx + 1) < 1e-4f && fabsf(ny) < 1e-4f, "left end of a capsule", d, nx);
    d = glass_rounded_box(50, 0, 100, 40, 10, &nx, &ny);
    check(fabsf(d) < 1e-4f && fabsf(ny + 1) < 1e-4f, "top edge, normal up", d, ny);
    d = glass_rounded_box(-10, -10, 100, 40, 10, &nx, &ny);
    check(d > 0 && nx < 0 && ny < 0 && fabsf(nx * nx + ny * ny - 1) < 1e-4f, "outside the top left corner", d, nx);
    for (int i = 0; i < 2000; ++i)
    {
        float x = (float)(rand() % 3000) / 10 - 50, y = (float)(rand() % 2000) / 10 - 50;
        float w = (float)(rand() % 200), h = (float)(rand() % 100), r = (float)(rand() % 80);
        d = glass_rounded_box(x, y, w, h, r, &nx, &ny);
        check(isfinite(d) && isfinite(nx) && isfinite(ny) && fabsf(nx * nx + ny * ny - 1) < 1e-3f,
              "distance and unit normal are finite", d, nx * nx + ny * ny);
        float bound = fminf(w, h) / 2;
        check(d >= -bound - 1e-3f, "never deeper than half the short side", d, bound);
    }
    check(glass_smooth_min(3, 10, 4) == 3, "smooth union far apart is the minimum", 3, 3);
    float merged = glass_smooth_min(3, 4, 4);
    check(merged < 3 && merged > 2, "smooth union nearby is below both", merged, 3);
    check(glass_smooth_min(5, 2, 0) == 2, "no smoothing is the minimum", 5, 2);
}

static void test_profile(void)
{
    for (int l = 0; l < LENSES; ++l)
    {
        const glass_lens_t *lens = &lenses[l];
        float edge = glass_profile(lens, 0);
        check(isfinite(edge) && edge >= 0, "profile at the edge is finite", edge, l);
        if (!lens->no_fold && lens->bevel > 0)
            check(fabsf(edge - lens->height) < 0.01f, "the whole height at the edge", edge, lens->height);
        check(glass_profile(lens, (float)lens->bevel) == 0, "0 at the end of the band", glass_profile(lens, (float)lens->bevel), l);
        check(glass_profile(lens, (float)lens->bevel + 5) == 0, "0 beyond the band", l, 0);
        float before = edge, sample_before = 0;
        for (int step = 1; step <= lens->bevel * 16 + 32; ++step)
        {
            float x = step / 16.0f, value = glass_profile(lens, x);
            check(isfinite(value) && value <= before + 1e-4f, "the profile never rises", value, before);
            if (lens->no_fold)
                check(x + value >= sample_before - 1e-3f,
                      "no_fold: the sample never turns back", x + value, sample_before);
            sample_before = x + value;
            before = value;
        }
        if (lens->no_fold)
            check(edge <= glass_fold_limit(lens) + 1e-3f, "no_fold stays under the limit", edge, glass_fold_limit(lens));
    }
    /* with folding the reference look: the default lens does turn back near the edge */
    check(lenses[0].height > glass_fold_limit(&lenses[0]), "the default lens folds (the mirrored ring)",
          lenses[0].height, glass_fold_limit(&lenses[0]));
    glass_lens_t small = glass_adapt(&lenses[5], 40);
    check(small.bevel <= 20 && small.height < lenses[5].height, "small shapes get a smaller lens", small.bevel, small.height);
    glass_lens_t tiny = glass_adapt(&lenses[5], 0);
    check(tiny.bevel == 0 && tiny.height >= 0, "a shape of no size gets no band", tiny.bevel, tiny.height);
    glass_lens_t large = glass_adapt(&lenses[5], 400);
    check(large.bevel == 48 && large.height == 160, "large shapes keep the lens", large.bevel, large.height);
}

static void test_maps(void)
{
    static uint8_t memory[1 << 20];
    glass_cache_init(memory, sizeof(memory));
    check(glass_map(0, 10, 0, &lenses[0]) == 0 && glass_map(10, 0, 0, &lenses[0]) == 0 &&
              glass_map(-3, 5, 1, &lenses[0]) == 0,
          "empty shapes have no map", 0, 0);
    const glass_map_t *one = glass_map(1, 1, 0, &lenses[0]);
    check(one && one->texels[0].cover == 255 && one->texels[0].dx == 0, "a single pixel is covered and still", 0, 0);
    for (int l = 0; l < LENSES; ++l)
    {
        const glass_map_t *map = glass_map(300, 44, 22, &lenses[l]);
        check(map != 0, "the taskbar capsule has a map", l, 0);
        if (!map)
            continue;
        /* the middle of the long side, far from the ends: only vertical movement, toward the
           middle (inward) or away (outward) */
        const glass_texel_t *top = &map->texels[0 * map->quarter_width + 140];
        if (map->rim_height > 0 && map->bevel > 0)
        {
            check(top->dx == 0 && (lenses[l].outward ? top->dy < 0 : top->dy > 0), "the top edge moves along its normal",
                  top->dx, top->dy);
        }
        for (int j = 0; j < map->quarter_height; ++j)
            for (int i = 0; i < map->quarter_width; ++i)
            {
                const glass_texel_t *t = &map->texels[j * map->quarter_width + i];
                if (t->depth / 8 >= map->bevel + 1)
                    check(t->dx == 0 && t->dy == 0, "nothing moves past the band", i, j);
                check(abs(t->dx) <= (map->rim_height + 1) * 16 && abs(t->dy) <= (map->rim_height + 1) * 16,
                      "no pixel moves more than the height", t->dx, map->rim_height);
            }
        check(map->texels[0].cover == 0, "the round end leaves the corner pixel empty", map->texels[0].cover, 0);
    }
    /* odd sizes, a circle, a square without rounding */
    const int sizes[][3] = {{17, 9, 4}, {41, 41, 20}, {64, 64, 0}, {2, 300, 1}, {3000, 3, 1}};
    for (unsigned s = 0; s < sizeof(sizes) / sizeof(sizes[0]); ++s)
        check(glass_map(sizes[s][0], sizes[s][1], sizes[s][2], &lenses[0]) != 0, "odd shapes have maps", s, 0);
}

static void test_cache(void)
{
    static uint8_t memory[200 * 1024];
    glass_cache_init(memory, sizeof(memory));
    const glass_map_t *a = glass_map(100, 40, 20, &lenses[0]);
    uint32_t made = glass_maps_made();
    const glass_map_t *again = glass_map(100, 40, 20, &lenses[0]);
    check(a == again && glass_maps_made() == made, "the same shape comes from the cache", made, glass_maps_made());
    glass_map(100, 40, 20, &lenses[1]);
    check(glass_maps_made() == made + 1, "another lens is another map", glass_maps_made(), made + 1);
    /* 100 x 40 is 50 * 20 * 8 = 8000 bytes; many others push the oldest out, but not a map
       used all along */
    for (int i = 0; i < 200; ++i)
    {
        glass_map(100 + i, 40, 20, &lenses[0]);
        glass_map(100, 40, 20, &lenses[0]); /* keeps it recent */
    }
    made = glass_maps_made();
    glass_map(100, 40, 20, &lenses[0]);
    check(glass_maps_made() == made, "a map in use stays in the cache", made, glass_maps_made());
    glass_map(101, 40, 20, &lenses[0]);
    check(glass_maps_made() == made + 1, "an old map was pushed out and is made again", glass_maps_made(), made + 1);
    check(glass_map(2000, 2000, 30, &lenses[0]) == 0, "a map larger than the cache is refused", 0, 0);
    const glass_map_t *still = glass_map(100, 40, 20, &lenses[0]);
    check(still && still->width == 100 && still->texels, "the cache works after a refusal", 0, 0);
}

#define TW 160
#define TH 100
#define GUARD 64

static void test_draw(void)
{
    static uint8_t memory[4 << 20];
    glass_cache_init(memory, sizeof(memory));
    /* a flat source: every quality, every lens keeps the color exactly where covered (glass_draw
       has no light; glass_shine adds it) */
    static uint32_t flat[50 * 40];
    for (int i = 0; i < 50 * 40; ++i)
        flat[i] = 0x336699;
    static uint32_t frame[(TH + 2 * GUARD) * (TW + 2 * GUARD)];
    uint32_t *pixels = frame + GUARD * (TW + 2 * GUARD) + GUARD;
    glass_target_t target = {pixels, TW, TH, TW + 2 * GUARD, 0, 0, TW, TH};
    for (int quality = GLASS_SIMPLE; quality <= GLASS_FULL; ++quality)
        for (int l = 0; l < LENSES; ++l)
        {
            for (size_t i = 0; i < sizeof(frame) / 4; ++i)
                frame[i] = 0xABCDEF;
            glass_source_t source = {flat, 50, 40, 50, 0, 0, 1};
            glass_look_t look = {quality, 0, 0, 256, 60, 0, 0, -256, 0, 0, 0, 0, 0};
            const glass_map_t *map = glass_map(120, 60, 30, &lenses[l]);
            unsigned brightness = glass_draw(map, 20, 20, &source, &target, &look);
            check(brightness > 0x50 && brightness < 0x70, "the brightness of the flat source", brightness, 0x5E);
            int wrong = 0;
            for (int y = 20; y < 80; ++y)
                for (int x = 20; x < 140; ++x)
                {
                    const glass_texel_t *t = &map->texels[(y - 20 < 30 ? y - 20 : 59 - (y - 20)) * map->quarter_width +
                                                          (x - 20 < 60 ? x - 20 : 119 - (x - 20))];
                    if (t->cover == 255 && pixels[y * (TW + 2 * GUARD) + x] != 0x336699)
                        ++wrong;
                }
            check(!wrong, "a flat source keeps its color under the lens", wrong, quality);
        }
    /* light, dispersion, noise and a tint on a striped source: the edges change */
    static uint32_t stripes[64 * 64];
    for (int y = 0; y < 64; ++y)
        for (int x = 0; x < 64; ++x)
            stripes[y * 64 + x] = (x / 4 + y / 4) & 1 ? 0xFFFFFF : 0x000000;
    /* the clip, the target's ends and shapes far outside: nothing is written outside the clip,
       nothing read outside the source (AddressSanitizer would stop the test) */
    const int places[][2] = {{-60, -30}, {100, 70}, {-200, 10}, {10, 500}, {0, 0}, {150, 90}};
    for (unsigned p = 0; p < sizeof(places) / sizeof(places[0]); ++p)
        for (int l = 0; l < LENSES; ++l)
        {
            for (size_t i = 0; i < sizeof(frame) / 4; ++i)
                frame[i] = 0xABCDEF;
            glass_target_t clipped = {pixels, TW, TH, TW + 2 * GUARD, 30, 10, 90, 70};
            glass_source_t source = {stripes, 64, 64, 64, -40, -40, 2};
            glass_look_t look = {GLASS_FULL, 0xF0F0F0, 90, 400, 256, 256, 180, -180, 8, 0, 0, 0, 0};
            const glass_map_t *map = glass_map(140, 90, 45, &lenses[l]);
            glass_draw(map, places[p][0], places[p][1], &source, &clipped, &look);
            int outside = 0;
            for (int y = -GUARD; y < TH + GUARD; ++y)
                for (int x = -GUARD; x < TW + GUARD; ++x)
                {
                    bool inside = x >= 30 && x < 120 && y >= 10 && y < 80;
                    if (!inside && pixels[y * (TW + 2 * GUARD) + x] != 0xABCDEF)
                        ++outside;
                }
            check(!outside, "nothing is drawn outside the clip", outside, p);
        }
    /* a clip larger than the target and no map, no source pixels */
    glass_target_t loose = {pixels, TW, TH, TW + 2 * GUARD, -100, -100, 1000, 1000};
    glass_source_t source = {stripes, 64, 64, 64, 0, 0, 0};
    glass_look_t look = {GLASS_FULL, 0, 0, 256, 256, 256, 0, 256, 0, 0, 0, 0, 0};
    for (size_t i = 0; i < sizeof(frame) / 4; ++i)
        frame[i] = 0xABCDEF;
    glass_draw(glass_map(400, 300, 50, &lenses[9]), -100, -100, &source, &loose, &look);
    int outside = 0;
    for (int y = -GUARD; y < TH + GUARD; ++y)
        for (int x = -GUARD; x < TW + GUARD; ++x)
            if ((x < 0 || x >= TW || y < 0 || y >= TH) && pixels[y * (TW + 2 * GUARD) + x] != 0xABCDEF)
                ++outside;
    check(!outside, "a clip wider than the target is cut to it", outside, 0);
    check(glass_draw(0, 0, 0, &source, &loose, &look) == 128, "no map draws nothing", 0, 0);
    glass_source_t empty = {0, 0, 0, 0, 0, 0, 0};
    check(glass_draw(glass_map(10, 10, 5, &lenses[0]), 0, 0, &empty, &loose, &look) == 128, "no source draws nothing", 0, 0);
}

static void test_shine(void)
{
    static uint8_t memory[1 << 20];
    glass_cache_init(memory, sizeof(memory));
    static uint32_t frame[(TH + 2 * GUARD) * (TW + 2 * GUARD)];
    uint32_t *pixels = frame + GUARD * (TW + 2 * GUARD) + GUARD;
    const glass_map_t *map = glass_map(120, 60, 30, &lenses[0]);
    for (int quality = GLASS_SIMPLE; quality <= GLASS_FULL; ++quality)
    {
        for (size_t i = 0; i < sizeof(frame) / 4; ++i)
            frame[i] = 0x7F404040;
        glass_target_t target = {pixels, TW, TH, TW + 2 * GUARD, 10, 0, 140, TH};
        /* light from the top left */
        glass_look_t look = {quality, 0, 0, 256, 0, 256, -181, -181, 0, 0, 0, 0, 0};
        glass_shine(map, 20, 20, &target, &look);
        int outside = 0, inner = 0, high = 0;
        for (int y = -GUARD; y < TH + GUARD; ++y)
            for (int x = -GUARD; x < TW + GUARD; ++x)
            {
                uint32_t c = pixels[y * (TW + 2 * GUARD) + x];
                bool in_box = x >= 20 && x < 140 && y >= 20 && y < 80 && x >= 10 && x < 150;
                if (!in_box && c != 0x7F404040)
                    ++outside;
                if ((c >> 24) != 0x7F)
                    ++high;
                if (in_box)
                {
                    int i = x - 20, j = y - 20;
                    float d = glass_rounded_box(i + 0.5f, j + 0.5f, 120, 60, 30, 0, 0);
                    if (d < -6.5f && c != 0x7F404040)
                        ++inner;
                }
            }
        check(!outside && !inner && !high, "light only on the band, inside the clip, top byte kept", outside + inner, high);
        /* the rim in the middle of the top edge (toward the light), of the bottom edge and of
           the round left end, each one pixel deep: the sides never shine, only the top and, in
           Full, more weakly the bottom */
        int stride = TW + 2 * GUARD;
        uint32_t lit = pixels[20 * stride + 80], under = pixels[79 * stride + 80], side = pixels[50 * stride + 20];
        uint32_t corner = pixels[(20 + 9) * stride + 20 + 9];
        if (quality != GLASS_SIMPLE)
        {
            check((lit & 255u) > (side & 255u) + 40u, "the top edge shines, the side does not", lit & 255u, side & 255u);
            check((side & 255u) < 0x60u, "no shine on the side", side & 255u, 0);
            check((corner & 255u) < (lit & 255u), "the shine fades toward the round end", corner & 255u, lit & 255u);
        }
        if (quality == GLASS_MEDIUM)
            check((under & 255u) <= (side & 255u) + 3u && (side & 255u) <= (under & 255u) + 3u, "Medium: only the top shines", under & 255u, side & 255u);
        if (quality == GLASS_FULL)
            check((under & 255u) > (side & 255u) && (under & 255u) < (lit & 255u), "Full: the bottom shines less",
                  under & 255u, lit & 255u);
        if (quality == GLASS_SIMPLE)
            check((lit & 255u) <= (side & 255u) + 3u && (side & 255u) <= (lit & 255u) + 3u, "Simple has an even rim", lit & 255u, side & 255u);
    }
}

/* Adaptive tint, the contrast layer and the light that follows the pointer */
static void test_adaptive(void)
{
    /* backdrop: a source half black, half white, measured over each half and both */
    static uint32_t half[16 * 16];
    for (int i = 0; i < 16 * 16; ++i)
        half[i] = (i % 16) < 8 ? 0x000000u : 0xFFFFFFu;
    glass_source_t source = {half, 16, 16, 16, 100, 50, 0};
    check(glass_backdrop(&source, 100, 50, 8, 16) < 20u, "black half is dark", glass_backdrop(&source, 100, 50, 8, 16), 0);
    check(glass_backdrop(&source, 108, 50, 8, 16) > 235u, "white half is light", glass_backdrop(&source, 108, 50, 8, 16), 0);
    unsigned both = glass_backdrop(&source, 100, 50, 16, 16);
    check(both > 100u && both < 155u, "both halves are between", both, 0);
    check(glass_backdrop(&source, 100, 50, 0, 16) == 128u && glass_backdrop(0, 0, 0, 4, 4) == 128u,
          "no box or no source", 0, 0);
    /* far outside the source it is clamped, never read past it (ASan) */
    (void)glass_backdrop(&source, -100000, 100000, 1 << 20, 1 << 20);
    source.shift = 3;
    (void)glass_backdrop(&source, -5, -5, 4000, 4000);

    /* hysteresis: only the far ends switch, between them the tone stays */
    int tone = GLASS_TONE_LIGHT;
    int switches = 0;
    unsigned walk[] = {200, 150, 100, 81, 79, 100, 150, 164, 166, 120, 90, 60, 170, 255, 0};
    for (unsigned i = 0; i < sizeof(walk) / sizeof(walk[0]); ++i)
    {
        int next = glass_tone(walk[i], tone);
        switches += next != tone;
        if (walk[i] > GLASS_DARK_BELOW && walk[i] < GLASS_LIGHT_ABOVE + 1)
            check(next == tone, "between the thresholds the tone stays", walk[i], next);
        tone = next;
    }
    check(switches == 5, "five switches on the walk (79, 166, 60, 170, 0)", switches, 5);
    check(glass_tone(0, 0) == GLASS_TONE_DARK && glass_tone(255, 0) == GLASS_TONE_LIGHT && glass_tone(120, 0) == GLASS_TONE_LIGHT,
          "tone from nothing", 0, 0);

    /* contrast: similar backdrops keep the amount, opposite ones make the glass solid, and it
       never goes down or past 256 */
    for (unsigned amount = 0; amount <= 256; amount += 16)
    {
        unsigned previous = 0;
        for (unsigned backdrop = 255; backdrop + 1 > 0 && backdrop <= 255; --backdrop)
        {
            unsigned got = glass_contrast_amount(amount, 0xFFFFFFu, backdrop);
            check(got >= amount && got <= 256u, "contrast amount in range", amount, got);
            check(got >= previous, "darker backdrop under white glass: more solid", previous, got);
            previous = got;
            if (backdrop >= 255u - GLASS_CONTRAST_FROM)
                check(got == amount, "close enough: amount kept", amount, got);
            if (backdrop == 0)
                break;
        }
        check(glass_contrast_amount(amount, 0xFFFFFFu, 0) == 256u, "opposite: all tint", amount, 0);
    }

    /* pointer light: unit length, one of the 64 directions, toward the pointer with all
       weight, unchanged with none, and never NaN for odd input */
    int lx = -222, ly = -128;
    glass_pointer_light(&lx, &ly, 0, 0, 0, 0, 0);
    double length = sqrt((double)lx * lx + (double)ly * ly);
    check(fabs(length - 256) < 2, "snapped light is 256 long", length, 256);
    int bx = lx, by = ly;
    check(bx < 0 && by < 0, "no weight: still from the top left", bx, by);
    lx = -222, ly = -128;
    glass_pointer_light(&lx, &ly, 100, 100, 300, 100, 256);
    check(lx == 256 && ly == 0, "all weight: toward the pointer at the right", lx, ly);
    lx = -222, ly = -128;
    glass_pointer_light(&lx, &ly, 100, 100, 100, 400, 256);
    check(lx == 0 && ly == 256, "all weight: toward the pointer below", lx, ly);
    lx = 0, ly = 0;
    glass_pointer_light(&lx, &ly, 0, 0, 0, 0, 128);
    check(lx != 0 || ly != 0, "no light given: a default one", lx, ly);
    lx = 256, ly = 0;
    glass_pointer_light(&lx, &ly, 0, 0, -10, 0, 128);
    check(lx * lx + ly * ly > 250 * 250, "pointer against the light: still a direction", lx, ly);
    for (int i = 0; i < 2000; ++i)
    {
        lx = rand() % 2001 - 1000, ly = rand() % 2001 - 1000;
        glass_pointer_light(&lx, &ly, rand() % 4000 - 2000, rand() % 4000 - 2000, rand() % 4000 - 2000,
                            rand() % 4000 - 2000, (unsigned)(rand() % 400));
        int found = 0;
        for (int k = 0; k < 64; ++k)
            found |= glass_directions[k][0] == lx && glass_directions[k][1] == ly;
        check(found, "always one of the 64 directions", lx, ly);
    }
}

/* Touch: the bulge magnifies around its point, stays inside the source and keeps flat colors */
static void test_bulge(void)
{
    enum { W = 120, H = 60 };
    static uint32_t ramp[W * H], out[W * H];
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x)
            ramp[y * W + x] = (uint32_t)(x * 2) << 8; /* green grows to the right */
    glass_lens_t lens = {10, 0, 512, true, false}; /* no refraction: only the bulge moves */
    const glass_map_t *map = glass_map(W, H, 20, &lens);
    check(map != 0, "map for the bulge", 0, 0);
    if (!map)
        return;
    glass_source_t source = {ramp, W, H, W, 0, 0, 0};
    glass_target_t target = {out, W, H, W, 0, 0, W, H};
    glass_look_t look = {.quality = GLASS_MEDIUM, .saturation = 256, .bulge_x = 60, .bulge_y = 30,
                         .bulge_radius = 25, .bulge = 256};
    glass_draw(map, 0, 0, &source, &target, &look);
    /* right of the point the pixel shows what is nearer the point: less green than its own */
    unsigned right = out[30 * W + 70] >> 8 & 255u, left = out[30 * W + 50] >> 8 & 255u;
    check(right < 140u && right > 120u, "right of the point: pulled toward it", right, 140);
    check(left > 100u && left < 120u, "left of the point: pulled toward it", left, 100);
    check((out[30 * W + 60] >> 8 & 255u) == 120u, "the point itself stays", out[30 * W + 60] >> 8 & 255u, 120);
    check((out[30 * W + 95] >> 8 & 255u) == 190u, "outside the radius nothing moves", out[30 * W + 95] >> 8 & 255u, 190);
    /* a flat source stays flat; a point far off and huge radii stay inside the source (ASan) */
    static uint32_t flat[W * H];
    for (int i = 0; i < W * H; ++i)
        flat[i] = 0x336699u;
    glass_source_t plain = {flat, W, H, W, 0, 0, 0};
    int odd[][3] = {{60, 30, 25}, {-5000, 9000, 30000}, {0, 0, 1}, {119, 59, 400}, {60, 30, 0}, {60, 30, -7}};
    for (unsigned k = 0; k < sizeof(odd) / sizeof(odd[0]); ++k)
    {
        look.bulge_x = odd[k][0], look.bulge_y = odd[k][1], look.bulge_radius = odd[k][2];
        memset(out, 0, sizeof(out));
        glass_draw(map, 0, 0, &plain, &target, &look);
        check((out[30 * W + 60] & 0xFFFFFFu) == 0x336699u, "flat stays flat under the bulge", k, out[30 * W + 60]);
    }
}

/* The texture of the GPU's lens (G4c): the whole map mirrored from its quarter, moves in 1/4
   pixels within 1/8 of the map's, the cover as it is; too strong a lens has none */
static void test_texture(void)
{
    static uint8_t memory[4u << 20];
    glass_cache_init(memory, sizeof(memory));
    glass_lens_t lens = {.bevel = 18, .height = 22, .falloff = 512};
    const glass_map_t *map = glass_map(150, 60, 30, &lens);
    static uint32_t texture[150 * 60];
    check(map && glass_lens_texture(map, texture, 150), "a lens's texture is made", 0, 0);
    int worst = 0;
    bool covers = true, mirrored = true;
    for (int j = 0; map && j < map->height; ++j)
        for (int i = 0; i < map->width; ++i)
        {
            int mx = i < map->quarter_width ? 1 : -1, my = j < map->quarter_height ? 1 : -1;
            const glass_texel_t *t = &map->texels[(my > 0 ? j : map->height - 1 - j) * map->quarter_width +
                                                  (mx > 0 ? i : map->width - 1 - i)];
            uint32_t p = texture[j * 150 + i];
            int dx = (int)(p >> 16 & 255u) - 128, dy = (int)(p >> 8 & 255u) - 128;
            int ex = abs(dx * 4 - t->dx * mx), ey = abs(dy * 4 - t->dy * my);
            worst = ex > worst ? ex : ey > worst ? ey : worst;
            covers &= (p >> 24) == t->cover && (p & 0xFFu) == 0;
            /* the right half moves the other way */
            uint32_t q = texture[j * 150 + 149 - i];
            mirrored &= (int)(q >> 16 & 255u) - 128 == -dx || abs(dx * 4) <= 2;
        }
    check(worst <= 2, "texture moves are the map's to 1/8 pixel", worst, 2);
    check(covers, "texture cover is the map's", 0, 0);
    check(mirrored, "texture mirrors the quarter", 0, 0);
    glass_lens_t strong = {.bevel = 30, .height = 60, .falloff = 512};
    static uint32_t large[300 * 200];
    const glass_map_t *far = glass_map(300, 200, 40, &strong); /* not made smaller: short side above 110 */
    check(far && !glass_lens_texture(far, large, 300), "a lens moving more than 31 pixels has no texture", 0, 0);
    check(map && !glass_lens_texture(map, texture, 100), "nor a stride narrower than the map", 0, 0);
}

int main(void)
{
    srand(1);
    test_shape();
    test_profile();
    test_maps();
    test_cache();
    test_draw();
    test_shine();
    test_adaptive();
    test_bulge();
    test_texture();
    printf("%s glass: %d checks, %d failed\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
