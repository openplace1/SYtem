#include "gui.h"
#include "gpu_draw.h"

/* /Tests/GPUBENCH.BIN: measures, on this computer, how fast the processor (the gfx library's
   own code) and the GPU (GPU_DRAW) do the kinds of drawing programs do, in megapixels a
   second, and prints one line for each. It decides which drawing goes to the GPU (README:
   Grafika na GPU). Run it from the shell: no window opens. */

APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .name = "GPU benchmark",
};

#define TW 1024
#define TH 768
#define SW 512
#define SH 512
#define RUN_MS 300u

static uint32_t *target, *cpu_target, *source, *atlas;
static uint8_t over = GPU_OVER; /* GPU_OVER_KEEP where the GPU has it: what gfx uses in windows */
static gpu_surface_t source_surface, atlas_surface;
static char line[160];

static void say(const char *name, uint64_t cpu_pixels, uint32_t cpu_ms, uint64_t gpu_pixels, uint32_t gpu_ms,
                const char *note)
{
    char *at = text_append(line, name);
    at = text_append(at, ": processor ");
    at = text_append_number(at, cpu_ms ? (uint32_t)(cpu_pixels / cpu_ms / 1000u) : 0u);
    at = text_append(at, " Mpx/s, GPU ");
    at = gpu_ms == 0xFFFFFFFFu ? text_append(at, "refused")
                               : text_append(text_append_number(at, gpu_ms ? (uint32_t)(gpu_pixels / gpu_ms / 1000u) : 0u),
                                             " Mpx/s");
    if (note)
        at = text_append(text_append(text_append(at, " ("), note), ")");
    (void)text_append(at, "\n");
    app_api->print(line);
}

typedef void (*cpu_fn)(int round);
typedef int (*gpu_fn)(gpu_op_t *ops, int round); /* fills ops, returns how many */

static uint64_t time_cpu(cpu_fn fn, uint64_t pixels_each, uint32_t *ms)
{
    uint32_t start = app_api->milliseconds(), now = start;
    uint64_t pixels = 0;
    for (int round = 0; now - start < RUN_MS; ++round)
    {
        fn(round);
        pixels += pixels_each;
        now = app_api->milliseconds();
    }
    *ms = now - start;
    return pixels;
}

static uint64_t time_gpu(gpu_fn fn, uint64_t pixels_each, uint32_t *ms)
{
    static gpu_op_t ops[GPU_DRAW_OPS];
    uint32_t start = app_api->milliseconds(), now = start;
    uint64_t pixels = 0;
    for (int round = 0; now - start < RUN_MS; ++round)
    {
        int n = fn(ops, round);
        if (!gfx_gpu_draw(target, TW, TH, TW, ops, n))
        {
            *ms = 0xFFFFFFFFu;
            return 0;
        }
        pixels += pixels_each;
        now = app_api->milliseconds();
    }
    *ms = now - start;
    return pixels;
}

static gpu_op_t op_at(int mode, int x, int y, int w, int h)
{
    if (mode == GPU_OVER)
        mode = over;
    return (gpu_op_t){.mode = (uint8_t)mode, .x = x, .y = y, .w = w, .h = h, .sw = w, .sh = h,
                      .cx = 0, .cy = 0, .cw = TW, .ch = TH};
}

/* 1. a translucent fill 512 x 512 */
static void cpu_blend(int r) { gfx_blend(r & 63, 0, SW, SH, 0x3366CCu, 128); }
static int gpu_blend(gpu_op_t *ops, int r)
{
    ops[0] = op_at(GPU_OVER, r & 63, 0, SW, SH);
    ops[0].solid = 1;
    ops[0].color = 0x803366CCu;
    return 1;
}

/* 2. a picture with its own alpha 512 x 512 */
static void cpu_argb(int r) { gfx_argb(r & 63, 0, source, SW, SH, 255); }
static int gpu_argb(gpu_op_t *ops, int r)
{
    ops[0] = op_at(GPU_OVER, r & 63, 0, SW, SH);
    ops[0].source = source_surface;
    return 1;
}

/* 3. an opaque copy of the whole 1024 x 768 (a scrolled page) */
static void cpu_copy(int r) { (void)r; gfx_blit(0, 0, cpu_target + TW * 8, TW, TH - 8, TW); }
static int gpu_copy(gpu_op_t *ops, int r)
{
    (void)r;
    ops[0] = op_at(GPU_COPY, 0, 0, SW, SH);
    ops[0].source = source_surface;
    ops[1] = op_at(GPU_COPY, SW, 0, SW, SH);
    ops[1].source = source_surface;
    ops[2] = op_at(GPU_COPY, 0, SH, SW, TH - SH);
    ops[2].source = source_surface;
    ops[3] = op_at(GPU_COPY, SW, SH, SW, TH - SH);
    ops[3].source = source_surface;
    return 4;
}

/* 4. a picture stretched 256 x 256 -> 1024 x 768, bilinear (Viewer, the browser's images) */
static void cpu_stretch(int r)
{
    (void)r;
    const uint32_t fx = (256u << 16) / TW, fy = (256u << 16) / TH;
    for (int y = 0; y < TH; ++y)
    {
        uint32_t sy = (uint32_t)y * fy, y0 = sy >> 16, wy = (sy >> 8) & 255u;
        const uint32_t *a = source + y0 * SW, *b = source + (y0 + 1u < 256u ? y0 + 1u : y0) * SW;
        uint32_t *out = cpu_target + y * TW;
        for (int x = 0; x < TW; ++x)
        {
            uint32_t sx = (uint32_t)x * fx, x0 = sx >> 16, wx = (sx >> 8) & 255u, x1 = x0 + 1u < 256u ? x0 + 1u : x0;
            uint32_t p = 0;
            for (int c = 0; c < 32; c += 8)
            {
                uint32_t top = ((a[x0] >> c & 255u) * (256u - wx) + (a[x1] >> c & 255u) * wx) >> 8;
                uint32_t bottom = ((b[x0] >> c & 255u) * (256u - wx) + (b[x1] >> c & 255u) * wx) >> 8;
                p |= ((top * (256u - wy) + bottom * wy) >> 8) << c;
            }
            out[x] = p;
        }
    }
}
static int gpu_stretch(gpu_op_t *ops, int r)
{
    (void)r;
    ops[0] = op_at(GPU_COPY, 0, 0, TW, TH);
    ops[0].sw = ops[0].sh = 256;
    ops[0].linear = 1;
    ops[0].source = source_surface;
    return 1;
}

/* 5. text: 64 glyphs of 9 x 16 a call (one line of a page) */
static const char text64[] = "The quick brown fox jumps over the lazy dog; pack my box with fi";
static void cpu_text(int r) { (void)gfx_text(4 + (r & 7), 100 + (r & 255), text64, 0x202020u); }
static int gpu_text(gpu_op_t *ops, int r)
{
    for (int i = 0; i < 64; ++i)
    {
        ops[i] = op_at(GPU_OVER, 4 + (r & 7) + i * 9, 100 + (r & 255), 9, 16);
        ops[i].sx = (text64[i] & 31) * 9;
        ops[i].sy = 0;
        ops[i].source = atlas_surface;
    }
    return 64;
}

/* 6. small translucent boxes: 64 of 40 x 20 a call (buttons, highlights) */
static void cpu_boxes(int r)
{
    for (int i = 0; i < 64; ++i)
        gfx_blend((i & 15) * 60 + (r & 7), (i >> 4) * 30 + 300, 40, 20, 0x22AA44u, 160);
}
static int gpu_boxes(gpu_op_t *ops, int r)
{
    for (int i = 0; i < 64; ++i)
    {
        ops[i] = op_at(GPU_OVER, (i & 15) * 60 + (r & 7), (i >> 4) * 30 + 300, 40, 20);
        ops[i].solid = 1;
        ops[i].color = 0xA022AA44u;
    }
    return 64;
}

/* 6b. one small box a call: what a call to the GPU costs */
static void cpu_one(int r) { gfx_blend(r & 63, 400, 16, 16, 0x22AA44u, 160); }
static int gpu_one(gpu_op_t *ops, int r)
{
    ops[0] = op_at(GPU_OVER, r & 63, 400, 16, 16);
    ops[0].solid = 1;
    ops[0].color = 0xA022AA44u;
    return 1;
}

/* 7. rounded, anti-aliased panels with a soft shadow (gfx only; the GPU would stretch a
   prepared shadow, as in 4) */
static void cpu_round(int r) { gfx_soft_shadow(100 + (r & 7), 100, 400, 300, 12, 12, 80); gfx_round_box(100 + (r & 7), 100, 400, 300, 12, 0xFFFFFFu, 0xCCCCCCu); }

static void cpu_gradient(int r) { gfx_gradient(r & 7, 0, SW, SH, 0x4060A0u, 0xA0C0F0u); }

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 19)
        return -1;
    app_bind(api);
    if (!gui_connect())
        api->print("gpubench: no desktop; text without its font\n");
    uintptr_t a = 0, b = 0, c = 0, d = 0;
    int32_t ta = api->shm_create(TW * TH * 4u, 0, &a);
    int32_t ca = api->shm_create(TW * TH * 4u, 0, &d); /* the processor's: not given to the GPU */
    int32_t sa = api->shm_create(SW * SH * 4u, 0, &b);
    int32_t aa = api->shm_create(512u * 16u * 4u, 0, &c);
    if (ta < 0 || ca < 0 || sa < 0 || aa < 0)
    {
        api->print("gpubench: no shared memory\n");
        return 1;
    }
    target = (uint32_t *)a;
    cpu_target = (uint32_t *)d;
    source = (uint32_t *)b;
    atlas = (uint32_t *)c;
    for (int y = 0; y < SH; ++y)
        for (int x = 0; x < SW; ++x)
            source[y * SW + x] = (uint32_t)((x ^ y) & 255) << 24 | (uint32_t)(x & 255) << 16 | (uint32_t)(y & 255) << 8 | 0x40u;
    for (int i = 0; i < 512 * 16; ++i)
        atlas[i] = (uint32_t)((i * 37) & 255) << 24 | 0x202020u;
    for (int i = 0; i < TW * TH; ++i)
        target[i] = cpu_target[i] = 0x00F0F0F0u; /* opaque, as a window's pixels */
    gfx_gpu_surface(target, TW * TH * 4u, (uint32_t)ta);
    gfx_gpu_surface(source, SW * SH * 4u, (uint32_t)sa);
    gfx_gpu_surface(atlas, 512u * 16u * 4u, (uint32_t)aa);
    gfx_draw_into(cpu_target, TW, TH);
    bool gpu = gfx_gpu() && gfx_gpu_source(source, SW, SH, SW, &source_surface) &&
               gfx_gpu_source(atlas, 512, 16, 512, &atlas_surface);
    if (gfx_gpu_caps() & GPU_HAS_KEEP)
        over = GPU_OVER_KEEP;
    char *at = text_append(line, gpu ? "gpubench: the GPU draws for programs, caps 0x" : "gpubench: no GPU drawing; processor only, caps 0x");
    at = text_append_number(at, gfx_gpu_caps());
    (void)text_append(at, "\n");
    api->print(line);
    static const struct
    {
        const char *name;
        cpu_fn cpu;
        gpu_fn gpu;
        uint64_t pixels;
        const char *note;
    } tests[] = {
        {"translucent fill 512x512", cpu_blend, gpu_blend, SW * SH, 0},
        {"alpha picture 512x512", cpu_argb, gpu_argb, SW * SH, 0},
        {"opaque copy 1024x768", cpu_copy, gpu_copy, TW * (TH - 8), 0},
        {"bilinear stretch 256->1024x768", cpu_stretch, gpu_stretch, TW * TH, "processor: a plain C loop"},
        {"text, 64 glyphs a call", cpu_text, gpu_text, 64u * 9u * 16u, "GPU: glyphs from an atlas"},
        {"64 small translucent boxes", cpu_boxes, gpu_boxes, 64u * 40u * 20u, 0},
        {"one 16x16 box a call", cpu_one, gpu_one, 256u, 0},
        {"gradient 512x512", cpu_gradient, 0, SW * SH, 0},
        {"rounded panel + soft shadow 400x300", cpu_round, 0, 400u * 300u, 0},
    };
    for (unsigned i = 0; i < sizeof(tests) / sizeof(tests[0]); ++i)
    {
        uint32_t cpu_ms = 0, gpu_ms = 0xFFFFFFFFu;
        uint64_t cpu_pixels = time_cpu(tests[i].cpu, tests[i].pixels, &cpu_ms);
        uint64_t gpu_pixels = 0;
        if (gpu && tests[i].gpu)
            gpu_pixels = time_gpu(tests[i].gpu, tests[i].pixels, &gpu_ms);
        say(tests[i].name, cpu_pixels, cpu_ms, gpu_pixels, tests[i].gpu ? gpu_ms : 0xFFFFFFFFu,
            tests[i].gpu ? tests[i].note : "no GPU form yet");
    }
    return 0;
}
