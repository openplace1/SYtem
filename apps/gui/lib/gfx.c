#include "gui.h"
#include "gui_internal.h"
#include "ui.h"
#include "draw_list.h"
#include "log_api.h"

/* Drawing goes to the window surface; the window manager shows the parts that are presented. */

static uint32_t *pixels;
static int width;
static int height;
static uint8_t glyphs[VIDEO_FONT_SIZE];
static int clip_left;
static int clip_top;
static int clip_right;
static int clip_bottom;


/* ------------------------------------------------------------------ draw lists */

/* While a list records (gfx_record), the drawing calls below write commands (draw_list.h)
   instead of pixels; the target, the clip, the font and the lens's pointer still change at
   once, so code that asks for them sees what it set. A segment of a list (from its start or
   the last barrier) begins with that state, so it replays from where it was recorded. */
static draw_list_t *recording;
static void (*record_flush)(draw_list_t *list);
static int font_mode = GFX_FONT_SANS;
static int lens_pointer_x, lens_pointer_y;
static bool lens_pointer_in;
#define STABLE_LIMIT 16
static struct
{
    uintptr_t start, end;
} stable[STABLE_LIMIT];
static uint32_t direct_draws; /* calls drawn at once because the list could not hold them */

#define LOW(p) ((uint32_t)(uintptr_t)(p))
#define HIGH(p) ((uint32_t)((uint64_t)(uintptr_t)(p) >> 32))

static uint32_t *record_room(uint32_t op, uint32_t dwords);

/* The state a segment starts with */
static void record_state(void)
{
    uint32_t *out = record_room(DRAW_BIND, 5);
    if (!out)
        return;
    out[1] = LOW(pixels), out[2] = HIGH(pixels), out[3] = (uint32_t)width, out[4] = (uint32_t)height;
    out = record_room(DRAW_CLIP, 5);
    out[1] = (uint32_t)clip_left, out[2] = (uint32_t)clip_top;
    out[3] = (uint32_t)(clip_right - clip_left), out[4] = (uint32_t)(clip_bottom - clip_top);
    out = record_room(DRAW_FONT, 2);
    out[1] = (uint32_t)font_mode;
    out = record_room(DRAW_LENS_POINTER, 4);
    out[1] = (uint32_t)lens_pointer_x, out[2] = (uint32_t)lens_pointer_y, out[3] = lens_pointer_in;
}

#define STATE_DWORDS (5u + 5u + 2u + 4u)

/* Room for a command of dwords (the header included, which is written): 0 when the list
   cannot hold it even after a barrier, so the caller draws at once */
static uint32_t *record_room(uint32_t op, uint32_t dwords)
{
    draw_list_t *list = recording;
    if (dwords + STATE_DWORDS > list->capacity || dwords > 0xFFFFu)
        return 0;
    if (list->used + dwords > list->capacity)
        gfx_record_barrier();
    if (!list->used && op != DRAW_BIND)
    {
        list->used = 0;
        record_state();
    }
    uint32_t *out = list->data + list->used;
    out[0] = DRAW_HEADER(op, dwords);
    list->used += dwords;
    ++list->commands;
    return out;
}

/* Records a command of plain arguments: true when the call is done (recorded, or drawn at
   once when it does not fit and the list was flushed first) */
static bool record(uint32_t op, const uint32_t *args, uint32_t count)
{
    if (!recording)
        return false;
    uint32_t *out = record_room(op, count + 1u);
    if (!out)
    {
        gfx_record_barrier();
        ++direct_draws;
        return false;
    }
    for (uint32_t i = 0; i < count; ++i)
        out[1 + i] = args[i];
    return true;
}

#define RECORD(op, ...)                                                                     \
    do                                                                                      \
    {                                                                                       \
        const uint32_t record_args_[] = {__VA_ARGS__};                                     \
        if (record(op, record_args_, (uint32_t)(sizeof(record_args_) / sizeof(uint32_t)))) \
            return;                                                                         \
    } while (0)
#define U(v) ((uint32_t)(v))

/* Pixels the list may point at: they stay as they are until a barrier */
static bool is_stable(const void *start, uint64_t bytes)
{
    uintptr_t from = (uintptr_t)start;
    for (int i = 0; i < STABLE_LIMIT; ++i)
        if (stable[i].end && from >= stable[i].start && from <= stable[i].end && bytes <= stable[i].end - from)
            return true;
    return false;
}

void gfx_record_stable(const void *start, uint32_t bytes)
{
    gfx_record_unstable(start);
    for (int i = 0; i < STABLE_LIMIT; ++i)
        if (!stable[i].end)
        {
            stable[i].start = (uintptr_t)start;
            stable[i].end = (uintptr_t)start + bytes;
            return;
        }
}

void gfx_record_unstable(const void *start)
{
    for (int i = 0; i < STABLE_LIMIT; ++i)
        if (stable[i].end && stable[i].start == (uintptr_t)start)
        {
            gfx_record_barrier(); /* commands may still point there */
            stable[i].start = stable[i].end = 0;
        }
}

/* Pixels: a pointer when they are stable, else copied into the list (op + 1 is the copied
   kind); false when the list cannot hold them, so the caller draws at once */
static bool record_pixels(uint32_t op, const uint32_t *args, uint32_t count, const uint32_t *source, int w, int h,
                          int stride)
{
    if (!recording)
        return false;
    uint64_t bytes = ((uint64_t)(h - 1) * (uint64_t)stride + (uint64_t)w) * 4u;
    if (w > 0 && h > 0 && stride >= w && is_stable(source, bytes))
    {
        uint32_t *out = record_room(op, count + 3u);
        if (out)
        {
            for (uint32_t i = 0; i < count; ++i)
                out[1 + i] = args[i];
            out[1 + count] = LOW(source), out[2 + count] = HIGH(source);
            return true;
        }
    }
    else if (w > 0 && h > 0 && (uint64_t)w * (uint64_t)h < 0xFFFFu - count - 1u)
    {
        uint32_t *out = record_room(op + 1u, count + 1u + (uint32_t)(w * h));
        if (out)
        {
            for (uint32_t i = 0; i < count; ++i)
                out[1 + i] = args[i];
            for (int row = 0; row < h; ++row)
                for (int column = 0; column < w; ++column)
                    out[1 + count + (uint32_t)(row * w + column)] = source[row * stride + column];
            return true;
        }
    }
    else if (w <= 0 || h <= 0)
        return true;
    gfx_record_barrier();
    ++direct_draws;
    return false;
}

void gfx_record(draw_list_t *list, void (*flush)(draw_list_t *list))
{
    if (recording)
        gfx_record_barrier();
    recording = list;
    record_flush = flush;
    if (list)
    {
        list->used = 0;
        list->commands = 0;
        list->overflow = false;
    }
}

bool gfx_recording(void)
{
    return recording != 0;
}

/* ------------------------------------------------------------------ the GPU */

/* Stage G3 (gpu_draw.h): when the target and the source lie in shared memory given to
   gfx_gpu_surface and the GPU draws for programs, large stretches go to the kernel, which
   draws them with the GPU and returns when they are in memory, and so do large copies and
   fills when the kernel measured the GPU faster at them than the processor. Anything else,
   and everything when there is no such GPU (QEMU), the processor draws as before. */
#define GPU_REGIONS 64
#define GPU_MIN_PIXELS 4096 /* smaller ones cost less with the processor than a call */
static struct
{
    const uint8_t *start;
    uint32_t bytes, shm;
} gpu_regions[GPU_REGIONS];
static int gpu_state = -1; /* -1 not asked yet, 0 no GPU, 1 the GPU draws */
static uint32_t gpu_caps; /* info[3] of GPU_INFO: GPU_FASTER_*, GPU_HAS_*, GPU_EVERYTHING */
static uint32_t gpu_draws;
static gpu_draw_t gpu_request;

void gfx_gpu_surface(const void *start, uint32_t bytes, uint32_t shm)
{
    gfx_gpu_forget(start);
    for (int i = 0; i < GPU_REGIONS; ++i)
        if (!gpu_regions[i].start)
        {
            gpu_regions[i].start = (const uint8_t *)start;
            gpu_regions[i].bytes = bytes;
            gpu_regions[i].shm = shm;
            return;
        }
}

void gfx_gpu_forget(const void *start)
{
    for (int i = 0; i < GPU_REGIONS; ++i)
        if (gpu_regions[i].start == (const uint8_t *)start)
            gpu_regions[i].start = 0;
}

bool gfx_gpu(void)
{
    if (gpu_state < 0)
    {
        uint32_t info[4] = {0, 0, 0, 0};
        gpu_state = app_api->version >= 19 && app_api->gpu && app_api->gpu(GPU_INFO, (uintptr_t)info, 0) == 0 && info[0] == 1;
        gpu_caps = info[3];
    }
    return gpu_state == 1;
}

uint32_t gfx_gpu_draws(void)
{
    return gpu_draws;
}

/* A surface of rows of stride pixels, w x h, at p: false unless it lies in one region */
static bool gpu_surface(const uint32_t *p, int w, int h, int stride, gpu_surface_t *out)
{
    if (w <= 0 || h <= 0 || stride < w)
        return false;
    const uint8_t *first = (const uint8_t *)p;
    uint64_t span = ((uint64_t)(h - 1) * (uint64_t)stride + (uint64_t)w) * 4u;
    for (int i = 0; i < GPU_REGIONS; ++i)
    {
        const uint8_t *start = gpu_regions[i].start;
        if (start && first >= start && (uint64_t)(first - start) + span <= gpu_regions[i].bytes)
        {
            *out = (gpu_surface_t){.shm = gpu_regions[i].shm, .offset = (uint32_t)(first - start),
                                   .pitch = (uint32_t)stride * 4u, .width = (uint32_t)w, .height = (uint32_t)h};
            return true;
        }
    }
    return false;
}

uint32_t gfx_gpu_caps(void)
{
    return gfx_gpu() ? gpu_caps : 0u;
}

bool gfx_gpu_source(const uint32_t *start, int w, int h, int stride, gpu_surface_t *out)
{
    return gpu_surface(start, w, h, stride, out);
}

bool gfx_gpu_draw(uint32_t *target, int w, int h, int stride, const gpu_op_t *ops, int count)
{
    if (recording || count <= 0 || count > (int)GPU_DRAW_OPS || !gfx_gpu() ||
        !gpu_surface(target, w, h, stride, &gpu_request.target))
        return false;
    gpu_request.count = (uint32_t)count;
    for (int i = 0; i < count; ++i)
        gpu_request.ops[i] = ops[i];
    int32_t result = app_api->gpu(GPU_DRAW, (uintptr_t)&gpu_request, 0);
    if (result == PROCESS_NO_GPU)
        gpu_state = 0;
    if (result != 0)
        return false;
    gpu_draws += (uint32_t)count;
    return true;
}

bool gfx_gpu_lens(const gpu_lens_t *lens)
{
    if (recording || !gfx_gpu() || !(gpu_caps & GPU_HAS_LENS))
        return false;
    int32_t result = app_api->gpu(GPU_LENS, (uintptr_t)lens, 0);
    if (result == PROCESS_NO_GPU)
        gpu_state = 0;
    if (result != 0)
        return false;
    ++gpu_draws;
    return true;
}

/* One rectangle into the bound target, inside the clip: true when the GPU drew it */
static bool gpu_draw_one(const gpu_op_t *op)
{
    if (clip_right <= clip_left || clip_bottom <= clip_top)
        return false;
    gpu_op_t one = *op;
    one.cx = clip_left;
    one.cy = clip_top;
    one.cw = clip_right - clip_left;
    one.ch = clip_bottom - clip_top;
    return gfx_gpu_draw(pixels, width, height, width, &one, 1);
}

/* Glass on the processor (README: Szkło): halving and a box blur. Red and blue sit side by side
   in one word and green in another while four pixels are summed; the blur keeps the running sums
   of blue, green and red in lanes of 21 bits of one 64-bit word (25 pixels of 255 take 13 bits,
   and a lane never goes below 0), so one addition and one subtraction move all three. */
void gfx_halve(const uint32_t *source, int stride, int w, int h, uint32_t *out, int small_w, int small_h)
{
    for (int y = 0; y < small_h; ++y)
    {
        const uint32_t *a = source + (2 * y < h - 1 ? 2 * y : h - 1) * stride;
        const uint32_t *b = source + (2 * y + 1 < h - 1 ? 2 * y + 1 : h - 1) * stride;
        uint32_t *row = out + y * small_w;
        for (int x = 0; x < small_w; ++x)
        {
            int left = 2 * x < w - 1 ? 2 * x : w - 1, right = 2 * x + 1 < w - 1 ? 2 * x + 1 : w - 1;
            uint32_t p0 = a[left], p1 = a[right], p2 = b[left], p3 = b[right];
            uint32_t red_blue = (p0 & 0xFF00FFu) + (p1 & 0xFF00FFu) + (p2 & 0xFF00FFu) + (p3 & 0xFF00FFu);
            uint32_t green = (p0 & 0x00FF00u) + (p1 & 0x00FF00u) + (p2 & 0x00FF00u) + (p3 & 0x00FF00u);
            row[x] = (red_blue >> 2 & 0xFF00FFu) | (green >> 2 & 0x00FF00u);
        }
    }
}

static inline uint64_t blur_spread(uint32_t pixel)
{
    return (uint64_t)(pixel & 255u) | (uint64_t)(pixel >> 8 & 255u) << 21 | (uint64_t)(pixel >> 16 & 255u) << 42;
}

/* sums / width, by a multiplication: exact, as sums stay far below 2^24 / width */
static inline uint32_t blur_gather(uint64_t sums, uint64_t reciprocal)
{
    const uint64_t lane = (1u << 21) - 1u;
    return (uint32_t)((sums & lane) * reciprocal >> 24) | (uint32_t)((sums >> 21 & lane) * reciprocal >> 24) << 8 |
           (uint32_t)((sums >> 42) * reciprocal >> 24) << 16;
}

static int clamp_index(int i, int count)
{
    return i < 0 ? 0 : i >= count ? count - 1 : i;
}

void gfx_blur_pass(const uint32_t *from, uint32_t *to, int count, int lines, int step, int line_step, int radius)
{
    uint64_t reciprocal = ((1u << 24) + (unsigned)(2 * radius)) / (unsigned)(2 * radius + 1);
    for (int line = 0; line < lines; ++line)
    {
        const uint32_t *source = from + line * line_step;
        uint32_t *target = to + line * line_step;
        uint64_t sums = 0;
        for (int k = -radius; k <= radius; ++k)
            sums += blur_spread(source[clamp_index(k, count) * step]);
        for (int i = 0; i < count; ++i)
        {
            target[i * step] = blur_gather(sums, reciprocal);
            sums += blur_spread(source[clamp_index(i + radius + 1, count) * step]);
            sums -= blur_spread(source[clamp_index(i - radius, count) * step]);
        }
    }
}

/* Down the columns a row at a time (the running sums of all columns side by side), which reads
   memory in order instead of a whole row apart at each step */
#define BLUR_COLUMNS 2048

void gfx_blur_columns(const uint32_t *from, uint32_t *to, int width, int height, int radius)
{
    static uint64_t sums[BLUR_COLUMNS];
    if (width > BLUR_COLUMNS)
    {
        gfx_blur_pass(from, to, height, width, width, 1, radius);
        return;
    }
    uint64_t reciprocal = ((1u << 24) + (unsigned)(2 * radius)) / (unsigned)(2 * radius + 1);
    for (int x = 0; x < width; ++x)
        sums[x] = 0;
    for (int k = -radius; k <= radius; ++k)
    {
        const uint32_t *row = from + clamp_index(k, height) * width;
        for (int x = 0; x < width; ++x)
            sums[x] += blur_spread(row[x]);
    }
    for (int y = 0; y < height; ++y)
    {
        uint32_t *target = to + y * width;
        const uint32_t *out = from + clamp_index(y - radius, height) * width;
        const uint32_t *in = from + clamp_index(y + radius + 1, height) * width;
        for (int x = 0; x < width; ++x)
        {
            target[x] = blur_gather(sums[x], reciprocal);
            sums[x] += blur_spread(in[x]);
            sums[x] -= blur_spread(out[x]);
        }
    }
}

#define RUNS_ACTIVE 16

bool gfx_alpha_runs(const uint32_t *pixels, int stride, rect_t part, int origin_x, int origin_y, int min_run,
                    const rect_t *skip, int skip_count, gfx_row_runs_t *rows, gfx_run_fn out, void *context)
{
    struct
    {
        rect_t box;
        uint32_t a;
        bool touched;
    } active[RUNS_ACTIVE];
    int count = 0;
    for (int y = part.y; y < part.y + part.h; ++y)
    {
        gfx_row_runs_t *row = &rows[y - part.y];
        row->count = 0;
        for (int k = 0; k < count; ++k)
            active[k].touched = false;
        const uint32_t *line = pixels + (y - origin_y) * stride - origin_x;
        for (int x = part.x; x < part.x + part.w;)
        {
            int past = x; /* a skipped rectangle covers x: on past it */
            for (int k = 0; k < skip_count; ++k)
                if (skip[k].w > 0 && skip[k].h > 0 && y >= skip[k].y && y < skip[k].y + skip[k].h && x >= skip[k].x &&
                    x < skip[k].x + skip[k].w && skip[k].x + skip[k].w > past)
                    past = skip[k].x + skip[k].w;
            if (past > x)
            {
                x = past;
                continue;
            }
            uint32_t a = line[x] >> 24;
            int end = x + 1;
            while (end < part.x + part.w && line[end] >> 24 == a)
                ++end;
            for (int k = 0; k < skip_count; ++k)
                if (skip[k].w > 0 && skip[k].h > 0 && y >= skip[k].y && y < skip[k].y + skip[k].h && skip[k].x > x &&
                    skip[k].x < end)
                    end = skip[k].x;
            if (end - x >= min_run && a && a != 255u && row->count < GFX_ROW_RUNS)
            {
                row->from[row->count] = (int16_t)x;
                row->to[row->count++] = (int16_t)end;
                int k = 0;
                while (k < count && !(!active[k].touched && active[k].box.x == x && active[k].box.w == end - x &&
                                      active[k].a == a && active[k].box.y + active[k].box.h == y))
                    ++k;
                if (k < count)
                    ++active[k].box.h;
                else
                {
                    if (count == RUNS_ACTIVE)
                    {
                        /* no room: the oldest goes out as it is */
                        if (!out(context, active[0].box, active[0].a))
                            return false;
                        for (int j = 1; j < count; ++j)
                            active[j - 1] = active[j];
                        --count;
                    }
                    k = count++;
                    active[k].box = (rect_t){x, y, end - x, 1};
                    active[k].a = a;
                }
                active[k].touched = true;
            }
            x = end;
        }
        /* rectangles this row did not reach are done */
        int kept = 0;
        for (int k = 0; k < count; ++k)
            if (active[k].touched)
                active[kept++] = active[k];
            else if (!out(context, active[k].box, active[k].a))
                return false;
        count = kept;
    }
    for (int k = 0; k < count; ++k)
        if (!out(context, active[k].box, active[k].a))
            return false;
    return true;
}

uint64_t gfx_cycles(void)
{
    uint32_t low, high;
    __asm__ volatile("rdtsc" : "=a"(low), "=d"(high));
    return (uint64_t)high << 32 | low;
}

#define CHOICE_TRIES 16u /* of each before the faster is chosen */

bool gfx_gpu_choose(const gfx_gpu_choice_t *choice)
{
    if (!gfx_gpu())
        return false;
    if (gpu_caps & GPU_EVERYTHING)
        return true;
    if (choice->decided)
        return choice->gpu;
    return choice->tries[1] <= choice->tries[0]; /* by turns until both were tried enough */
}

static char *choice_number(char *out, uint64_t value)
{
    char digits[24];
    int n = 0;
    do
        digits[n++] = (char)('0' + value % 10u);
    while ((value /= 10u) && n < 23);
    while (n)
        *out++ = digits[--n];
    return out;
}

static char *choice_text(char *out, const char *text)
{
    while (*text)
        *out++ = *text++;
    return out;
}

void gfx_gpu_measured(gfx_gpu_choice_t *choice, bool gpu, uint64_t cycles, uint64_t pixels)
{
    if (choice->decided || !pixels || (gpu_caps & GPU_EVERYTHING))
        return;
    unsigned k = gpu ? 1u : 0u;
    choice->cycles[k] += cycles;
    choice->pixels[k] += pixels;
    ++choice->tries[k];
    if (choice->tries[0] < CHOICE_TRIES || choice->tries[1] < CHOICE_TRIES)
        return;
    choice->decided = true;
    /* cycles per 100 pixels of each */
    uint64_t on_gpu = choice->cycles[1] * 100u / choice->pixels[1], on_cpu = choice->cycles[0] * 100u / choice->pixels[0];
    choice->gpu = on_gpu < on_cpu;
    if (app_api->version < 18 || !app_api->log)
        return;
    char line[160], *out = choice_text(line, "GPU or processor: ");
    out = choice_text(out, choice->name);
    out = choice_number(choice_text(out, ": the GPU "), on_gpu);
    out = choice_number(choice_text(out, ", the processor "), on_cpu);
    out = choice_text(out, choice->gpu ? " cycles per 100 pixels, the GPU draws it" : " cycles per 100 pixels, the processor draws it");
    *out = '\0';
    (void)app_api->log(LOG_ADD, (uintptr_t)line, 0);
}

static bool gpu_big(int x, int y, int w, int h)
{
    if (w <= 0 || h <= 0)
        return false;
    int left = x > clip_left ? x : clip_left, top = y > clip_top ? y : clip_top;
    int right = x + w < clip_right ? x + w : clip_right, bottom = y + h < clip_bottom ? y + h : clip_bottom;
    return right > left && bottom > top && (int64_t)(right - left) * (bottom - top) >= GPU_MIN_PIXELS;
}

bool gfx_stretch(int x, int y, int w, int h, const uint32_t *source, int sw, int sh, int stride, unsigned alpha,
                 bool linear)
{
    if (!alpha || !gpu_big(x, y, w, h) || !gfx_gpu())
        return false;
    gpu_op_t op = {.mode = alpha >= 255 ? GPU_COPY : GPU_FADE, .linear = linear, .alpha = (uint8_t)(alpha >= 255 ? 255 : alpha),
                   .x = x, .y = y, .w = w, .h = h, .sw = sw, .sh = sh};
    return gpu_surface(source, sw, sh, stride, &op.source) && gpu_draw_one(&op);
}

uint32_t gfx_direct_draws(void)
{
    return direct_draws;
}

void gfx_record_barrier(void)
{
    draw_list_t *list = recording;
    if (!list || !list->used)
        return;
    recording = 0; /* the flush draws for real */
    if (record_flush)
        record_flush(list);
    else
        gfx_replay(list);
    list->used = 0;
    list->commands = 0;
    recording = list;
}

static void fill32(uint32_t *target, uint32_t value, uint32_t count)
{
    size_t n = count; /* rep counts with the whole of rcx */
    __asm__ volatile("rep stosl" : "+D"(target), "+c"(n) : "a"(value) : "memory");
}

static int min(int a, int b)
{
    return a < b ? a : b;
}

static int max(int a, int b)
{
    return a > b ? a : b;
}

bool rect_contains(const rect_t *rect, int x, int y)
{
    return x >= rect->x && y >= rect->y && x < rect->x + rect->w && y < rect->y + rect->h;
}

rect_t rect_union(const rect_t *a, const rect_t *b)
{
    int left = min(a->x, b->x);
    int top = min(a->y, b->y);
    return (rect_t){left, top, max(a->x + a->w, b->x + b->w) - left,
                    max(a->y + a->h, b->y + b->h) - top};
}

rect_t rect_intersection(const rect_t *a, const rect_t *b)
{
    int left = max(a->x, b->x);
    int top = max(a->y, b->y);
    int right = min(a->x + a->w, b->x + b->w);
    int bottom = min(a->y + a->h, b->y + b->h);
    return (rect_t){left, top, max(right - left, 0), max(bottom - top, 0)};
}

bool gfx_load_font(void)
{
    return app_api->video_font(glyphs);
}

void gfx_bind(uint32_t *surface, int surface_width, int surface_height)
{
    draw_list_t *list = recording;
    recording = 0; /* the bind's own clip is part of DRAW_BIND */
    pixels = surface;
    width = surface_width;
    height = surface_height;
    rect_t all = {0, 0, width, height};
    gfx_set_clip(&all);
    recording = list;
    if (list && list->used) /* an empty list starts with the state anyway */
    {
        uint32_t *out = record_room(DRAW_BIND, 5);
        if (out)
            out[1] = LOW(pixels), out[2] = HIGH(pixels), out[3] = (uint32_t)width, out[4] = (uint32_t)height;
    }
}

void gfx_draw_into(uint32_t *picture, int picture_width, int picture_height)
{
    gfx_bind(picture, picture_width, picture_height);
}

uint32_t *gfx_target(int *target_width, int *target_height)
{
    *target_width = width;
    *target_height = height;
    return pixels;
}

rect_t gfx_get_clip(void)
{
    return (rect_t){clip_left, clip_top, clip_right - clip_left, clip_bottom - clip_top};
}

void gfx_set_clip(const rect_t *clip)
{
    clip_left = max(clip->x, 0);
    clip_top = max(clip->y, 0);
    clip_right = min(clip->x + clip->w, width);
    clip_bottom = min(clip->y + clip->h, height);
    if (recording && recording->used)
    {
        uint32_t *out = record_room(DRAW_CLIP, 5);
        if (out)
            out[1] = U(clip->x), out[2] = U(clip->y), out[3] = U(clip->w), out[4] = U(clip->h);
    }
}

bool gfx_visible(const rect_t *rect)
{
    return rect->x < clip_right && rect->x + rect->w > clip_left && rect->y < clip_bottom &&
           rect->y + rect->h > clip_top;
}

static bool clip_box(int *x, int *y, int *w, int *h)
{
    int left = max(*x, clip_left);
    int top = max(*y, clip_top);
    int right = min(*x + *w, clip_right);
    int bottom = min(*y + *h, clip_bottom);
    if (left >= right || top >= bottom)
        return false;
    *x = left;
    *y = top;
    *w = right - left;
    *h = bottom - top;
    return true;
}

void gfx_fill(int x, int y, int w, int h, uint32_t color)
{
    RECORD(DRAW_FILL, U(x), U(y), U(w), U(h), color);
    if (gpu_big(x, y, w, h) && gfx_gpu() && gpu_caps & (GPU_FASTER_FILLS | GPU_EVERYTHING))
    {
        gpu_op_t op = {.mode = GPU_COPY, .solid = 1, .color = color, .x = x, .y = y, .w = w, .h = h};
        if (gpu_draw_one(&op))
            return;
    }
    if (!clip_box(&x, &y, &w, &h))
        return;
    for (int row = 0; row < h; ++row)
        fill32(pixels + (y + row) * width + x, color, (uint32_t)w);
}

void gfx_frame(int x, int y, int w, int h, uint32_t color)
{
    gfx_fill(x, y, w, 1, color);
    gfx_fill(x, y + h - 1, w, 1, color);
    gfx_fill(x, y + 1, 1, h - 2, color);
    gfx_fill(x + w - 1, y + 1, 1, h - 2, color);
}

static uint32_t mix(uint32_t from, uint32_t to, int step, int steps)
{
    uint32_t result = 0;
    for (int shift = 0; shift < 24; shift += 8)
    {
        int a = (int)(from >> shift & 255u);
        int b = (int)(to >> shift & 255u);
        result |= (uint32_t)(a + (b - a) * step / steps) << shift;
    }
    return result;
}

void gfx_gradient(int x, int y, int w, int h, uint32_t top, uint32_t bottom)
{
    RECORD(DRAW_GRADIENT, U(x), U(y), U(w), U(h), top, bottom);
    int first = max(y, clip_top);
    int last = min(y + h, clip_bottom);
    for (int row = first; row < last; ++row)
        gfx_fill(x, row, w, 1, mix(top, bottom, row - y, h > 1 ? h - 1 : 1));
}

/* Text is UTF-8, drawn in Inter at 13 pixels with its own widths (GLYPHS.DAT), or in the
   monospaced cells of JetBrains Mono after gfx_font(GFX_FONT_MONO). A byte that starts no
   valid sequence is a character of code page 437, as all text was before, so the VGA font draws
   it; the VGA font also draws lines and blocks, which join only in it. Emoji come from the
   16x16 pictures, two cells wide. The compositor shares GLYPHS.DAT read only (SHM_PUBLIC);
   programs map it when they first need it. */

static const uint16_t cp437_low[32] = {
    0x0000, 0x263A, 0x263B, 0x2665, 0x2666, 0x2663, 0x2660, 0x2022, 0x25D8, 0x25CB, 0x25D9,
    0x2642, 0x2640, 0x266A, 0x266B, 0x263C, 0x25BA, 0x25C4, 0x2195, 0x203C, 0x00B6, 0x00A7,
    0x25AC, 0x21A8, 0x2191, 0x2193, 0x2192, 0x2190, 0x221F, 0x2194, 0x25B2, 0x25BC};
static const uint16_t cp437_high[128] = {
    0x00C7, 0x00FC, 0x00E9, 0x00E2, 0x00E4, 0x00E0, 0x00E5, 0x00E7, 0x00EA, 0x00EB, 0x00E8,
    0x00EF, 0x00EE, 0x00EC, 0x00C4, 0x00C5, 0x00C9, 0x00E6, 0x00C6, 0x00F4, 0x00F6, 0x00F2,
    0x00FB, 0x00F9, 0x00FF, 0x00D6, 0x00DC, 0x00A2, 0x00A3, 0x00A5, 0x20A7, 0x0192, 0x00E1,
    0x00ED, 0x00F3, 0x00FA, 0x00F1, 0x00D1, 0x00AA, 0x00BA, 0x00BF, 0x2310, 0x00AC, 0x00BD,
    0x00BC, 0x00A1, 0x00AB, 0x00BB, 0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x2561, 0x2562,
    0x2556, 0x2555, 0x2563, 0x2551, 0x2557, 0x255D, 0x255C, 0x255B, 0x2510, 0x2514, 0x2534,
    0x252C, 0x251C, 0x2500, 0x253C, 0x255E, 0x255F, 0x255A, 0x2554, 0x2569, 0x2566, 0x2560,
    0x2550, 0x256C, 0x2567, 0x2568, 0x2564, 0x2565, 0x2559, 0x2558, 0x2552, 0x2553, 0x256B,
    0x256A, 0x2518, 0x250C, 0x2588, 0x2584, 0x258C, 0x2590, 0x2580, 0x03B1, 0x00DF, 0x0393,
    0x03C0, 0x03A3, 0x03C3, 0x00B5, 0x03C4, 0x03A6, 0x0398, 0x03A9, 0x03B4, 0x221E, 0x03C6,
    0x03B5, 0x2229, 0x2261, 0x00B1, 0x2265, 0x2264, 0x2320, 0x2321, 0x00F7, 0x2248, 0x00B0,
    0x2219, 0x00B7, 0x221A, 0x207F, 0x00B2, 0x25A0, 0x00A0};

#define EMOJI_LONGEST 16u

typedef struct
{
    uint32_t shm;
    bool tried;
    const uint8_t *data;
    uint32_t size;
    uint32_t cells, emoji, wide;
    const uint32_t *codes, *index, *wide_codes;
    const uint8_t *wide_pictures;
    const uint8_t *cell_pictures;
    const uint32_t *emoji_pictures;
    uint32_t sans;
    const uint32_t *sans_codes;
    const uint8_t *sans_records[2]; /* regular, bold */
    const uint8_t *sans_pictures;
    uint32_t big;
    const uint32_t *big_codes;
    const uint8_t *big_records[2][4]; /* the sans font, the mono font; 2x to 5x */
    const uint8_t *big_pictures;
} shared_glyphs_t;
static shared_glyphs_t shared;

/* The text of the desktop is Inter; consoles and editors choose the monospaced cells. */

int gfx_font(int mode)
{
    int old = font_mode;
    font_mode = mode;
    if (recording && recording->used && mode != old)
    {
        uint32_t *out = record_room(DRAW_FONT, 2);
        if (out)
            out[1] = U(mode);
    }
    return old;
}

void gfx_glyphs(uint32_t shm)
{
    if (shared.shm != shm)
        shared = (shared_glyphs_t){.shm = shm};
}

void gfx_glyphs_at(const uint8_t *data, uint32_t size)
{
    shared = (shared_glyphs_t){.data = data, .size = size, .tried = true};
}

static bool glyphs_ready(void)
{
    if (!shared.tried)
    {
        shared.tried = true;
        uintptr_t address = 0;
        uint32_t size = 0;
        if (shared.shm && app_api->shm_map(shared.shm, &address, &size) >= 0)
        {
            shared.data = (const uint8_t *)(uintptr_t)address;
            shared.size = size;
        }
    }
    if (!shared.data || shared.codes || shared.emoji_pictures)
        return shared.data && (shared.codes || shared.emoji_pictures);
    const uint32_t *head = (const uint32_t *)shared.data;
    bool big_fits = true;
    if (shared.size >= 112)
        for (int i = 18; i < 26; ++i)
            big_fits = big_fits && head[i] + head[16] * 12u <= shared.size;
    if (shared.size < 112 || head[0] != 0x34594C47u /* "GLY4" */ || head[7] > shared.size || !big_fits ||
        head[17] + head[16] * 4u > shared.size || head[26] > shared.size ||
        head[2] + head[1] * 4u > shared.size || head[3] + head[1] * 128u > shared.size ||
        head[5] + head[4] * 4u > shared.size || head[6] > shared.size ||
        head[9] + head[8] * 4u > shared.size || head[10] + head[8] * 128u > shared.size ||
        head[12] + head[11] * 4u > shared.size || head[13] + head[11] * 12u > shared.size ||
        head[14] + head[11] * 12u > shared.size || head[15] > shared.size)
    {
        shared.data = 0;
        return false;
    }
    shared.cells = head[1];
    shared.codes = (const uint32_t *)(shared.data + head[2]);
    shared.cell_pictures = shared.data + head[3];
    shared.emoji = head[4];
    shared.index = (const uint32_t *)(shared.data + head[5]);
    shared.emoji_pictures = (const uint32_t *)(shared.data + head[6]);
    shared.wide = head[8];
    shared.wide_codes = (const uint32_t *)(shared.data + head[9]);
    shared.wide_pictures = shared.data + head[10];
    shared.sans = head[11];
    shared.sans_codes = (const uint32_t *)(shared.data + head[12]);
    shared.sans_records[0] = shared.data + head[13];
    shared.sans_records[1] = shared.data + head[14];
    shared.sans_pictures = shared.data + head[15];
    shared.big = head[16];
    shared.big_codes = (const uint32_t *)(shared.data + head[17]);
    for (int f = 0; f < 2; ++f)
        for (int k = 0; k < 4; ++k)
            shared.big_records[f][k] = shared.data + head[18 + 4 * f + k];
    shared.big_pictures = shared.data + head[26];
    return true;
}

/* The VGA glyph of a character, or -1 */
uint32_t text_vga_code(uint8_t index)
{
    return index < 0x20 ? cp437_low[index] : index < 0x7F ? index : index == 0x7F ? 0x2302
                                                                  : cp437_high[index - 0x80];
}

char *text_append_utf8(char *end, uint32_t code)
{
    if (code < 0x80)
        *end++ = (char)code;
    else if (code < 0x800)
    {
        *end++ = (char)(0xC0 | code >> 6);
        *end++ = (char)(0x80 | (code & 0x3F));
    }
    else if (code < 0x10000)
    {
        *end++ = (char)(0xE0 | code >> 12);
        *end++ = (char)(0x80 | (code >> 6 & 0x3F));
        *end++ = (char)(0x80 | (code & 0x3F));
    }
    else
    {
        *end++ = (char)(0xF0 | code >> 18);
        *end++ = (char)(0x80 | (code >> 12 & 0x3F));
        *end++ = (char)(0x80 | (code >> 6 & 0x3F));
        *end++ = (char)(0x80 | (code & 0x3F));
    }
    *end = '\0';
    return end;
}

static int vga_of(uint32_t c)
{
    if (c < 0x80)
        return (int)c;
    for (int i = 1; i < 32; ++i)
        if (cp437_low[i] == c)
            return i;
    if (c == 0x2302)
        return 0x7F;
    for (int i = 0; i < 128; ++i)
        if (cp437_high[i] == c)
            return 0x80 + i;
    return -1;
}

static int find_code(const uint32_t *codes, uint32_t count, uint32_t c)
{
    uint32_t low = 0, high = count;
    while (low < high)
    {
        uint32_t middle = (low + high) / 2;
        if (codes[middle] < c)
            low = middle + 1;
        else
            high = middle;
    }
    return low < count && codes[low] == c ? (int)low : -1;
}

static int cell_of(uint32_t c)
{
    return glyphs_ready() ? find_code(shared.codes, shared.cells, c) : -1;
}

static int sans_of(uint32_t c)
{
    if (!glyphs_ready() || !shared.sans)
        return -1;
    /* ASCII comes first and whole */
    if (c >= 0x20 && c < 0x7F && c - 0x20 < shared.sans && shared.sans_codes[c - 0x20] == c)
        return (int)(c - 0x20);
    return find_code(shared.sans_codes, shared.sans, c);
}

/* A record of the sans font (Inter): advance, left, top, width, height, offset of the coverages */
static const uint8_t *sans_record(uint32_t index)
{
    return shared.sans_records[font_mode == GFX_FONT_BOLD] + index * 12u;
}

static int wide_of(uint32_t c)
{
    return c >= 0x1100 && c < 0x10000 && glyphs_ready() ? find_code(shared.wide_codes, shared.wide, c) : -1;
}

/* One UTF-8 character from at most count bytes; 0 when the bytes start none (or it is a
   surrogate, too long or too large) */
static uint32_t utf8_at(const char *text, unsigned count, unsigned *size)
{
    const uint8_t *p = (const uint8_t *)text;
    uint32_t c = p[0];
    unsigned extra = c >= 0xF0 && c < 0xF5 ? 3 : c >= 0xE0 && c < 0xF0 ? 2
                   : c >= 0xC2 && c < 0xE0 ? 1 : 0;
    if (!extra || extra >= count)
        return 0;
    c &= 0x3Fu >> extra;
    for (unsigned i = 1; i <= extra; ++i)
    {
        if ((p[i] & 0xC0) != 0x80)
            return 0;
        c = c << 6 | (p[i] & 0x3Fu);
    }
    static const uint32_t least[4] = {0, 0x80, 0x800, 0x10000};
    if (c < least[extra] || c > 0x10FFFF || (c >= 0xD800 && c < 0xE000))
        return 0;
    *size = extra + 1;
    return c;
}

static bool emoji_joins(uint32_t c)
{
    return c == 0x20E3 || c == 0x200D || (c >= 0x1F3FB && c <= 0x1F3FF) ||
           (c >= 0x1F1E6 && c <= 0x1F1FF) || (c >= 0xE0020 && c <= 0xE007F);
}

static bool may_start_emoji(uint32_t c)
{
    return c == '#' || c == '*' || (c >= '0' && c <= '9') || c == 0xA9 || c == 0xAE ||
           (c >= 0x203C && c <= 0x3299) || (c >= 0x1F000 && c <= 0x1FAFF);
}

static bool invisible(uint32_t c)
{
    return (c >= 0x200B && c <= 0x200F) || (c >= 0xFE00 && c <= 0xFE0F) || c == 0x2060 ||
           c == 0xFEFF || c == 0xAD;
}

unsigned text_char(const char *text, unsigned count, text_char_t *out)
{
    *out = (text_char_t){.kind = TEXT_VGA, .glyph = (uint8_t)text[0], .cells = 1, .size = 1, .width = FONT_WIDTH};
    unsigned size = 1;
    uint32_t c = (uint8_t)text[0] < 0x80 ? (uint8_t)text[0] : utf8_at(text, count, &size);
    if (!c && text[0])
        return 1; /* code page 437 */
    out->code = c;
    out->size = size;
    if (may_start_emoji(c) && glyphs_ready() && shared.emoji)
    {
        /* The longest emoji sequence from here, U+FE0F left out */
        uint32_t seq[EMOJI_LONGEST];
        unsigned ends[EMOJI_LONGEST], n = 0, at = size;
        bool selected = false;
        seq[n] = c;
        ends[n++] = size;
        while (at < count && text[at] && n < EMOJI_LONGEST)
        {
            unsigned step = 1;
            uint32_t d = (uint8_t)text[at] < 0x80 ? (uint8_t)text[at] : utf8_at(text + at, count - at, &step);
            if (d == 0xFE0F)
            {
                at += step;
                ends[n - 1] = at;
                selected = selected || n == 1;
                continue;
            }
            if (!emoji_joins(d) && !(n > 1 && seq[n - 1] == 0x200D))
                break;
            seq[n] = d;
            at += step;
            ends[n++] = at;
        }
        bool text_form = vga_of(c) >= 0 || cell_of(c) >= 0 || sans_of(c) >= 0;
        if (n > 1 || selected || !text_form)
        {
            uint32_t low = 0, high = shared.emoji;
            while (low < high)
            {
                uint32_t middle = (low + high) / 2;
                const uint32_t *entry = (const uint32_t *)(shared.data + shared.index[middle]);
                if (entry[2] < c)
                    low = middle + 1;
                else
                    high = middle;
            }
            unsigned best = 0;
            for (uint32_t i = low; i < shared.emoji; ++i)
            {
                const uint32_t *entry = (const uint32_t *)(shared.data + shared.index[i]);
                unsigned length = entry[0] & 255u;
                if (entry[2] != c)
                    break;
                if (length > n || length <= best)
                    continue;
                unsigned k = 1;
                while (k < length && entry[2 + k] == seq[k])
                    ++k;
                if (k == length)
                {
                    best = length;
                    out->glyph = entry[1];
                }
            }
            if (best && (best > 1 || selected || !text_form))
            {
                out->kind = TEXT_EMOJI;
                out->cells = 2;
                out->width = 2 * FONT_WIDTH;
                out->size = ends[best - 1];
                return out->size;
            }
        }
    }
    if (invisible(c))
    {
        out->kind = TEXT_NONE;
        out->cells = 0;
        out->width = 0;
        return size;
    }
    /* Lines and blocks join only in the VGA font; control characters have only its pictures. */
    int vga = vga_of(c);
    if (vga >= 0 && (c < 0x20 || (c >= 0x2500 && c < 0x25A0)))
    {
        out->glyph = (uint32_t)vga;
        return size;
    }
    int sans = font_mode != GFX_FONT_MONO ? sans_of(c) : -1;
    if (sans >= 0)
    {
        out->kind = TEXT_SANS;
        out->glyph = (uint32_t)sans;
        out->width = sans_record((uint32_t)sans)[0];
        return size;
    }
    int cell = cell_of(c);
    if (cell >= 0)
    {
        out->kind = TEXT_CELL;
        out->glyph = (uint32_t)cell;
        return size;
    }
    if (vga >= 0)
    {
        out->glyph = (uint32_t)vga;
        return size;
    }
    int wide = wide_of(c);
    if (wide >= 0)
    {
        out->kind = TEXT_WIDE;
        out->glyph = (uint32_t)wide;
        out->cells = 2;
        out->width = 2 * FONT_WIDTH;
        return size;
    }
    out->glyph = '?';
    return size;
}

unsigned text_cells(const char *text, unsigned count)
{
    unsigned cells = 0;
    for (unsigned i = 0; i < count && text[i];)
    {
        text_char_t c;
        i += text_char(text + i, count - i, &c);
        cells += c.cells;
    }
    return cells;
}

int text_width_count(const char *text, unsigned count)
{
    int width = 0;
    for (unsigned i = 0; i < count && text[i];)
    {
        text_char_t c;
        i += text_char(text + i, count - i, &c);
        width += c.width;
    }
    return width;
}

unsigned text_bytes_of_width(const char *text, unsigned count, int width)
{
    unsigned i = 0;
    int used = 0;
    while (i < count && text[i])
    {
        text_char_t c;
        unsigned size = text_char(text + i, count - i, &c);
        if (used + c.width > width)
            break;
        used += c.width;
        i += size;
    }
    return i;
}

unsigned text_bytes_near(const char *text, unsigned count, int x)
{
    unsigned i = 0;
    int used = 0;
    while (i < count && text[i])
    {
        text_char_t c;
        unsigned size = text_char(text + i, count - i, &c);
        if (x < used + c.width / 2)
            break;
        used += c.width;
        i += size;
    }
    return i;
}

unsigned text_bytes_of_cells(const char *text, unsigned count, unsigned cells)
{
    unsigned i = 0, used = 0;
    while (i < count && text[i])
    {
        text_char_t c;
        unsigned size = text_char(text + i, count - i, &c);
        if (used + c.cells > cells)
            break;
        used += c.cells;
        i += size;
    }
    return i;
}

unsigned text_previous(const char *text, unsigned at)
{
    /* Characters are found from the start, as a lone byte may look like part of one */
    unsigned i = 0, last = 0;
    while (i < at && text[i])
    {
        text_char_t c;
        last = i;
        i += text_char(text + i, ~0u - i, &c);
    }
    return last;
}

unsigned text_next(const char *text, unsigned at)
{
    if (!text[at])
        return at;
    text_char_t c;
    unsigned length = 0;
    while (length < 64 && text[at + length])
        ++length;
    return at + text_char(text + at, length, &c);
}

static void soft_put(uint32_t *pixel, uint32_t color, unsigned alpha);

static uint32_t blend_pixel(uint32_t under, uint32_t over, uint32_t alpha)
{
    if (under >> 24 && alpha < 255)
    {
        /* over a clear pixel of the taskbar it stays partly clear */
        soft_put(&under, over, alpha);
        return under;
    }
    if (alpha >= 255)
        return over & 0xFFFFFFu;
    uint32_t keep = 255 - alpha;
    uint32_t rb = ((over & 0xFF00FFu) * alpha + (under & 0xFF00FFu) * keep) >> 8 & 0xFF00FFu;
    uint32_t g = ((over & 0x00FF00u) * alpha + (under & 0x00FF00u) * keep) >> 8 & 0x00FF00u;
    return rb | g;
}

static void draw_vga(int x, int y, unsigned index, uint32_t color, int scale)
{
    const uint8_t *glyph = glyphs + (index & 255u) * FONT_HEIGHT;
    if (scale > 1)
    {
        for (int row = 0; row < FONT_HEIGHT; ++row)
            for (int column = 0; column < FONT_WIDTH; ++column)
                if (glyph[row] & (0x80 >> column))
                    gfx_fill(x + column * scale, y + row * scale, scale, scale, color);
        return;
    }
    int first = max(y, clip_top) - y;
    int last = min(y + FONT_HEIGHT, clip_bottom) - y;
    for (int row = first; row < last; ++row)
    {
        if (!glyph[row])
            continue;
        uint32_t *line = pixels + (y + row) * width;
        for (int column = 0; column < FONT_WIDTH; ++column)
            if ((glyph[row] & (0x80 >> column)) && x + column >= clip_left &&
                x + column < clip_right)
                line[x + column] = color;
    }
}

/* Pixels with alpha: coverages of a cell in the color, or the colors of an emoji */
/* Coverage at (u, v) in 1/256 of its pixels, mixed from the four nearest; outside it is 0. */
static unsigned smooth_at(const uint8_t *coverage, int w, int h, int u, int v)
{
    int u0 = u >> 8, v0 = v >> 8, fu = u & 255, fv = v & 255;
    unsigned sum = 0;
    for (int dy = 0; dy < 2; ++dy)
        for (int dx = 0; dx < 2; ++dx)
        {
            int cx = u0 + dx, cy = v0 + dy;
            if (cx < 0 || cy < 0 || cx >= w || cy >= h)
                continue;
            unsigned weight = (unsigned)(dx ? fu : 256 - fu) * (unsigned)(dy ? fv : 256 - fv);
            sum += coverage[cy * w + cx] * weight;
        }
    return sum >> 16;
}

static void draw_alpha(int x, int y, int w, int h, const uint8_t *coverage,
                       const uint32_t *colors, uint32_t color, int scale)
{
    if (coverage && scale > 1)
    {
        /* Larger than drawn: mixed between pixels, so edges stay smooth */
        int pad = scale / 2 + 1;
        for (int row = -pad; row < h * scale + pad; ++row)
        {
            int py = y + row;
            if (py < clip_top || py >= clip_bottom)
                continue;
            uint32_t *line = pixels + py * width;
            int v = (2 * row + 1) * 128 / scale - 128;
            for (int column = -pad; column < w * scale + pad; ++column)
            {
                int px = x + column;
                if (px < clip_left || px >= clip_right)
                    continue;
                unsigned alpha = smooth_at(coverage, w, h, (2 * column + 1) * 128 / scale - 128, v);
                if (alpha)
                    line[px] = blend_pixel(line[px], color, alpha);
            }
        }
        return;
    }
    for (int row = 0; row < h * scale; ++row)
    {
        int py = y + row;
        if (py < clip_top || py >= clip_bottom)
            continue;
        uint32_t *line = pixels + py * width;
        for (int column = 0; column < w * scale; ++column)
        {
            int px = x + column;
            if (px < clip_left || px >= clip_right)
                continue;
            int k = row / scale * w + column / scale;
            uint32_t over = colors ? colors[k] : color;
            uint32_t alpha = colors ? colors[k] >> 24 : coverage[k];
            if (alpha)
                line[px] = blend_pixel(line[px], over, alpha);
        }
    }
}

/* Large text drawn ahead of time, when the character and the size are there */
static bool draw_big(int x, int y, const text_char_t *c, uint32_t color, int scale)
{
    bool mono = c->kind == TEXT_CELL;
    if (scale < 2 || scale > 5 || !shared.big || !(mono || (c->kind == TEXT_SANS && font_mode == GFX_FONT_SANS)))
        return false;
    int index = find_code(shared.big_codes, shared.big, c->code);
    if (index < 0)
        return false;
    const uint8_t *record = shared.big_records[mono][scale - 2] + (uint32_t)index * 12u;
    uint32_t offset = (uint32_t)record[8] | (uint32_t)record[9] << 8 | (uint32_t)record[10] << 16 |
                      (uint32_t)record[11] << 24;
    if (record[3] && record[4])
        draw_alpha(x + (int8_t)record[1], y + (int8_t)record[2], record[3], record[4], shared.big_pictures + offset,
                   0, color, 1);
    return true;
}

static int draw_char(int x, int y, const text_char_t *c, uint32_t color, int scale)
{
    if (recording && c->width)
    {
        const uint32_t args[] = {U(x), U(y), color, U(scale), c->code, c->glyph,
                                 (uint32_t)c->kind | (uint32_t)c->cells << 8 | (uint32_t)c->size << 16 | (uint32_t)c->width << 24};
        if (record(DRAW_CHAR, args, 7))
            return x + c->width * scale;
    }
    rect_t box = {x - 2 * scale, y, (c->width + 4) * scale, FONT_HEIGHT * scale};
    if (c->width && gfx_visible(&box))
    {
        if (draw_big(x, y, c, color, scale))
            ;
        else if (c->kind == TEXT_SANS)
        {
            const uint8_t *record = sans_record(c->glyph);
            uint32_t offset;
            offset = (uint32_t)record[8] | (uint32_t)record[9] << 8 | (uint32_t)record[10] << 16 | (uint32_t)record[11] << 24;
            if (record[3] && record[4])
                draw_alpha(x + (int8_t)record[1] * scale, y + (int8_t)record[2] * scale, record[3], record[4],
                           shared.sans_pictures + offset, 0, color, scale);
        }
        else if (c->kind == TEXT_VGA)
            draw_vga(x, y, c->glyph, color, scale);
        else if (c->kind == TEXT_CELL)
            draw_alpha(x, y, 8, 16, shared.cell_pictures + c->glyph * 128u, 0, color, scale);
        else if (c->kind == TEXT_EMOJI)
            draw_alpha(x, y, 16, 16, 0, shared.emoji_pictures + c->glyph * 256u, color, scale);
        else if (c->kind == TEXT_WIDE)
        {
            const uint8_t *packed = shared.wide_pictures + c->glyph * 128u;
            uint8_t coverage[256];
            for (int i = 0; i < 128; ++i)
            {
                coverage[2 * i] = (uint8_t)((packed[i] & 15u) * 17u);
                coverage[2 * i + 1] = (uint8_t)((packed[i] >> 4) * 17u);
            }
            draw_alpha(x, y, 16, 16, coverage, 0, color, scale);
        }
    }
    return x + c->width * scale;
}

int gfx_char(int x, int y, const text_char_t *c, uint32_t color)
{
    return draw_char(x, y, c, color, 1);
}

void gfx_glyph(int x, int y, uint8_t index, uint32_t color)
{
    RECORD(DRAW_GLYPH, U(x), U(y), index, color);
    draw_vga(x, y, index, color, 1);
}

int gfx_text_count(int x, int y, const char *text, unsigned count, uint32_t color)
{
    for (unsigned i = 0; i < count && text[i];)
    {
        text_char_t c;
        unsigned size = text_char(text + i, count - i, &c);
        if (x >= clip_right && c.width)
        {
            x += c.width;
            i += size;
            continue;
        }
        x = draw_char(x, y, &c, color, 1);
        i += size;
    }
    return x;
}

int gfx_text(int x, int y, const char *text, uint32_t color)
{
    return gfx_text_count(x, y, text, ~0u, color);
}

void gfx_text_scaled(int x, int y, const char *text, int scale, uint32_t color)
{
    for (unsigned i = 0; text[i];)
    {
        text_char_t c;
        i += text_char(text + i, ~0u - i, &c);
        x = draw_char(x, y, &c, color, scale);
    }
}

int gfx_text_width(const char *text)
{
    return text_width_count(text, ~0u);
}

/* Dimmed icons are drawn in gray at half contrast. */
static uint32_t dim(uint32_t color)
{
    uint32_t gray = ((color >> 16 & 255u) * 3 + (color >> 8 & 255u) * 6 + (color & 255u)) / 10;
    gray = 96 + gray / 2;
    return gray << 16 | gray << 8 | gray;
}

/* G5 (README: Grafika na GPU): translucent drawing into a program's window goes to the GPU
   (GPU_OVER_KEEP) when the part is large, every pixel under it is opaque (the alpha byte, how
   clear a pixel is, stays 0 then: the GPU keeps it) and the GPU was measured faster here */
static gfx_gpu_choice_t choose_blend = {.name = "translucent fills"};
static gfx_gpu_choice_t choose_argb = {.name = "pictures with alpha"};

static bool opaque_under(int x, int y, int w, int h)
{
    uint32_t any = 0;
    for (int row = 0; row < h && !(any >> 24); ++row)
    {
        const uint32_t *line = pixels + (y + row) * width + x;
        for (int column = 0; column < w; ++column)
            any |= line[column];
    }
    return !(any >> 24);
}

/* A clipped part of at least GPU_MIN_PIXELS for GPU_OVER_KEEP: whether to try the GPU */
static bool keep_on_gpu(int x, int y, int w, int h, const gfx_gpu_choice_t *choice)
{
    return (int64_t)w * h >= GPU_MIN_PIXELS && !recording && gfx_gpu() && (gpu_caps & GPU_HAS_KEEP) &&
           gfx_gpu_choose(choice) && opaque_under(x, y, w, h);
}

/* An opaque picture stretched by the GPU with bilinear filtering (G7); the window's pixels keep
   their own clear byte, so the picture's alpha byte must be 255 */
bool gfx_stretch_opaque(int x, int y, int w, int h, const uint32_t *source, int sw, int sh, int stride)
{
    int cx = x, cy = y, cw = w, ch = h;
    if (!clip_box(&cx, &cy, &cw, &ch) || (int64_t)cw * ch < GPU_MIN_PIXELS || recording || !gfx_gpu() ||
        !(gpu_caps & GPU_HAS_KEEP) || !opaque_under(cx, cy, cw, ch))
        return false;
    gpu_op_t op = {.mode = GPU_OVER_KEEP, .linear = true, .alpha = 255, .x = x, .y = y, .w = w, .h = h,
                   .sw = sw, .sh = sh};
    return gpu_surface(source, sw, sh, stride, &op.source) && gpu_draw_one(&op);
}

void gfx_argb(int x, int y, const uint32_t *argb, int w, int h, unsigned alpha)
{
    {
        const uint32_t args[] = {U(x), U(y), U(w), U(h), alpha};
        if (record_pixels(DRAW_ARGB, args, 5, argb, w, h, w))
            return;
    }
    gpu_op_t op = {.mode = GPU_OVER_KEEP, .x = x, .y = y, .w = w, .h = h, .sw = w, .sh = h};
    int cx = x, cy = y, cw = w, ch = h;
    uint64_t began = gfx_cycles(), area = 0;
    if (alpha >= 255u && clip_box(&cx, &cy, &cw, &ch) && (area = (uint64_t)cw * (uint64_t)ch) >= GPU_MIN_PIXELS &&
        gpu_surface(argb, w, h, w, &op.source))
    {
        if (keep_on_gpu(cx, cy, cw, ch, &choose_argb) && gpu_draw_one(&op))
        {
            gfx_gpu_measured(&choose_argb, true, gfx_cycles() - began, area);
            return;
        }
        began = gfx_cycles();
    }
    else
        area = 0;
    for (int row = 0; row < h; ++row)
    {
        int py = y + row;
        if (py < clip_top || py >= clip_bottom)
            continue;
        uint32_t *line = pixels + py * width;
        const uint32_t *source = argb + row * w;
        for (int column = 0; column < w; ++column)
        {
            int px = x + column;
            uint32_t value = source[column];
            unsigned a = (value >> 24) * alpha / 255u;
            if (px >= clip_left && px < clip_right && a)
                soft_put(line + px, value, a);
        }
    }
    if (area && (gpu_caps & GPU_HAS_KEEP))
        gfx_gpu_measured(&choose_argb, false, gfx_cycles() - began, area);
}

void gfx_icon(int x, int y, const app_info_t *info, bool dimmed)
{
    rect_t box = {x, y, APP_ICON_SIZE, APP_ICON_SIZE};
    if (!gfx_visible(&box))
        return;
    if (gui_color_icon(x, y, info->name, APP_ICON_SIZE, dimmed))
        return;
    for (int row = 0; row < APP_ICON_SIZE; ++row)
        for (int column = 0; column < APP_ICON_SIZE; ++column)
        {
            char key = info->pixels[row][column];
            if (key == ' ')
                continue;
            for (unsigned i = 0; i < sizeof(info->keys) && info->keys[i]; ++i)
                if (info->keys[i] == key)
                {
                    uint32_t color = info->colors[i];
                    gfx_fill(x + column, y + row, 1, 1, dimmed ? dim(color) : color);
                    break;
                }
        }
}

void gfx_shade(int x, int y, int w, int h)
{
    RECORD(DRAW_SHADE, U(x), U(y), U(w), U(h));
    if (!clip_box(&x, &y, &w, &h))
        return;
    for (int row = 0; row < h; ++row)
    {
        uint32_t *pixel = pixels + (y + row) * width + x;
        for (int column = 0; column < w; ++column)
            pixel[column] = pixel[column] >> 1 & 0x7F7F7Fu;
    }
}

/* alpha is 0 (keep) to 256 (color). */
void gfx_blend(int x, int y, int w, int h, uint32_t color, unsigned alpha)
{
    RECORD(DRAW_BLEND, U(x), U(y), U(w), U(h), color, alpha);
    if (!clip_box(&x, &y, &w, &h))
        return;
    uint64_t began = gfx_cycles(), area = (uint64_t)w * (uint64_t)h;
    if (keep_on_gpu(x, y, w, h, &choose_blend))
    {
        gpu_op_t op = {.mode = GPU_OVER_KEEP, .solid = 1, .x = x, .y = y, .w = w, .h = h,
                       .color = (alpha >= 255u ? 255u : alpha) << 24 | (color & 0xFFFFFFu)};
        if (gpu_draw_one(&op))
        {
            gfx_gpu_measured(&choose_blend, true, gfx_cycles() - began, area);
            return;
        }
        began = gfx_cycles();
    }
    /* red and blue in one word, green in another: (a * (256 - alpha) + b * alpha) >> 8 each */
    unsigned keep = alpha >= 256u ? 0u : 256u - alpha, put = 256u - keep;
    uint32_t color_rb = (color & 0xFF00FFu) * put, color_g = (color & 0x00FF00u) * put;
    for (int row = 0; row < h; ++row)
    {
        uint32_t *pixel = pixels + (y + row) * width + x;
        for (int column = 0; column < w; ++column)
        {
            uint32_t old = pixel[column];
            if (old >> 24)
            {
                soft_put(pixel + column, color, alpha >= 256 ? 255u : alpha);
                continue;
            }
            pixel[column] = (((old & 0xFF00FFu) * keep + color_rb) >> 8 & 0xFF00FFu) |
                            (((old & 0x00FF00u) * keep + color_g) >> 8 & 0x00FF00u);
        }
    }
    if ((gpu_caps & GPU_HAS_KEEP) && area >= GPU_MIN_PIXELS)
        gfx_gpu_measured(&choose_blend, false, gfx_cycles() - began, area);
}

int gfx_text_fit(int x, int y, const char *text, int room, uint32_t color)
{
    if (room <= 0)
        return x;
    if (gfx_text_width(text) <= room)
        return gfx_text(x, y, text, color);
    int dots = gfx_text_width("...");
    if (room <= dots)
        return gfx_text_count(x, y, "...", text_bytes_of_width("...", 3, room), color);
    x = gfx_text_count(x, y, text, text_bytes_of_width(text, ~0u, room - dots), color);
    return gfx_text(x, y, "...", color);
}

/* Lines are measured in pixels and broken between characters, at a space when there is one. */
const char *text_wrap(const char *text, unsigned fit, unsigned *length)
{
    unsigned end = 0, used = 0;
    unsigned last_space = 0;
    fit = fit ? fit : 1;
    while (text[end] && text[end] != '\n')
    {
        text_char_t c;
        unsigned size = text_char(text + end, ~0u - end, &c);
        if (used + c.width > fit && end)
            break;
        if (text[end] == ' ')
            last_space = end;
        used += c.width;
        end += size;
    }
    if (text[end] && text[end] != '\n' && text[end] != ' ' && last_space)
        end = last_space;
    *length = end;
    const char *next = text + end;
    while (*next == ' ')
        ++next;
    if (*next == '\n')
        ++next;
    return next;
}

int gfx_text_wrap(int x, int y, const char *text, int width, int line_height, uint32_t color)
{
    unsigned fit = width > 0 ? (unsigned)width : 1;
    int lines = 0;
    while (*text)
    {
        unsigned length;
        const char *next = text_wrap(text, fit, &length);
        gfx_text_count(x, y + lines++ * line_height, text, length, color);
        text = next;
    }
    return lines;
}

int gfx_text_lines(const char *text, int width)
{
    unsigned fit = width > 0 ? (unsigned)width : 1;
    int lines = 0;
    while (*text)
    {
        unsigned length;
        text = text_wrap(text, fit, &length);
        ++lines;
    }
    return lines;
}

void gfx_blit(int x, int y, const uint32_t *source, int w, int h, int stride)
{
    {
        const uint32_t args[] = {U(x), U(y), U(w), U(h), U(stride)};
        if (record_pixels(DRAW_BLIT, args, 5, source, w, h, stride))
            return;
    }
    if (gpu_big(x, y, w, h) && gfx_gpu() && gpu_caps & (GPU_FASTER_COPIES | GPU_EVERYTHING))
    {
        gpu_op_t op = {.mode = GPU_COPY, .x = x, .y = y, .w = w, .h = h, .sw = w, .sh = h};
        if (gpu_surface(source, w, h, stride, &op.source) && gpu_draw_one(&op))
            return;
    }
    int left = x;
    int top = y;
    if (!clip_box(&x, &y, &w, &h))
        return;
    for (int row = 0; row < h; ++row)
    {
        const uint32_t *from = source + (y - top + row) * stride + (x - left);
        uint32_t *to = pixels + (y + row) * width + x;
        size_t count = (uint32_t)w;
        __asm__ volatile("rep movsl" : "+D"(to), "+S"(from), "+c"(count) : : "memory");
    }
}

static int icon_color(const app_info_t *info, char key, uint32_t *color)
{
    if (key == ' ')
        return 0;
    for (unsigned i = 0; i < sizeof(info->keys) && info->keys[i]; ++i)
        if (info->keys[i] == key)
        {
            *color = info->colors[i];
            return 1;
        }
    return 0;
}

/* Each pixel of the small icon mixes a 2x2 block; mostly empty blocks stay empty. */
#define INFO_DWORDS ((uint32_t)((sizeof(app_info_t) + 3u) / 4u))

/* An icon of pixel letters: the app_info_t is copied into the list */
static bool record_icon(uint32_t op, int x, int y, int size, bool dimmed, const app_info_t *info)
{
    if (!recording)
        return false;
    uint32_t *out = record_room(op, 5u + INFO_DWORDS);
    if (!out)
    {
        gfx_record_barrier();
        ++direct_draws;
        return false;
    }
    out[1] = U(x), out[2] = U(y), out[3] = U(size), out[4] = dimmed;
    const uint8_t *from = (const uint8_t *)info;
    uint8_t *to = (uint8_t *)(out + 5);
    for (uint32_t i = 0; i < INFO_DWORDS * 4u; ++i)
        to[i] = i < sizeof(app_info_t) ? from[i] : 0;
    return true;
}

void gfx_icon_small(int x, int y, const app_info_t *info, bool dimmed)
{
    rect_t box = {x, y, APP_ICON_SIZE / 2, APP_ICON_SIZE / 2};
    if (!gfx_visible(&box))
        return;
    if (gui_color_icon(x, y, info->name, APP_ICON_SIZE / 2, dimmed))
        return;
    if (record_icon(DRAW_ICON_SMALL, x, y, APP_ICON_SIZE / 2, dimmed, info))
        return;
    for (int row = 0; row < APP_ICON_SIZE / 2; ++row)
        for (int column = 0; column < APP_ICON_SIZE / 2; ++column)
        {
            unsigned count = 0;
            unsigned sum[3] = {0, 0, 0};
            for (int i = 0; i < 4; ++i)
            {
                uint32_t color;
                if (!icon_color(info, info->pixels[row * 2 + i / 2][column * 2 + i % 2], &color))
                    continue;
                ++count;
                sum[0] += color >> 16 & 255u;
                sum[1] += color >> 8 & 255u;
                sum[2] += color & 255u;
            }
            if (count < 2)
                continue;
            uint32_t color = (sum[0] / count) << 16 | (sum[1] / count) << 8 | sum[2] / count;
            gfx_fill(x + column, y + row, 1, 1, dimmed ? dim(color) : color);
        }
}

/* Every pixel of the result covers a part of the 32x32 icon: the colors it covers mix by how
   much of each they cover, and the part covered by transparent pixels lets the background
   through. Weights are in 1/256 of a source pixel. */
void gfx_icon_sized(int x, int y, const app_info_t *info, int size, bool dimmed)
{
    if (size == APP_ICON_SIZE)
    {
        gfx_icon(x, y, info, dimmed);
        return;
    }
    rect_t box = {x, y, size, size};
    if (size <= 0 || !gfx_visible(&box))
        return;
    if (gui_color_icon(x, y, info->name, size, dimmed))
        return;
    if (record_icon(DRAW_ICON_SIZED, x, y, size, dimmed, info))
        return;
    uint32_t span = APP_ICON_SIZE * 256u / (uint32_t)size;
    for (int row = 0; row < size; ++row)
    {
        uint32_t top = (uint32_t)row * span;
        uint32_t bottom = row + 1 == size ? APP_ICON_SIZE * 256u : top + span;
        for (int column = 0; column < size; ++column)
        {
            uint32_t left = (uint32_t)column * span;
            uint32_t right = column + 1 == size ? APP_ICON_SIZE * 256u : left + span;
            uint32_t sum[3] = {0, 0, 0};
            uint32_t covered = 0;
            for (uint32_t source_y = top >> 8; source_y < APP_ICON_SIZE && source_y * 256 < bottom; ++source_y)
            {
                uint32_t from_y = source_y * 256 > top ? source_y * 256 : top;
                uint32_t to_y = source_y * 256 + 256 < bottom ? source_y * 256 + 256 : bottom;
                for (uint32_t source_x = left >> 8; source_x < APP_ICON_SIZE && source_x * 256 < right; ++source_x)
                {
                    uint32_t color;
                    if (!icon_color(info, info->pixels[source_y][source_x], &color))
                        continue;
                    uint32_t from_x = source_x * 256 > left ? source_x * 256 : left;
                    uint32_t to_x = source_x * 256 + 256 < right ? source_x * 256 + 256 : right;
                    uint32_t weight = (to_x - from_x) * (to_y - from_y) >> 8;
                    sum[0] += (color >> 16 & 255u) * weight;
                    sum[1] += (color >> 8 & 255u) * weight;
                    sum[2] += (color & 255u) * weight;
                    covered += weight;
                }
            }
            if (!covered)
                continue;
            uint32_t color = (sum[0] / covered) << 16 | (sum[1] / covered) << 8 | sum[2] / covered;
            uint32_t area = (right - left) * (bottom - top) >> 8;
            uint32_t alpha = covered * 256 / area;
            if (dimmed)
                color = dim(color);
            if (alpha >= 240)
                gfx_fill(x + column, y + row, 1, 1, color);
            else if (alpha >= 24)
                gfx_blend(x + column, y + row, 1, 1, color, alpha);
        }
    }
}

static int square_root(int value)
{
    int root = 0;
    while ((root + 1) * (root + 1) <= value)
        ++root;
    return root;
}

/* The first pixel of a row is inside when its middle is inside the quarter circle. */
int gfx_round_inset(int radius, int row)
{
    if (radius <= 0 || row < 0 || row >= radius)
        return 0;
    int distance = 2 * radius - 2 * row - 1;
    int inset = (2 * radius - 1 - square_root(4 * radius * radius - distance * distance) + 1) / 2;
    return inset > 0 ? inset : 0;
}

void gfx_round_box(int x, int y, int w, int h, int radius, uint32_t fill, uint32_t edge)
{
    if (radius * 2 > w)
        radius = w / 2;
    if (radius * 2 > h)
        radius = h / 2;
    for (int row = 0; row < h; ++row)
    {
        int from_edge = row < h - 1 - row ? row : h - 1 - row;
        int inset = gfx_round_inset(radius, from_edge);
        gfx_fill(x + inset, y + row, w - 2 * inset, 1, edge);
        if (row == 0 || row == h - 1)
            continue;
        /* The inside is a rounded box one pixel smaller. */
        int inner = gfx_round_inset(radius - 1, from_edge - 1);
        gfx_fill(x + 1 + inner, y + row, w - 2 - 2 * inner, 1, fill);
    }
}

/* Soft shapes: edges are mixed by how much of each pixel the shape covers, measured in 1/16
   pixel. They are laid over what is there, also on surfaces with a clear byte (PANEL_CLEAR),
   whose pixels keep how solid they are. */

#define SOFT 16

static uint32_t soft_root(uint64_t value)
{
    uint64_t root = 0;
    uint64_t bit = (uint64_t)1 << 62;
    while (bit > value)
        bit >>= 2;
    while (bit)
    {
        if (value >= root + bit)
        {
            value -= root + bit;
            root = (root >> 1) + bit;
        }
        else
            root >>= 1;
        bit >>= 2;
    }
    return (uint32_t)root;
}

/* The signed distance in 1/16 pixel from the middle of pixel (px, py) to the edge of the
   rounded box; below zero inside. */
static int soft_distance(int px, int py, int x, int y, int w, int h, int radius)
{
    int cx = 2 * x + w, cy = 2 * y + h; /* doubled, so halves stay whole */
    int dx = (2 * px + 1 - cx) * SOFT / 2;
    int dy = (2 * py + 1 - cy) * SOFT / 2;
    if (dx < 0)
        dx = -dx;
    if (dy < 0)
        dy = -dy;
    int qx = dx - (w * SOFT / 2 - radius * SOFT);
    int qy = dy - (h * SOFT / 2 - radius * SOFT);
    int outside;
    if (qx > 0 && qy > 0)
        outside = (int)soft_root((uint64_t)((int64_t)qx * qx + (int64_t)qy * qy));
    else
        outside = qx > qy ? qx : qy;
    return outside - radius * SOFT;
}

unsigned gfx_soft_cover(int px, int py, int x, int y, int w, int h, int radius)
{
    radius = min(radius, min(w, h) / 2);
    int distance = soft_distance(px, py, x, y, w, h, radius);
    if (distance >= SOFT / 2)
        return 0;
    return distance <= -SOFT / 2 ? 256u : (unsigned)(SOFT / 2 - distance) * 256u / SOFT;
}

static void soft_put(uint32_t *pixel, uint32_t color, unsigned alpha)
{
    if (!alpha)
        return;
    uint32_t old = *pixel;
    unsigned below = 255u - (old >> 24);
    if (alpha >= 255u)
    {
        *pixel = color & 0xFFFFFFu;
        return;
    }
    if (!below)
    {
        *pixel = (255u - alpha) << 24 | (color & 0xFFFFFFu);
        return;
    }
    unsigned rest = below * (255u - alpha) / 255u;
    unsigned total = alpha + rest;
    uint32_t result = (255u - total) << 24;
    for (int shift = 0; shift < 24; shift += 8)
    {
        unsigned top = color >> shift & 255u;
        unsigned under = old >> shift & 255u;
        result |= ((top * alpha + under * rest) / total & 255u) << shift;
    }
    *pixel = result;
}

/* Rounded boxes melted into one shape where they come within smoothing pixels of each other
   (glass_smooth_min of their distances): liquid glass button groups */
void gfx_soft_blob(const rect_t *boxes, const int *radii, int count, int smoothing, uint32_t color, unsigned alpha)
{
    if (recording && count > 0 && count <= (int)DRAW_BLOB_LIMIT)
    {
        uint32_t *out = record_room(DRAW_SOFT_BLOB, 5u + 5u * (uint32_t)count);
        if (out)
        {
            out[1] = U(count), out[2] = U(smoothing), out[3] = color, out[4] = alpha;
            for (int i = 0; i < count; ++i)
            {
                uint32_t *box = out + 5 + 5 * i;
                box[0] = U(boxes[i].x), box[1] = U(boxes[i].y), box[2] = U(boxes[i].w), box[3] = U(boxes[i].h);
                box[4] = U(radii[i]);
            }
            return;
        }
    }
    if (recording)
    {
        gfx_record_barrier();
        ++direct_draws;
    }
    if (count <= 0)
        return;
    rect_t all = boxes[0];
    for (int i = 1; i < count; ++i)
        all = rect_union(&all, &boxes[i]);
    int left = max(all.x - 1, clip_left), top = max(all.y - 1, clip_top);
    int right = min(all.x + all.w + 1, clip_right), bottom = min(all.y + all.h + 1, clip_bottom);
    for (int py = top; py < bottom; ++py)
    {
        uint32_t *row = pixels + py * width;
        for (int px = left; px < right; ++px)
        {
            float d = 1e9f;
            for (int i = 0; i < count; ++i)
            {
                float nx, ny;
                int r = min(radii[i], min(boxes[i].w, boxes[i].h) / 2);
                float e = glass_rounded_box((float)(px - boxes[i].x) + 0.5f, (float)(py - boxes[i].y) + 0.5f,
                                            (float)boxes[i].w, (float)boxes[i].h, (float)r, &nx, &ny);
                d = i ? glass_smooth_min(d, e, (float)smoothing) : e;
            }
            if (d >= 0.5f)
                continue;
            unsigned cover = d <= -0.5f ? 256u : (unsigned)((0.5f - d) * 256.0f);
            soft_put(row + px, color, alpha * cover / 256u);
        }
    }
}

void gfx_soft_round(int x, int y, int w, int h, int radius, uint32_t color, unsigned alpha)
{
    RECORD(DRAW_SOFT_ROUND, U(x), U(y), U(w), U(h), U(radius), color, alpha);
    if (w <= 0 || h <= 0)
        return;
    radius = min(radius, min(w, h) / 2);
    int left = max(x, clip_left), top = max(y, clip_top);
    int right = min(x + w, clip_right), bottom = min(y + h, clip_bottom);
    for (int py = top; py < bottom; ++py)
    {
        uint32_t *row = pixels + py * width;
        for (int px = left; px < right; ++px)
        {
            int distance = soft_distance(px, py, x, y, w, h, radius);
            if (distance >= SOFT / 2)
                continue;
            unsigned cover = distance <= -SOFT / 2 ? 256u : (unsigned)(SOFT / 2 - distance) * 256u / SOFT;
            soft_put(row + px, color, alpha * cover / 256u);
        }
    }
}

/* A smooth line from (x0, y0) to (x1, y1), in 1/16 pixels, thick in 1/16 pixels too, with
   flat ends */
void gfx_soft_line(int x0, int y0, int x1, int y1, int thick, uint32_t color, unsigned alpha)
{
    RECORD(DRAW_SOFT_LINE, U(x0), U(y0), U(x1), U(y1), U(thick), color, alpha);
    int dx = x1 - x0, dy = y1 - y0;
    int64_t length2 = (int64_t)dx * dx + (int64_t)dy * dy;
    if (!length2)
        return;
    int length = 1;
    while ((int64_t)length * length < length2)
        ++length;
    int reach = thick / 2 + 16;
    int left = max((min(x0, x1) - reach) >> 4, clip_left), right = min(((max(x0, x1) + reach) >> 4) + 1, clip_right);
    int top = max((min(y0, y1) - reach) >> 4, clip_top), bottom = min(((max(y0, y1) + reach) >> 4) + 1, clip_bottom);
    for (int py = top; py < bottom; ++py)
        for (int px = left; px < right; ++px)
        {
            int cx = px * 16 + 8 - x0, cy = py * 16 + 8 - y0;
            int64_t along = ((int64_t)cx * dx + (int64_t)cy * dy) / length; /* 1/16 pixels */
            int64_t across = ((int64_t)cx * dy - (int64_t)cy * dx) / length;
            if (across < 0)
                across = -across;
            int64_t inside = (int64_t)thick / 2 + 8 - across; /* by the sides */
            int64_t ends = along + 8 < length - along + 8 ? along + 8 : length - along + 8;
            if (inside > ends)
                inside = ends;
            if (inside <= 0)
                continue;
            unsigned cover = inside >= 16 ? 256u : (unsigned)inside * 16u;
            soft_put(pixels + py * width + px, color, alpha * cover / 256u);
        }
}

void gfx_soft_edge(int x, int y, int w, int h, int radius, uint32_t color, unsigned alpha)
{
    RECORD(DRAW_SOFT_EDGE, U(x), U(y), U(w), U(h), U(radius), color, alpha);
    if (w <= 0 || h <= 0)
        return;
    radius = min(radius, min(w, h) / 2);
    int left = max(x, clip_left), top = max(y, clip_top);
    int right = min(x + w, clip_right), bottom = min(y + h, clip_bottom);
    for (int py = top; py < bottom; ++py)
    {
        uint32_t *row = pixels + py * width;
        for (int px = left; px < right; ++px)
        {
            /* the band one pixel wide just inside the edge */
            int distance = soft_distance(px, py, x, y, w, h, radius);
            if (distance >= SOFT / 2 || distance <= -3 * SOFT / 2)
                continue;
            int outer = SOFT / 2 - distance, inner = -SOFT / 2 - distance;
            outer = outer > SOFT ? SOFT : outer;
            inner = inner < 0 ? 0 : inner > SOFT ? SOFT : inner;
            int cover = outer - inner;
            if (cover > 0)
                soft_put(row + px, color, alpha * (unsigned)cover / SOFT);
        }
    }
}

static void soft_shadow(int x, int y, int w, int h, int radius, int spread, unsigned alpha, bool behind)
{
    RECORD(DRAW_SOFT_SHADOW, U(x), U(y), U(w), U(h), U(radius), U(spread), alpha, behind);
    if (w <= 0 || h <= 0 || spread <= 0)
        return;
    radius = min(radius, min(w, h) / 2);
    int left = max(x - spread, clip_left), top = max(y - spread, clip_top);
    int right = min(x + w + spread, clip_right), bottom = min(y + h + spread, clip_bottom);
    for (int py = top; py < bottom; ++py)
    {
        uint32_t *row = pixels + py * width;
        /* Behind a box that covers it: the straight part of the row inside the box is skipped */
        bool inner = behind && py >= y + radius + spread && py < y + h - radius - spread;
        for (int px = left; px < right; ++px)
        {
            if (inner && px >= x && px < x + w)
            {
                px = x + w - 1;
                continue;
            }
            int distance = soft_distance(px, py, x, y, w, h, radius);
            if (distance >= spread * SOFT)
                continue;
            unsigned fade = distance <= 0 ? 256u : 256u - (unsigned)distance * 256u / (unsigned)(spread * SOFT);
            soft_put(row + px, 0, alpha * fade * fade / 65536u);
        }
    }
}

void gfx_soft_shadow(int x, int y, int w, int h, int radius, int spread, unsigned alpha)
{
    soft_shadow(x, y, w, h, radius, spread, alpha, false);
}

void gfx_soft_shadow_behind(int x, int y, int w, int h, int radius, int spread, unsigned alpha)
{
    soft_shadow(x, y, w, h, radius, spread, alpha, true);
}

/* Frosted glass */

static uint32_t *glass_pixels, *glass_spare;
static uint32_t glass_capacity;
static int32_t glass_shm = -1;

static bool glass_room(uint32_t count)
{
    if (count <= glass_capacity)
        return true;
    count = count < 16384u ? 16384u : count;
    uintptr_t address = 0;
    int32_t shm = app_api->shm_create(count * 8u, 0, &address);
    if (shm < 0)
        return false;
    if (glass_shm >= 0)
        (void)app_api->shm_unmap((uint32_t)glass_shm);
    glass_shm = shm;
    glass_pixels = (uint32_t *)address;
    glass_spare = glass_pixels + count;
    glass_capacity = count;
    return true;
}

static void glass_line(const uint32_t *from, uint32_t *to, int count, int step, int r)
{
    unsigned span = (unsigned)(2 * r + 1), sum[3] = {0, 0, 0};
    for (int i = -r; i <= r; ++i)
    {
        uint32_t c = from[min(max(i, 0), count - 1) * step];
        sum[0] += c & 255u, sum[1] += c >> 8 & 255u, sum[2] += c >> 16 & 255u;
    }
    for (int i = 0; i < count; ++i)
    {
        to[i * step] = (sum[0] / span) | (sum[1] / span) << 8 | (sum[2] / span) << 16;
        uint32_t c = from[min(i + r + 1, count - 1) * step], d = from[max(i - r, 0) * step];
        sum[0] += (c & 255u) - (d & 255u);
        sum[1] += (c >> 8 & 255u) - (d >> 8 & 255u);
        sum[2] += (c >> 16 & 255u) - (d >> 16 & 255u);
    }
}

static uint32_t glass_mix(uint32_t a, uint32_t b, unsigned t) /* t: 0 all a, 256 all b */
{
    uint32_t red_blue = (((a & 0xFF00FFu) * (256u - t) + (b & 0xFF00FFu) * t) >> 8) & 0xFF00FFu;
    uint32_t green = (((a & 0x00FF00u) * (256u - t) + (b & 0x00FF00u) * t) >> 8) & 0x00FF00u;
    return red_blue | green;
}

static bool dark_window(void)
{
    uint32_t c = theme->window;
    return (c >> 16 & 255u) * 3u + (c >> 8 & 255u) * 6u + (c & 255u) < 128u * 10u;
}

/* Liquid glass over what the window has drawn (README: Wygląd szkła). The cache of lens maps
   (glass.c) takes shared memory of its own the first time a lens is drawn. */
#define LENS_CACHE (2u << 20)
static bool lens_cache;

static bool lens_memory(void)
{
    if (lens_cache)
        return true;
    uintptr_t address = 0;
    if (app_api->shm_create(LENS_CACHE, 0, &address) < 0)
        return false;
    glass_cache_init((void *)address, LENS_CACHE);
    lens_cache = true;
    return true;
}

/* What is below a lens, copied with room for its displacement and blurred blur times */
static bool lens_source(rect_t from, int blur, glass_source_t *source)
{
    if (from.w <= 0 || from.h <= 0 || !glass_room((uint32_t)(from.w * from.h)))
        return false;
    for (int row = 0; row < from.h; ++row)
    {
        const uint32_t *line = pixels + min(max(from.y + row, 0), height - 1) * width;
        uint32_t *to = glass_pixels + row * from.w;
        for (int column = 0; column < from.w; ++column)
            to[column] = line[min(max(from.x + column, 0), width - 1)] & 0xFFFFFFu;
    }
    for (int pass = 0; pass < blur; ++pass)
    {
        for (int row = 0; row < from.h; ++row)
            glass_line(glass_pixels + row * from.w, glass_spare + row * from.w, from.w, 1, 2 + pass);
        for (int column = 0; column < from.w; ++column)
            glass_line(glass_spare + column, glass_pixels + column, from.h, from.w, 2 + pass);
    }
    *source = (glass_source_t){glass_pixels, from.w, from.h, from.w, from.x, from.y, 0};
    return true;
}


void gfx_lens_pointer(int x, int y, bool inside)
{
    lens_pointer_x = x, lens_pointer_y = y, lens_pointer_in = inside;
    if (recording && recording->used)
    {
        uint32_t *out = record_room(DRAW_LENS_POINTER, 4);
        if (out)
            out[1] = U(x), out[2] = U(y), out[3] = inside;
    }
}

/* As in the compositor: the light turns toward the pointer near the lens */
static void lens_light(rect_t box, glass_look_t *look, unsigned strength)
{
    if (!lens_pointer_in || !strength)
        return;
    int dx = lens_pointer_x < box.x ? box.x - lens_pointer_x : lens_pointer_x >= box.x + box.w ? lens_pointer_x - box.x - box.w + 1 : 0;
    int dy = lens_pointer_y < box.y ? box.y - lens_pointer_y : lens_pointer_y >= box.y + box.h ? lens_pointer_y - box.y - box.h + 1 : 0;
    int distance = max(dx, dy);
    if (distance >= 120)
        return;
    unsigned weight = strength * (unsigned)(distance <= 12 ? 256 : 256 - (distance - 12) * 256 / 108) / 256u;
    glass_pointer_light(&look->light_x, &look->light_y, box.x + box.w / 2, box.y + box.h / 2, lens_pointer_x,
                        lens_pointer_y, weight);
}

bool gfx_lens(int x, int y, int w, int h, int radius, uint32_t tint, unsigned amount, unsigned flags)
{
    const ui_glass_t *style = ui_glass();
    if (w <= 2 || h <= 2 || !pixels || style->quality == GLASS_SIMPLE || style->opaque || !lens_memory())
        return false;
    rect_t box = {x, y, w, h};
    rect_t clip = {clip_left, clip_top, clip_right - clip_left, clip_bottom - clip_top};
    rect_t cut = rect_intersection(&box, &clip);
    if (cut.w <= 0 || cut.h <= 0)
        return true;
    const glass_lens_t *lens = (flags & GFX_LENS_LARGE) ? &style->lens : &style->control;
    const glass_map_t *map = glass_map(w, h, radius, lens);
    if (!map)
        return false;
    if (recording)
    {
        const uint32_t args[] = {U(x), U(y), U(w), U(h), U(radius), tint, amount, flags};
        if (record(DRAW_LENS, args, 8))
            return true;
    }
    int reach = map->rim_height + 6;
    rect_t from = {x - reach, y - reach, w + 2 * reach, h + 2 * reach};
    rect_t surface = {0, 0, width, height};
    from = rect_intersection(&from, &surface);
    glass_source_t source;
    if (!lens_source(from, (flags & GFX_LENS_LARGE) ? 2 : 1, &source))
        return false;
    glass_look_t look = {.quality = style->quality,
                         .tint = tint & 0xFFFFFFu,
                         .tint_amount = amount,
                         .saturation = style->saturation,
                         .dispersion = style->dispersion,
                         /* inside programs the light is quieter, on dark glass more so: a
                            white rim over a dark page stands out much more than over a light one */
                         .specular = style->specular * (dark_window() ? 2u : 3u) / 5u,
                         .light_x = style->light_x,
                         .light_y = style->light_y,
                         .noise = style->noise};
    /* text on the glass stays readable: over a backdrop far from the tint, more tint */
    if (!(flags & GFX_LENS_CLEAR))
        look.tint_amount = glass_contrast_amount(amount, tint, glass_backdrop(&source, x, y, w, h));
    lens_light(box, &look, style->pointer_light);
    unsigned press = flags >> 8 & 511u;
    if (press && lens_pointer_in)
    {
        look.bulge = press * style->bulge / 256u;
        look.bulge_x = lens_pointer_x, look.bulge_y = lens_pointer_y;
        look.bulge_radius = (w < h ? w : h) * 3 / 4 + 4;
    }
    glass_target_t target = {pixels, width, height, width, cut.x, cut.y, cut.w, cut.h};
    glass_draw(map, x, y, &source, &target, &look);
    glass_shine(map, x, y, &target, &look);
    return true;
}

/* Glass larger than this stays frosted: the lens of a whole page costs more than it shows */
#define LENS_AREA_LIMIT (480 * 320)

void gfx_glass(int x, int y, int w, int h, int radius)
{
    RECORD(DRAW_GLASS, U(x), U(y), U(w), U(h), U(radius));
    if (w <= 2 || h <= 2 || !pixels)
        return;
    radius = min(radius, min(w, h) / 2);
    bool dark = dark_window();
    bool shadowed = false;
    if (w * h <= LENS_AREA_LIMIT && ui_glass()->quality != GLASS_SIMPLE && !ui_glass()->opaque)
    {
        /* the shadow goes below the glass, so the lens has to read what is below first: it
           is drawn in two parts, the shadow outside the shape, then the lens inside */
        soft_shadow(x, y + 2, w, h, radius, 8, dark ? 64u : 30u, true);
        shadowed = true;
        if (gfx_lens(x, y, w, h, radius, theme->window, dark ? 160u : 180u, w * h >= 160 * 60 ? GFX_LENS_LARGE : 0))
            return;
    }
    rect_t box = {x, y, w, h};
    rect_t clip = {clip_left, clip_top, clip_right - clip_left, clip_bottom - clip_top};
    rect_t cut = rect_intersection(&box, &clip);
    const int R = 7;
    bool blurred = false;
    rect_t from = {cut.x - R, cut.y - R, cut.w + 2 * R, cut.h + 2 * R};
    if (cut.w > 0 && cut.h > 0 && glass_room((uint32_t)(from.w * from.h)))
    {
        /* what is below, read before the shadow falls on it */
        for (int row = 0; row < from.h; ++row)
        {
            const uint32_t *line = pixels + min(max(from.y + row, 0), height - 1) * width;
            uint32_t *to = glass_pixels + row * from.w;
            for (int column = 0; column < from.w; ++column)
                to[column] = line[min(max(from.x + column, 0), width - 1)] & 0xFFFFFFu;
        }
        for (int pass = 0; pass < 2; ++pass)
        {
            for (int row = 0; row < from.h; ++row)
                glass_line(glass_pixels + row * from.w, glass_spare + row * from.w, from.w, 1, R / 2 + 1);
            for (int column = 0; column < from.w; ++column)
                glass_line(glass_spare + column, glass_pixels + column, from.h, from.w, R / 2 + 1);
        }
        blurred = true;
    }
    if (!shadowed)
        soft_shadow(x, y + 2, w, h, radius, 8, dark ? 64u : 30u, true);
    if (cut.w <= 0 || cut.h <= 0)
        return;
    uint32_t tint = theme->window & 0xFFFFFFu;
    unsigned strength = ui_glass()->opaque ? 256u : dark ? 160u : 180u; /* reduced transparency: solid */
    for (int py = cut.y; py < cut.y + cut.h; ++py)
    {
        uint32_t *row = pixels + py * width;
        for (int px = cut.x; px < cut.x + cut.w; ++px)
        {
            unsigned cover = gfx_soft_cover(px, py, x, y, w, h, radius);
            if (!cover)
                continue;
            uint32_t under = blurred ? glass_pixels[(py - from.y) * from.w + px - from.x] : tint;
            uint32_t glass = glass_mix(under, tint, strength);
            row[px] = cover >= 256u ? glass : glass_mix(row[px] & 0xFFFFFFu, glass, cover);
        }
    }
    gfx_soft_edge(x, y, w, h, radius, dark ? 0xFFFFFFu : 0x000000u, dark ? 34u : 22u);
}


/* Draws a list with the processor: each command calls what recorded it */
void gfx_replay(const draw_list_t *list)
{
    draw_list_t *saved = recording;
    recording = 0;
    static const uint16_t least[DRAW_OPS] = {
        [DRAW_BIND] = 4, [DRAW_CLIP] = 4, [DRAW_FONT] = 1, [DRAW_FILL] = 5, [DRAW_GRADIENT] = 6,
        [DRAW_SHADE] = 4, [DRAW_BLEND] = 6, [DRAW_BLIT] = 7, [DRAW_BLIT_COPY] = 5, [DRAW_ARGB] = 7,
        [DRAW_ARGB_COPY] = 5, [DRAW_CHAR] = 7, [DRAW_GLYPH] = 4, [DRAW_ICON_SMALL] = 4 + INFO_DWORDS,
        [DRAW_ICON_SIZED] = 4 + INFO_DWORDS, [DRAW_SOFT_BLOB] = 4, [DRAW_SOFT_ROUND] = 7, [DRAW_SOFT_LINE] = 7,
        [DRAW_SOFT_EDGE] = 7, [DRAW_SOFT_SHADOW] = 8, [DRAW_LENS_POINTER] = 3, [DRAW_LENS] = 8, [DRAW_GLASS] = 5};
    for (uint32_t at = 0; at < list->used;)
    {
        uint32_t header = list->data[at], n = DRAW_DWORDS(header), op = DRAW_OP(header);
        if (!n || n > list->used - at)
            break;
        const uint32_t *a = list->data + at + 1;
        at += n;
        if (op >= DRAW_OPS || !least[op] || n - 1u < least[op])
            continue;
#define I(k) ((int)(int32_t)a[k])
#define P(k) ((const uint32_t *)(uintptr_t)((uint64_t)a[k] | (uint64_t)a[(k) + 1] << 32))
        switch (op)
        {
        case DRAW_BIND:
            gfx_bind((uint32_t *)P(0), I(2), I(3));
            break;
        case DRAW_CLIP:
        {
            rect_t clip = {I(0), I(1), I(2), I(3)};
            gfx_set_clip(&clip);
            break;
        }
        case DRAW_FONT:
            font_mode = I(0);
            break;
        case DRAW_FILL:
            gfx_fill(I(0), I(1), I(2), I(3), a[4]);
            break;
        case DRAW_GRADIENT:
            gfx_gradient(I(0), I(1), I(2), I(3), a[4], a[5]);
            break;
        case DRAW_SHADE:
            gfx_shade(I(0), I(1), I(2), I(3));
            break;
        case DRAW_BLEND:
            gfx_blend(I(0), I(1), I(2), I(3), a[4], a[5]);
            break;
        case DRAW_BLIT:
            gfx_blit(I(0), I(1), P(5), I(2), I(3), I(4));
            break;
        case DRAW_BLIT_COPY:
            if ((uint64_t)a[2] * a[3] <= n - 6u)
                gfx_blit(I(0), I(1), a + 5, I(2), I(3), I(2));
            break;
        case DRAW_ARGB:
            gfx_argb(I(0), I(1), P(5), I(2), I(3), a[4]);
            break;
        case DRAW_ARGB_COPY:
            if ((uint64_t)a[2] * a[3] <= n - 6u)
                gfx_argb(I(0), I(1), a + 5, I(2), I(3), a[4]);
            break;
        case DRAW_CHAR:
        {
            text_char_t c = {.code = a[4], .glyph = a[5], .kind = (uint8_t)a[6], .cells = (uint8_t)(a[6] >> 8),
                             .size = (uint8_t)(a[6] >> 16), .width = (uint8_t)(a[6] >> 24)};
            draw_char(I(0), I(1), &c, a[2], I(3));
            break;
        }
        case DRAW_GLYPH:
            gfx_glyph(I(0), I(1), (uint8_t)a[2], a[3]);
            break;
        case DRAW_ICON_SMALL:
        case DRAW_ICON_SIZED:
        {
            static app_info_t info;
            const uint8_t *from = (const uint8_t *)(a + 4);
            uint8_t *to = (uint8_t *)&info;
            for (uint32_t i = 0; i < sizeof(info); ++i)
                to[i] = from[i];
            if (op == DRAW_ICON_SMALL)
                gfx_icon_small(I(0), I(1), &info, a[3] != 0);
            else
                gfx_icon_sized(I(0), I(1), &info, I(2), a[3] != 0);
            break;
        }
        case DRAW_SOFT_BLOB:
        {
            uint32_t count = a[0];
            if (!count || count > DRAW_BLOB_LIMIT || n - 5u < 5u * count)
                break;
            rect_t boxes[DRAW_BLOB_LIMIT];
            int radii[DRAW_BLOB_LIMIT];
            for (uint32_t i = 0; i < count; ++i)
            {
                const uint32_t *box = a + 4 + 5 * i;
                boxes[i] = (rect_t){(int)box[0], (int)box[1], (int)box[2], (int)box[3]};
                radii[i] = (int)box[4];
            }
            gfx_soft_blob(boxes, radii, (int)count, I(1), a[2], a[3]);
            break;
        }
        case DRAW_SOFT_ROUND:
            gfx_soft_round(I(0), I(1), I(2), I(3), I(4), a[5], a[6]);
            break;
        case DRAW_SOFT_LINE:
            gfx_soft_line(I(0), I(1), I(2), I(3), I(4), a[5], a[6]);
            break;
        case DRAW_SOFT_EDGE:
            gfx_soft_edge(I(0), I(1), I(2), I(3), I(4), a[5], a[6]);
            break;
        case DRAW_SOFT_SHADOW:
            soft_shadow(I(0), I(1), I(2), I(3), I(4), I(5), a[6], a[7] != 0);
            break;
        case DRAW_LENS_POINTER:
            gfx_lens_pointer(I(0), I(1), a[2] != 0);
            break;
        case DRAW_LENS:
            (void)gfx_lens(I(0), I(1), I(2), I(3), I(4), a[5], a[6], a[7]);
            break;
        case DRAW_GLASS:
            gfx_glass(I(0), I(1), I(2), I(3), I(4));
            break;
        }
#undef I
#undef P
    }
    recording = saved;
}
