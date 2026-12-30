/* Host test of draw lists (src/include/draw_list.h, apps/gui/lib/gfx.c), built with
   AddressSanitizer and UBSan by make check: a scene that uses every drawing call of gfx (fills,
   gradients, text in each font and size, code page 437 glyphs, icons of pixel letters and in
   colour, pictures from stable memory and copied ones, soft shapes, shadows, lenses and glass,
   clips, a second target and a barrier before pixels written by hand) is drawn once at once
   and once recorded and replayed, with a roomy list and with lists so small they flush often:
   the pictures must be equal pixel for pixel. Then a list's commands, unknown commands, cut
   commands and pictures too large for a list, and with a pretend GPU (app_api->gpu) what gfx
   gives it and what it keeps.

       test_draw GLYPHS.DAT */
#include "gui.h"
#include "gui_internal.h"
#include "ui.h"
#include "log_api.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, failures;

static void check(bool ok, const char *what)
{
    ++checks;
    if (!ok)
    {
        ++failures;
        printf("FAIL %s\n", what);
    }
}

/* ------------------------------------------------------------------ what gfx needs */

static int32_t host_shm_create(uint32_t size, uint32_t peer, uintptr_t *address)
{
    (void)peer;
    void *memory = calloc(1, size);
    *address = (uintptr_t)memory;
    return memory ? 1 : -1;
}

static int32_t host_shm_map(uint32_t id, uintptr_t *address, uint32_t *size)
{
    (void)id, (void)address, (void)size;
    return -1;
}

static int32_t host_shm_unmap(uint32_t id)
{
    (void)id;
    return 0;
}

static bool host_video_font(uint8_t glyphs[VIDEO_FONT_SIZE])
{
    for (unsigned i = 0; i < VIDEO_FONT_SIZE; ++i)
        glyphs[i] = (uint8_t)(i * 37u ^ i >> 3);
    return true;
}

/* A GPU for gfx's routing (stage G3): it draws requests as the kernel's 3D pipeline would,
   into the memory of the two shm ids the test gives out */
static struct
{
    bool on, gone;          /* draws; answers PROCESS_NO_GPU */
    uint32_t calls, ops;    /* GPU_DRAW calls, rectangles */
    uint8_t *memory[3];     /* by shm id 1, 2 */
    uint32_t bytes[3];
    gpu_op_t last;
} fake = {.on = true}; /* on from the start: gfx asks once */

static int32_t host_gpu(uint32_t op, uintptr_t a, uint32_t b)
{
    (void)b;
    if (op == GPU_INFO)
    {
        uint32_t *info = (uint32_t *)a;
        info[0] = fake.on ? 1u : 0u;
        info[1] = info[2] = 0;
        info[3] = GPU_FASTER_COPIES | GPU_FASTER_FILLS | GPU_HAS_KEEP;
        return 0;
    }
    if (op != GPU_DRAW)
        return PROCESS_INVALID;
    ++fake.calls;
    if (fake.gone)
        return PROCESS_NO_GPU;
    const gpu_draw_t *request = (const gpu_draw_t *)a;
    const gpu_surface_t *t = &request->target;
    if (t->shm < 1 || t->shm > 2 || (uint64_t)t->offset + (uint64_t)(t->height - 1u) * t->pitch + t->width * 4u > fake.bytes[t->shm])
        return PROCESS_INVALID;
    for (uint32_t i = 0; i < request->count; ++i)
    {
        const gpu_op_t *o = &request->ops[i];
        fake.last = *o;
        ++fake.ops;
        const gpu_surface_t *s = &o->source;
        if (!o->solid && (s->shm < 1 || s->shm > 2 ||
                          (uint64_t)s->offset + (uint64_t)(s->height - 1u) * s->pitch + s->width * 4u > fake.bytes[s->shm]))
            return PROCESS_INVALID;
        int left = o->x > o->cx ? o->x : o->cx, top = o->y > o->cy ? o->y : o->cy;
        int right = o->x + o->w < o->cx + o->cw ? o->x + o->w : o->cx + o->cw;
        int bottom = o->y + o->h < o->cy + o->ch ? o->y + o->h : o->cy + o->ch;
        left = left > 0 ? left : 0, top = top > 0 ? top : 0;
        right = right < (int)t->width ? right : (int)t->width, bottom = bottom < (int)t->height ? bottom : (int)t->height;
        for (int y = top; y < bottom; ++y)
            for (int x = left; x < right; ++x)
            {
                uint32_t *to = (uint32_t *)(fake.memory[t->shm] + t->offset + (uint32_t)y * t->pitch) + x;
                uint32_t from = o->color;
                if (!o->solid)
                {
                    int sx = o->sx + (int)(((int64_t)(x - o->x) * 2 + 1) * o->sw / (2 * (int64_t)o->w));
                    int sy = o->sy + (int)(((int64_t)(y - o->y) * 2 + 1) * o->sh / (2 * (int64_t)o->h));
                    from = *((const uint32_t *)(fake.memory[s->shm] + s->offset + (uint32_t)sy * s->pitch) + sx);
                }
                if (o->mode == GPU_OVER_KEEP)
                {
                    /* colours blended as the processor rounds them, the alpha byte kept */
                    uint32_t a = from >> 24, out = *to & 0xFF000000u;
                    for (unsigned shift = 0; shift < 24; shift += 8)
                    {
                        uint32_t sc = from >> shift & 255u, dc = *to >> shift & 255u;
                        out |= (o->solid ? (dc * (256u - a) + sc * a) >> 8 : (sc * a + dc * (255u - a)) / 255u) << shift;
                    }
                    *to = out;
                    continue;
                }
                *to = from;
            }
    }
    return 0;
}

static char last_log[200];

static int32_t host_log(uint32_t op, uintptr_t a, uint32_t b)
{
    (void)b;
    if (op == LOG_ADD)
        snprintf(last_log, sizeof(last_log), "%s", (const char *)a);
    return 0;
}

static app_api_t host_api = {.version = 19, .shm_create = host_shm_create, .shm_map = host_shm_map,
                             .shm_unmap = host_shm_unmap, .video_font = host_video_font, .gpu = host_gpu,
                             .log = host_log};
const app_api_t *app_api = &host_api;

static gui_theme_t theme_data;
const gui_theme_t *theme = &theme_data;

static ui_glass_t glass_style = {.lens = {20, 24, 512, false, false},
                                 .control = {12, 10, 512, true, false},
                                 .quality = GLASS_FULL,
                                 .saturation = 300,
                                 .dispersion = 64,
                                 .specular = 200,
                                 .noise = 3,
                                 .light_x = -120,
                                 .light_y = -200,
                                 .pointer_light = 160,
                                 .bulge = 128,
                                 .smoothing = 10,
                                 .blur = true,
                                 .blur_radius = 3};

const ui_glass_t *ui_glass(void)
{
    return &glass_style;
}

/* Colour icons: the names starting with C have one, drawn from a stable cache as icons.c does */
static uint32_t icon_cache[64 * 64];

bool gui_color_icon(int x, int y, const char *name, int size, bool dimmed)
{
    if (name[0] != 'C' || size > 64)
        return false;
    gfx_argb(x, y, icon_cache, size, size, dimmed ? 120u : 255u);
    return true;
}

/* ------------------------------------------------------------------ the scene */

#define W 320
#define H 240
static uint32_t screen[W * H], second[96 * 64];
static uint32_t picture[40 * 30]; /* a picture that changes after it was drawn (not stable) */
static uint32_t stable_picture[48 * 36];

static app_info_t letters_icon, colour_icon;

static void reset_pictures(void)
{
    for (int i = 0; i < W * H; ++i)
        screen[i] = (uint32_t)(i * 2654435761u) & 0xFFFFFFu;
    for (int i = 0; i < 96 * 64; ++i)
        second[i] = 0x203040u + (uint32_t)i;
    for (int i = 0; i < 40 * 30; ++i)
        picture[i] = (uint32_t)(i % 7 == 0 ? 0x00 : 0x80 + i % 120) << 24 | (uint32_t)i * 0x010203u;
    for (int i = 0; i < 48 * 36; ++i)
        stable_picture[i] = 0xFF000000u | (uint32_t)i * 0x00030507u;
    for (int i = 0; i < 64 * 64; ++i)
        icon_cache[i] = (uint32_t)(i % 5 ? 0xFF : 0x40) << 24 | ((uint32_t)(i * 77u) & 0xFFFFFFu);
}

static void make_icons(void)
{
    letters_icon = (app_info_t){.magic = APP_INFO_MAGIC};
    strcpy(letters_icon.name, "Letters");
    memcpy(letters_icon.keys, "abc", 3);
    letters_icon.colors[0] = 0xFF2040u, letters_icon.colors[1] = 0x40FF20u, letters_icon.colors[2] = 0x2040FFu;
    for (int y = 0; y < APP_ICON_SIZE; ++y)
        for (int x = 0; x < APP_ICON_SIZE; ++x)
            letters_icon.pixels[y][x] = (x + y) % 4 == 0 ? ' ' : "abc"[(x * y) % 3];
    colour_icon = letters_icon;
    strcpy(colour_icon.name, "Colour");
}

static void scene(void)
{
    gfx_bind(screen, W, H);
    gfx_fill(4, 4, 100, 30, 0x336699u);
    gfx_frame(2, 2, 104, 34, 0xFFFFFFu);
    gfx_gradient(110, 4, 90, 40, 0x102030u, 0xF0E0D0u);
    gfx_shade(20, 10, 60, 20);
    gfx_blend(150, 20, 80, 50, 0xFF8000u, 100);
    rect_t clip = {10, 50, 200, 120};
    gfx_set_clip(&clip);
    gfx_text(12, 52, "Zażółć gęślą jaźń — SYtem 😀 漢字", 0xFFFFFFu);
    int old = gfx_font(GFX_FONT_BOLD);
    gfx_text(12, 70, "Bold text, cut by the clip at the right edge of it", 0xFFEE00u);
    gfx_font(GFX_FONT_MONO);
    gfx_text(12, 88, "mono 0123456789 {}[]", 0x00FFAAu);
    gfx_font(old);
    gfx_text_scaled(12, 106, "Big", 2, 0xFFFFFFu);
    gfx_text_scaled(80, 100, "Ag", 3, 0x80C0FFu);
    for (int i = 0; i < 12; ++i)
        gfx_glyph(140 + i * 8, 150, (uint8_t)(0xB0 + i), 0xC0C0C0u);
    rect_t all = {0, 0, W, H};
    gfx_set_clip(&all);
    gfx_icon(220, 4, &letters_icon, false);
    gfx_icon(256, 4, &colour_icon, true);
    gfx_icon_small(220, 40, &letters_icon, true);
    gfx_icon_small(240, 40, &colour_icon, false);
    gfx_icon_sized(260, 40, &letters_icon, 24, false);
    gfx_icon_sized(286, 40, &colour_icon, 28, false);
    gfx_argb(230, 80, picture, 40, 30, 200);
    picture[0] ^= 0xFFFFFFFFu; /* changed after drawing: the list must have kept a copy */
    picture[600] = 0;
    gfx_blit(260, 120, stable_picture + 48 * 2 + 3, 40, 30, 48);
    gfx_argb(200, 170, stable_picture, 48, 36, 255);
    gfx_round_box(10, 180, 80, 40, 10, 0x404040u, 0xFFFFFFu);
    rect_t boxes[3] = {{100, 180, 40, 30}, {135, 185, 30, 25}, {170, 178, 20, 20}};
    int radii[3] = {10, 8, 6};
    gfx_soft_blob(boxes, radii, 3, 10, 0x66CCFFu, 200);
    gfx_soft_round(30, 140, 70, 30, 12, 0xFF3366u, 180);
    gfx_soft_line(10 * 16, 230 * 16, 300 * 16, 160 * 16, 40, 0xFFFFFFu, 255);
    gfx_soft_edge(30, 140, 70, 30, 12, 0x000000u, 60);
    gfx_soft_shadow(150, 100, 60, 40, 10, 8, 80);
    gfx_soft_shadow_behind(150, 100, 60, 40, 10, 8, 80);
    gfx_lens_pointer(180, 120, true);
    gfx_lens(150, 100, 60, 40, 12, 0xFFFFFFu, 60, GFX_LENS_LARGE);
    gfx_lens(220, 200, 50, 24, 12, 0x000000u, 30, 0x80u << 8);
    gfx_glass(40, 60, 120, 60, 14);
    /* a second target, then its picture blitted back */
    gfx_bind(second, 96, 64);
    gfx_fill(0, 0, 96, 10, 0xAA0000u);
    gfx_text(2, 12, "second", 0xFFFFFFu);
    gfx_bind(screen, W, H);
    rect_t lower = {0, 120, W, 120};
    gfx_set_clip(&lower);
    gfx_record_barrier();
    for (int x = 0; x < W; ++x) /* pixels written by hand after the barrier */
        screen[200 * W + x] ^= 0x00FF00u;
    gfx_fill(0, 110, 40, 20, 0x00FF00u); /* half of it outside the clip */
}

static void run_direct(uint32_t *out_screen, uint32_t *out_second)
{
    reset_pictures();
    scene();
    gfx_blit(0, 0, second, 96, 64, 96); /* after the scene the clip is the lower half */
    memcpy(out_screen, screen, sizeof(screen));
    memcpy(out_second, second, sizeof(second));
}

static uint32_t flushes;

static void counting_flush(draw_list_t *list)
{
    ++flushes;
    gfx_replay(list);
}

static void run_recorded(uint32_t capacity, uint32_t *out_screen, uint32_t *out_second)
{
    reset_pictures();
    static uint32_t data[1u << 20];
    draw_list_t list = {.data = data, .capacity = capacity};
    gfx_record_stable(stable_picture, sizeof(stable_picture));
    gfx_record(&list, counting_flush);
    scene();
    gfx_blit(0, 0, second, 96, 64, 96);
    gfx_record(0, 0);
    gfx_record_unstable(stable_picture);
    memcpy(out_screen, screen, sizeof(screen));
    memcpy(out_second, second, sizeof(second));
}

static int differences(const uint32_t *a, const uint32_t *b, int count)
{
    int n = 0;
    for (int i = 0; i < count; ++i)
        n += (a[i] & 0xFFFFFFu) != (b[i] & 0xFFFFFFu);
    return n;
}

/* The processor's gfx_blend before G5, a channel at a time: the faster one must match it */
static void old_blend(uint32_t *pixels, int stride, int x, int y, int w, int h, uint32_t color, unsigned alpha)
{
    for (int row = 0; row < h; ++row)
        for (int column = 0; column < w; ++column)
        {
            uint32_t *pixel = pixels + (y + row) * stride + x + column, old = *pixel;
            if (old >> 24)
                continue; /* clear pixels: soft_put, the same code before and after */
            uint32_t result = 0;
            for (int shift = 0; shift < 24; shift += 8)
                result |= (((old >> shift & 255u) * (256 - alpha) + (color >> shift & 255u) * alpha) >> 8 & 255u) << shift;
            *pixel = result;
        }
}

/* Stage G5: translucent fills and pictures with alpha go to the GPU (GPU_OVER_KEEP) when large and
   over opaque pixels only; the processor's way stays exactly what it was */
static void test_blend_keep(void)
{
    static uint32_t target[W * H], want[W * H], picture_argb[80 * 60];
    static const unsigned alphas[] = {0, 1, 77, 128, 200, 255, 256};
    bool same = true;
    for (unsigned k = 0; k < sizeof(alphas) / sizeof(alphas[0]); ++k)
    {
        for (int i = 0; i < W * H; ++i)
            target[i] = want[i] = (uint32_t)i * 2654435761u >> 8; /* opaque */
        gfx_bind(target, W, H);
        gfx_blend(3, 4, 50, 40, 0x8040C0u + k, alphas[k]); /* not registered: the processor */
        old_blend(want, W, 3, 4, 50, 40, 0x8040C0u + k, alphas[k]);
        same &= memcmp(target, want, sizeof(target)) == 0;
    }
    check(same, "gfx_blend: the processor's faster blend gives the pixels it gave before");

    for (int i = 0; i < W * H; ++i)
        target[i] = want[i] = 0x00203040u + (uint32_t)(i % 97);
    fake.memory[1] = (uint8_t *)target, fake.bytes[1] = sizeof(target);
    fake.on = true;
    gfx_gpu_surface(target, sizeof(target), 1);
    gfx_bind(target, W, H);
    uint32_t calls = fake.calls;
    gfx_blend(10, 10, 100, 60, 0x336699u, 128);
    old_blend(want, W, 10, 10, 100, 60, 0x336699u, 128);
    check(fake.calls == calls + 1 && fake.last.mode == GPU_OVER_KEEP && fake.last.solid && fake.last.color == 0x80336699u &&
              memcmp(target, want, sizeof(target)) == 0,
          "gfx_blend: a large fill over opaque pixels goes to the GPU, keeping the alpha byte");
    gfx_blend(10, 10, 100, 60, 0x336699u, 128); /* the processor's turn while both are measured */
    old_blend(want, W, 10, 10, 100, 60, 0x336699u, 128);
    target[40 * W + 50] |= 0x80000000u; /* one clear pixel under the next fill */
    want[40 * W + 50] = target[40 * W + 50];
    calls = fake.calls;
    gfx_blend(20, 20, 100, 60, 0x102030u, 90);
    check(fake.calls == calls && target[40 * W + 50] >> 24 != 0 && target[30 * W + 30] >> 24 == 0,
          "gfx_blend: over a clear pixel the processor draws (it keeps the clearness right)");
    gfx_blend(0, 0, 30, 30, 0x102030u, 90);
    check(fake.calls == calls, "gfx_blend: a small fill stays with the processor");

    for (int i = 0; i < 80 * 60; ++i)
        picture_argb[i] = (uint32_t)(i % 256) << 24 | 0x00A05010u;
    for (int i = 0; i < W * H; ++i)
        target[i] = 0x00404040u;
    calls = fake.calls;
    gfx_argb(5, 5, picture_argb, 80, 60, 255);
    check(fake.calls == calls, "gfx_argb: a picture the GPU was not given stays with the processor");
    fake.memory[2] = (uint8_t *)picture_argb, fake.bytes[2] = sizeof(picture_argb);
    gfx_gpu_surface(picture_argb, sizeof(picture_argb), 2);
    for (int i = 0; i < W * H; ++i)
        want[i] = target[i];
    gfx_bind(want, W, H); /* not registered: the processor's pixels */
    gfx_argb(100, 50, picture_argb, 80, 60, 255);
    gfx_bind(target, W, H);
    gfx_argb(100, 50, picture_argb, 80, 60, 255);
    check(fake.calls == calls + 1 && fake.last.mode == GPU_OVER_KEEP && !fake.last.solid &&
              memcmp(target, want, sizeof(target)) == 0,
          "gfx_argb: a large picture with alpha from GPU memory goes to the GPU, the same pixels");
    calls = fake.calls;
    gfx_argb(100, 50, picture_argb, 80, 60, 120);
    check(fake.calls == calls, "gfx_argb: a faded picture stays with the processor");

    /* G7: a video's picture (alpha 255) stretched by the GPU into a window keeps its clear bytes */
    for (int i = 0; i < 80 * 60; ++i)
        picture_argb[i] = 0xFF000000u | (uint32_t)i * 2654435761u >> 8;
    for (int i = 0; i < W * H; ++i)
        target[i] = 0x00101010u;
    calls = fake.calls;
    bool drawn = gfx_stretch_opaque(20, 10, 160, 120, picture_argb, 80, 60, 80);
    bool kept = true;
    for (int y = 10; y < 130; ++y)
        for (int x = 20; x < 180; ++x)
            kept &= target[y * W + x] == (picture_argb[(y - 10) / 2 * 80 + (x - 20) / 2] & 0xFFFFFFu);
    check(drawn && fake.calls == calls + 1 && fake.last.mode == GPU_OVER_KEEP && fake.last.linear && !fake.last.solid &&
              fake.last.sw == 80 && fake.last.w == 160 && kept && target[5 * W + 5] == 0x00101010u,
          "gfx_stretch_opaque: a video picture is stretched by the GPU, bilinear, the window's clear bytes kept");
    target[60 * W + 60] |= 0x40000000u;
    calls = fake.calls;
    check(!gfx_stretch_opaque(20, 10, 160, 120, picture_argb, 80, 60, 80) && fake.calls == calls,
          "gfx_stretch_opaque: over a clear pixel it is the caller's");
    target[60 * W + 60] &= 0xFFFFFFu;
    check(!gfx_stretch_opaque(20, 10, 40, 30, picture_argb, 80, 60, 80) && fake.calls == calls,
          "gfx_stretch_opaque: a small picture is the caller's");
    gfx_gpu_forget(picture_argb);
    check(!gfx_stretch_opaque(20, 10, 160, 120, picture_argb, 80, 60, 80) && fake.calls == calls,
          "gfx_stretch_opaque: a picture the GPU was not given is the caller's");
    gfx_gpu_forget(target);
}

/* Stage G3: large fills and copies between registered surfaces go to the GPU, the same pixels
   as the processor's; anything else, and everything once the GPU is gone, stays with it */
static void test_gpu_routing(void)
{
    static uint32_t target[W * H], cpu[W * H], source[200 * 150];
    for (int i = 0; i < 200 * 150; ++i)
        source[i] = 0xFF000000u | (uint32_t)(i * 2654435761u >> 8);
    fake.memory[1] = (uint8_t *)target, fake.bytes[1] = sizeof(target);
    fake.memory[2] = (uint8_t *)source, fake.bytes[2] = sizeof(source);
    fake.on = true;
    uint32_t calls_before = fake.calls, draws_before = gfx_gpu_draws();
    check(gfx_gpu(), "the GPU draws when GPU_INFO says so");
    /* the same scene with the processor, then with the GPU */
    for (int pass = 0; pass < 2; ++pass)
    {
        uint32_t *pixels = pass ? target : cpu;
        memset(pixels, 0x33, sizeof(target));
        if (pass)
        {
            gfx_gpu_surface(target, sizeof(target), 1);
            gfx_gpu_surface(source, sizeof(source), 2);
        }
        gfx_bind(pixels, W, H);
        rect_t clip = {10, 12, W - 30, H - 20};
        gfx_set_clip(&clip);
        gfx_fill(-20, -20, 150, 100, 0x00ABCDEFu);       /* large, partly outside */
        gfx_fill(5, 5, 20, 20, 0x00112233u);            /* small: the processor */
        gfx_blit(30, 40, source + 200 * 10 + 7, 120, 90, 200); /* part of the source */
        gfx_blit(W - 160, H - 120, source, 150, 100, 200); /* cut by the clip */
        rect_t all = {0, 0, W, H};
        gfx_set_clip(&all);
        if (pass)
        {
            gfx_gpu_forget(target);
            gfx_gpu_forget(source);
        }
    }
    check(differences(cpu, target, W * H) == 0, "fills and copies on the GPU give the processor's pixels");
    check(fake.calls - calls_before == 3 && gfx_gpu_draws() - draws_before == 3, "the large ones went to the GPU, the small one did not");
    check(fake.last.cx == 10 && fake.last.cy == 12 && fake.last.cw == W - 30 && fake.last.ch == H - 20 &&
              fake.last.source.offset == 0 && fake.last.source.pitch == 800 && fake.last.source.width == 150,
          "with the clip and the source as a surface");

    /* not registered: the processor */
    uint32_t calls = fake.calls;
    gfx_bind(target, W, H);
    gfx_fill(0, 0, 200, 200, 1);
    check(fake.calls == calls, "nothing goes to the GPU for memory it was not given");

    /* gfx_stretch: only with the GPU */
    gfx_gpu_surface(target, sizeof(target), 1);
    gfx_gpu_surface(source, sizeof(source), 2);
    gfx_bind(target, W, H);
    check(gfx_stretch(0, 0, 100, 75, source, 200, 150, 200, 255, true) && fake.last.mode == GPU_COPY &&
              fake.last.linear && fake.last.sw == 200 && target[0] == source[201] && target[74 * W + 99] == source[149 * 200 + 199],
          "a stretch at full alpha is a copy");
    check(gfx_stretch(0, 0, 100, 75, source, 200, 150, 200, 128, false) && fake.last.mode == GPU_FADE && fake.last.alpha == 128,
          "at less a fade");
    check(!gfx_stretch(0, 0, 10, 10, source, 200, 150, 200, 255, false), "a small one the caller draws");
    static uint32_t elsewhere[16 * 16];
    check(!gfx_stretch(0, 0, 100, 100, elsewhere, 16, 16, 16, 255, false), "as one from memory the GPU was not given");
    draw_list_t list = {.data = (uint32_t[64]){0}, .capacity = 64};
    calls = fake.calls;
    gfx_record(&list, 0);
    gfx_fill(0, 0, 200, 200, 2);
    check(fake.calls == calls, "nor while a list records");
    gfx_record(0, 0); /* its replay may */
    calls = fake.calls;

    /* the GPU or the processor for a kind of work: by turns, then the faster per pixel */
    {
        gfx_gpu_choice_t faster_gpu = {.name = "testing"}, faster_cpu = {.name = "other"};
        bool turns = true;
        for (int i = 0; i < 32; ++i)
        {
            bool gpu = gfx_gpu_choose(&faster_gpu);
            turns &= gpu == (i % 2 == 0);
            gfx_gpu_measured(&faster_gpu, gpu, gpu ? 1000u : 3000u, 100u);
        }
        check(turns, "choice: the GPU and the processor by turns at first");
        check(faster_gpu.decided && faster_gpu.gpu && gfx_gpu_choose(&faster_gpu) &&
                  strstr(last_log, "testing: the GPU 1000, the processor 3000 cycles per 100 pixels, the GPU draws it"),
              "choice: then the faster per pixel, and the log says so");
        for (int i = 0; i < 32; ++i)
        {
            bool gpu = gfx_gpu_choose(&faster_cpu);
            gfx_gpu_measured(&faster_cpu, gpu, gpu ? 5000u : 3000u, 100u);
        }
        check(faster_cpu.decided && !faster_cpu.gpu && !gfx_gpu_choose(&faster_cpu) && strstr(last_log, "other:"),
              "choice: the processor when it is faster");
        gfx_gpu_measured(&faster_gpu, false, 1u, 1000u);
        check(faster_gpu.gpu && faster_gpu.tries[0] == 16u, "choice: it stays once made");
    }

    /* gfx_gpu_draw: into a target that is not bound, with its own clip */
    {
        static uint32_t other[40 * 30];
        fake.memory[2] = (uint8_t *)other, fake.bytes[2] = sizeof(other);
        gfx_gpu_forget(source);
        gfx_gpu_surface(other, sizeof(other), 2);
        gpu_op_t fill = {.mode = GPU_COPY, .solid = 1, .color = 0xFFABCDEFu, .x = 0, .y = 0, .w = 40, .h = 30,
                         .cx = 5, .cy = 6, .cw = 10, .ch = 4};
        memset(other, 0, sizeof(other));
        check(gfx_gpu_draw(other, 40, 30, 40, &fill, 1) && other[6 * 40 + 5] == 0xFFABCDEFu && other[9 * 40 + 14] == 0xFFABCDEFu &&
                  other[10 * 40 + 14] == 0 && other[6 * 40 + 15] == 0 && other[0] == 0,
              "gfx_gpu_draw: any registered target, inside the clip");
        gpu_surface_t s;
        check(gfx_gpu_source(other + 40, 39, 29, 40, &s) && s.shm == 2 && s.offset == 160 && s.pitch == 160 &&
                  !gfx_gpu_source(other + 40, 40, 30, 40, &s),
              "gfx_gpu_source: a picture inside registered memory only");
        gfx_gpu_forget(other);
        gfx_gpu_surface(source, sizeof(source), 2);
        fake.memory[2] = (uint8_t *)source, fake.bytes[2] = sizeof(source);
    }

    calls = fake.calls;
    /* the GPU stops: the processor takes over at once, and for good */
    fake.gone = true;
    gfx_fill(0, 0, 200, 200, 0x00445566u);
    check(target[100 * W + 100] == 0x00445566u && fake.calls == calls + 1 && !gfx_gpu(), "PROCESS_NO_GPU falls back");
    gfx_fill(0, 0, 200, 200, 0x00445567u);
    check(fake.calls == calls + 1 && target[100 * W + 100] == 0x00445567u, "and the GPU is not asked again");
    gfx_gpu_forget(target);
    gfx_gpu_forget(source);
}

/* Runs of one translucency for the GPU's frost (G4) */
static int runs_seen;
static uint8_t runs_cover[60][100];
static bool runs_take(void *context, rect_t box, uint32_t a)
{
    (void)context;
    ++runs_seen;
    for (int y = box.y - 300; y < box.y - 300 + box.h; ++y) /* the window is at (200, 300) */
        for (int x = box.x - 200; x < box.x - 200 + box.w; ++x)
            if (y >= 0 && y < 60 && x >= 0 && x < 100)
                runs_cover[y][x] += a == 128u || a == 64u ? 1u : 100u;
    return true;
}

static bool runs_stop(void *context, rect_t box, uint32_t a)
{
    (void)context, (void)box, (void)a;
    return false;
}

/* gfx_halve and the blur, packed, against one channel at a time */
static void test_glass_blur(void)
{
    enum { BW = 37, BH = 23 };
    static uint32_t picture[BW * BH], small[BW * BH], spare[BW * BH], packed[BW * BH], plain[BW * BH], help[BW * BH];
    uint32_t seed = 12345u;
    for (int i = 0; i < BW * BH; ++i)
    {
        seed = seed * 1103515245u + 12345u;
        picture[i] = seed ^ (seed >> 13);
    }
    picture[0] = 0xFFFFFFFFu, picture[1] = 0x00FFFFFFu, picture[BW] = 0xFF000000u;
    bool same = true;
    for (int w = 1; w <= BW; w += 3)
        for (int h = 1; h <= BH; h += 4)
        {
            int small_w = (w + 1) / 2, small_h = (h + 1) / 2;
            gfx_halve(picture, BW, w, h, small, small_w, small_h);
            for (int y = 0; y < small_h; ++y)
                for (int x = 0; x < small_w; ++x)
                {
                    unsigned sums[3] = {0, 0, 0};
                    for (int k = 0; k < 4; ++k)
                    {
                        int px = 2 * x + (k & 1) < w - 1 ? 2 * x + (k & 1) : w - 1;
                        int py = 2 * y + (k >> 1) < h - 1 ? 2 * y + (k >> 1) : h - 1;
                        for (int c = 0; c < 3; ++c)
                            sums[c] += picture[py * BW + px] >> (8 * c) & 255u;
                    }
                    same &= small[y * small_w + x] == ((sums[0] / 4) | (sums[1] / 4) << 8 | (sums[2] / 4) << 16);
                }
        }
    check(same, "gfx_halve: each pixel the average of four, alpha 0, the edges repeated, at any size");
    same = true;
    for (int radius = 1; radius <= 12; ++radius)
    {
        gfx_blur_pass(picture, spare, BW, BH, 1, BW, radius);
        gfx_blur_columns(spare, packed, BW, BH, radius);
        /* one channel at a time: the average of 2 radius + 1 along rows, then down columns */
        for (int pass = 0; pass < 2; ++pass)
            for (int y = 0; y < BH; ++y)
                for (int x = 0; x < BW; ++x)
                {
                    uint32_t value = 0;
                    for (int c = 0; c < 3; ++c)
                    {
                        unsigned sum = 0;
                        for (int k = -radius; k <= radius; ++k)
                        {
                            int i = pass ? y + k : x + k, count = pass ? BH : BW;
                            i = i < 0 ? 0 : i >= count ? count - 1 : i;
                            sum += (pass ? help[i * BW + x] : picture[y * BW + i]) >> (8 * c) & 255u;
                        }
                        value |= (sum / (unsigned)(2 * radius + 1)) << (8 * c);
                    }
                    (pass ? plain : help)[y * BW + x] = value;
                }
        same &= memcmp(packed, plain, sizeof(plain)) == 0;
        /* a column blur by blur_pass (as wider pictures get) is the same */
        gfx_blur_pass(spare, help, BH, BW, BW, 1, radius);
        same &= memcmp(packed, help, sizeof(plain)) == 0;
    }
    check(same, "gfx_blur_pass and gfx_blur_columns: the exact box average of radius 1 to 12, edges repeated");
}

static void test_alpha_runs(void)
{
    /* a window at (200, 300): opaque, rows 10..29 one run at 128, rows 30..39 a run at 64 and
       one at 128, a lens over x 40..50 of rows 15..20, a short run, and many narrow ones */
    static uint32_t picture[60 * 100];
    for (int i = 0; i < 60 * 100; ++i)
        picture[i] = 0x00336699u;
    for (int y = 10; y < 40; ++y)
        for (int x = 5; x < 85; ++x)
            picture[y * 100 + x] = (y < 30 || x >= 45 ? 128u : 64u) << 24 | 0x112233u;
    for (int x = 90; x < 99; ++x)
        picture[12 * 100 + x] = 128u << 24; /* 9 pixels: too short */
    for (int x = 0; x < 100; ++x)
        picture[50 * 100 + x] = (x / 10 % 2 ? 128u : 64u) << 24; /* ten runs of 10 */
    rect_t lens = {240, 315, 11, 6};
    static gfx_row_runs_t rows[60];
    memset(runs_cover, 0, sizeof(runs_cover));
    runs_seen = 0;
    rect_t part = {200, 300, 100, 60};
    bool done = gfx_alpha_runs(picture, 100, part, 200, 300, 10, &lens, 1, rows, runs_take, 0);
    /* every translucent pixel of a run of 10 or more, outside the lens, exactly once */
    bool exact = true;
    for (int y = 0; y < 60; ++y)
        for (int x = 0; x < 100; ++x)
        {
            uint32_t a = picture[y * 100 + x] >> 24;
            bool in_lens = x + 200 >= 240 && x + 200 < 251 && y + 300 >= 315 && y + 300 < 321;
            bool want = a && a != 255u && !in_lens && !(y == 12 && x >= 90) && (y != 50 || x < 40);
            exact &= runs_cover[y][x] == (want ? 1u : 0u);
        }
    bool rows_ok = rows[12].count == 1 && rows[12].from[0] == 205 && rows[12].to[0] == 285 && rows[17].count == 2 &&
                   rows[17].to[0] == 240 && rows[17].from[1] == 251 && rows[35].count == 2 && rows[50].count == GFX_ROW_RUNS &&
                   rows[0].count == 0;
    check(done && rows_ok, "runs: each row knows its runs, split by a lens, up to GFX_ROW_RUNS");
    check(exact, "runs: the rectangles cover each translucent pixel of a long run outside lenses once");
    /* rows 10..14, two beside the lens, 21..29, the two of rows 30..39, four of row 50 */
    check(runs_seen == 10, "runs: equal runs of rows that follow each other are one rectangle");
    check(!gfx_alpha_runs(picture, 100, part, 200, 300, 10, &lens, 1, rows, runs_stop, 0), "runs: out can stop it");
}

/* The GPU or the processor, measured (G4) */
static void test_gpu_choice(void)
{
    static uint32_t target[64 * 64];
    fake.gone = false;
    fake.memory[1] = (uint8_t *)target, fake.bytes[1] = sizeof(target);
    gfx_gpu_surface(target, sizeof(target), 1);
    gpu_op_t op = {.mode = GPU_COPY, .solid = 1, .color = 0x123456u, .x = 8, .y = 8, .w = 16, .h = 16, .cw = 64, .ch = 64};
    check(!gfx_gpu(), "the GPU stays off after PROCESS_NO_GPU");
    gfx_gpu_choice_t choice = {.name = "testing"};
    check(!gfx_gpu_choose(&choice) && !gfx_gpu_draw(target, 64, 64, 64, &op, 1), "without it nothing is chosen or drawn");
    gfx_gpu_forget(target);
}

int main(int argc, char **argv)
{
    if (argc < 2)
    {
        printf("test_draw GLYPHS.DAT\n");
        return 2;
    }
    FILE *file = fopen(argv[1], "rb");
    if (!file)
    {
        printf("test_draw: cannot open %s\n", argv[1]);
        return 2;
    }
    static uint8_t font[16u << 20];
    size_t size = fread(font, 1, sizeof(font), file);
    fclose(file);
    gfx_glyphs_at(font, (uint32_t)size);
    gfx_load_font();
    theme_data.window = 0xF2F2F2u, theme_data.text = 0x202020u;
    make_icons();

    static uint32_t direct[W * H], direct_second[96 * 64], replayed[W * H], replayed_second[96 * 64];
    run_direct(direct, direct_second);
    int changed = 0;
    reset_pictures();
    changed = differences(direct, screen, W * H);
    check(changed > W * H / 4, "the scene draws a good part of the screen");

    flushes = 0;
    run_recorded(1u << 20, replayed, replayed_second);
    check(differences(direct, replayed, W * H) == 0, "a roomy list replays the scene pixel for pixel");
    check(differences(direct_second, replayed_second, 96 * 64) == 0, "and the second target too");
    check(flushes == 2, "a roomy list flushes at the barrier and when recording stops");
    check(gfx_direct_draws() == 0, "nothing was drawn past the list");

    static const uint32_t small[] = {600, 2000, 300, 120};
    for (unsigned i = 0; i < sizeof(small) / sizeof(small[0]); ++i)
    {
        flushes = 0;
        uint32_t before = gfx_direct_draws();
        run_recorded(small[i], replayed, replayed_second);
        char what[96];
        snprintf(what, sizeof(what), "a list of %u dwords replays the scene pixel for pixel", small[i]);
        check(differences(direct, replayed, W * H) == 0 && differences(direct_second, replayed_second, 96 * 64) == 0,
              what);
        snprintf(what, sizeof(what), "a list of %u dwords flushes many times", small[i]);
        check(flushes > 3, what);
        if (small[i] <= 300)
            check(gfx_direct_draws() > before, "calls too large for a tiny list are drawn at once, in order");
    }

    /* the commands themselves */
    static uint32_t data[4096];
    draw_list_t list = {.data = data, .capacity = 4096};
    gfx_bind(screen, W, H);
    gfx_record(&list, 0);
    gfx_fill(1, 2, 3, 4, 0x123456u);
    check(list.used == 16u + 6u && DRAW_OP(data[0]) == DRAW_BIND && DRAW_OP(data[5]) == DRAW_CLIP &&
              DRAW_OP(data[10]) == DRAW_FONT && DRAW_OP(data[12]) == DRAW_LENS_POINTER && data[16] == DRAW_HEADER(DRAW_FILL, 6) &&
              data[17] == 1 && data[18] == 2 && data[19] == 3 && data[20] == 4 && data[21] == 0x123456u,
          "a segment starts with the target, clip, font and pointer, then the fill's dwords");
    gfx_fill(-5, -6, 7, 8, 0);
    check((int32_t)data[23] == -5 && (int32_t)data[24] == -6, "negative values are kept");
    gfx_argb(0, 0, picture, 10, 10, 255);
    check(DRAW_OP(data[28]) == DRAW_ARGB_COPY && DRAW_DWORDS(data[28]) == 6u + 100u, "an unstable picture is copied");
    gfx_record(0, 0);
    /* replay skips unknown and cut commands */
    reset_pictures();
    uint32_t odd[] = {DRAW_HEADER(200, 3), 1, 2, DRAW_HEADER(DRAW_FILL, 3), 1, 2, DRAW_HEADER(DRAW_FILL, 6), 0, 0, W, H,
                      0x00ABCDEFu, DRAW_HEADER(DRAW_FILL, 60), 0, 0};
    draw_list_t odd_list = {.data = odd, .capacity = 15, .used = 15};
    gfx_bind(screen, W, H);
    gfx_replay(&odd_list);
    check(screen[0] == 0x00ABCDEFu && screen[W * H - 1] == 0x00ABCDEFu,
          "unknown and too short commands are skipped, the fill after them drawn, a cut one ignored");
    uint32_t zero[] = {0, DRAW_HEADER(DRAW_FILL, 6), 0, 0, 1, 1, 0};
    draw_list_t zero_list = {.data = zero, .capacity = 7, .used = 7};
    gfx_replay(&zero_list);
    check(screen[0] == 0x00ABCDEFu, "a command of length 0 ends the list");

    test_blend_keep();
    test_gpu_routing();
    test_alpha_runs();
    test_glass_blur();
    test_gpu_choice();

    printf("test_draw: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
